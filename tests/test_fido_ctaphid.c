#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_ctaphid.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

#define MAX_MSG FIDO_CTAPHID_MAX_MESSAGE_SIZE

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

typedef struct {
    uint32_t values[48];
    size_t count;
    size_t index;
    uint32_t fallback;
    uint32_t calls;
} rng_state_t;

static uint32_t test_rng(void *ctx)
{
    rng_state_t *r = (rng_state_t *)ctx;
    r->calls++;
    if (r->index < r->count) {
        return r->values[r->index++];
    }
    return r->fallback + r->calls;
}

static void rng_init(rng_state_t *r)
{
    memset(r, 0, sizeof(*r));
    r->fallback = 0x20000000u;
}

static void engine_init(fido_ctaphid_t *e, rng_state_t *r)
{
    rng_init(r);
    fido_ctaphid_init(e, test_rng, r);
}

static void make_initial(uint8_t pkt[64], uint32_t cid, uint8_t cmd, uint16_t bcnt,
                         const uint8_t *data, size_t data_len)
{
    memset(pkt, 0, 64);
    put_be32(pkt, cid);
    pkt[4] = cmd;
    put_be16(pkt + 5, bcnt);
    if (data != NULL && data_len > 0) {
        if (data_len > FIDO_CTAPHID_INIT_DATA_SIZE) {
            data_len = FIDO_CTAPHID_INIT_DATA_SIZE;
        }
        memcpy(pkt + 7, data, data_len);
    }
}

static void make_cont(uint8_t pkt[64], uint32_t cid, uint8_t seq,
                      const uint8_t *data, size_t data_len)
{
    memset(pkt, 0, 64);
    put_be32(pkt, cid);
    pkt[4] = seq;
    if (data != NULL && data_len > 0) {
        if (data_len > FIDO_CTAPHID_CONT_DATA_SIZE) {
            data_len = FIDO_CTAPHID_CONT_DATA_SIZE;
        }
        memcpy(pkt + 5, data, data_len);
    }
}

static void handle(fido_ctaphid_t *e, const uint8_t pkt[64], uint32_t now_ms)
{
    fido_ctaphid_handle_packet(e, pkt, 64, now_ms);
}

static bool drain_packet(fido_ctaphid_t *e, uint8_t out[64])
{
    if (!fido_ctaphid_tx_peek(e, out)) {
        return false;
    }
    fido_ctaphid_tx_pop(e);
    return true;
}

typedef struct {
    uint32_t cid;
    uint8_t cmd;
    uint16_t len;
    uint8_t data[MAX_MSG];
    int packets;
} response_t;

static response_t g_resp;

static bool is_zero(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (data[i] != 0u) {
            return false;
        }
    }
    return true;
}

/* Drain a complete initial+continuation transaction, checking SEQ order and
 * zero padding in every 64-byte response packet. */
static bool drain_message(fido_ctaphid_t *e, response_t *r)
{
    uint8_t pkt[64];
    if (!drain_packet(e, pkt)) {
        return false;
    }
    memset(r, 0, sizeof(*r));
    r->cid = get_be32(pkt);
    r->cmd = pkt[4];
    r->len = get_be16(pkt + 5);
    if (r->len > MAX_MSG) {
        return false;
    }
    size_t first = r->len < FIDO_CTAPHID_INIT_DATA_SIZE ? r->len
                                                         : FIDO_CTAPHID_INIT_DATA_SIZE;
    if (!is_zero(pkt + 7 + first, FIDO_CTAPHID_INIT_DATA_SIZE - first)) {
        return false;
    }
    if (first > 0) {
        memcpy(r->data, pkt + 7, first);
    }
    r->packets = 1;

    size_t offset = first;
    uint8_t seq = 0;
    while (offset < r->len) {
        if (!drain_packet(e, pkt)) {
            return false;
        }
        if (get_be32(pkt) != r->cid || pkt[4] != seq) {
            return false;
        }
        size_t chunk = r->len - offset;
        if (chunk > FIDO_CTAPHID_CONT_DATA_SIZE) {
            chunk = FIDO_CTAPHID_CONT_DATA_SIZE;
        }
        if (!is_zero(pkt + 5 + chunk, FIDO_CTAPHID_CONT_DATA_SIZE - chunk)) {
            return false;
        }
        memcpy(r->data + offset, pkt + 5, chunk);
        offset += chunk;
        seq++;
        r->packets++;
    }
    return true;
}

static uint32_t alloc_channel(fido_ctaphid_t *e)
{
    uint8_t nonce[8] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
    uint8_t pkt[64];
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(e, pkt, 0);
    response_t *r = &g_resp;
    if (!drain_message(e, r) || r->cmd != FIDO_CTAPHID_CMD_INIT || r->len != 17u ||
        memcmp(r->data, nonce, 8) != 0) {
        return 0u;
    }
    return get_be32(r->data + 8);
}

static void expect_error(fido_ctaphid_t *e, uint32_t cid, uint8_t code)
{
    response_t *r = &g_resp;
    CHECK(drain_message(e, r));
    CHECK(r->cid == cid);
    CHECK(r->cmd == FIDO_CTAPHID_CMD_ERROR);
    CHECK(r->len == 1);
    CHECK(r->data[0] == code);
    CHECK(r->packets == 1);
}

static void send_fragmented(fido_ctaphid_t *e, uint32_t cid, uint8_t cmd,
                            const uint8_t *data, uint16_t len, uint32_t now_ms)
{
    uint8_t pkt[64];
    size_t first = len < FIDO_CTAPHID_INIT_DATA_SIZE ? len : FIDO_CTAPHID_INIT_DATA_SIZE;
    make_initial(pkt, cid, cmd, len, data, first);
    handle(e, pkt, now_ms);
    size_t offset = first;
    uint8_t seq = 0;
    while (offset < len) {
        size_t chunk = len - offset;
        if (chunk > FIDO_CTAPHID_CONT_DATA_SIZE) {
            chunk = FIDO_CTAPHID_CONT_DATA_SIZE;
        }
        make_cont(pkt, cid, seq++, data + offset, chunk);
        handle(e, pkt, now_ms);
        offset += chunk;
    }
}

enum {
    HANDLER_ECHO = 0,
    HANDLER_FILL = 1,
    HANDLER_REJECT = 2
};

typedef struct {
    int calls;
    int mode;
    uint32_t cid;
    uint8_t cmd;
    uint16_t req_len;
    uint8_t req[MAX_MSG];
    uint16_t out_len;
    uint8_t fill;
    int return_code;
} handler_state_t;

static int test_handler(void *ctx, uint32_t cid, uint8_t cmd, const uint8_t *req,
                        uint16_t req_len, uint8_t *resp, uint16_t resp_cap,
                        uint16_t *resp_len)
{
    handler_state_t *h = (handler_state_t *)ctx;
    h->calls++;
    h->cid = cid;
    h->cmd = cmd;
    h->req_len = req_len;
    if (req_len <= sizeof(h->req)) {
        memcpy(h->req, req, req_len);
    }
    if (h->mode == HANDLER_REJECT) {
        if (h->fill != 0u) {
            memset(resp, h->fill, resp_cap);
        }
        return h->return_code;
    }
    if (h->mode == HANDLER_ECHO) {
        uint16_t n = req_len <= resp_cap ? req_len : resp_cap;
        if (n > 0) {
            memcpy(resp, req, n);
        }
        *resp_len = n;
        return 0;
    }
    uint16_t n = h->out_len;
    uint16_t to_write = n <= resp_cap ? n : resp_cap;
    memset(resp, h->fill, to_write);
    *resp_len = n;
    return 0;
}

/* Mimic the glue's deferred task-context dispatch sequence. */
static bool run_dispatch(fido_ctaphid_t *e)
{
    fido_ctaphid_dispatch_t d;
    if (!fido_ctaphid_claim_dispatch(e, &d)) {
        return false;
    }
    uint16_t resp_len = 0u;
    int rc = d.handler(d.handler_ctx, d.cid, d.cmd, d.req, d.len, d.resp,
                       d.resp_cap, &resp_len);
    bool delivered = fido_ctaphid_complete_dispatch(e, rc, resp_len);
    fido_ctaphid_zeroize_dispatch_buffers(e);
    fido_ctaphid_release_dispatch(e);
    return delivered;
}

static size_t fill_pattern(uint8_t *buf, size_t len, uint8_t seed)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(seed + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
    }
    return len;
}

static void test_init(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    rng.values[0] = 0x12345678u;
    rng.count = 1;

    const uint8_t nonce[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    uint8_t pkt[64];
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 0);

    uint8_t got[64];
    CHECK(drain_packet(&e, got));
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    uint8_t expected[64];
    memset(expected, 0, sizeof(expected));
    put_be32(expected, FIDO_CTAPHID_BROADCAST_CID);
    expected[4] = FIDO_CTAPHID_CMD_INIT;
    put_be16(expected + 5, 17);
    memcpy(expected + 7, nonce, 8);
    expected[15] = 0x12;
    expected[16] = 0x34;
    expected[17] = 0x56;
    expected[18] = 0x78;
    expected[19] = 2;
    expected[20] = 1;
    expected[21] = 0;
    expected[22] = 0;
    expected[23] = 0;
    CHECK(memcmp(got, expected, 64) == 0);

    /* CID bytes are big-endian on the wire. */
    CHECK(got[15] == 0x12 && got[16] == 0x34 && got[17] == 0x56 && got[18] == 0x78);
    make_initial(pkt, 0x12345678u, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    response_t *r = &g_resp;
    CHECK(drain_message(&e, r));
    CHECK(r->cid == 0x12345678u);
    CHECK(r->cmd == FIDO_CTAPHID_CMD_PING && r->len == 0);
    uint8_t wrong_order[64];
    make_initial(wrong_order, 0x78563412u, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, wrong_order, 0);
    expect_error(&e, 0x78563412u, FIDO_CTAPHID_ERR_INVALID_CHANNEL);

    /* INIT on an allocated CID resynchronizes that channel without allocating
     * a new channel or changing the channel table. */
    const uint8_t resync_nonce[8] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7};
    make_initial(pkt, 0x12345678u, FIDO_CTAPHID_CMD_INIT, 8, resync_nonce, 8);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, r));
    CHECK(r->cid == 0x12345678u);
    CHECK(r->cmd == FIDO_CTAPHID_CMD_INIT && r->len == 17);
    CHECK(memcmp(r->data, resync_nonce, 8) == 0);
    CHECK(get_be32(r->data + 8) == 0x12345678u);
    CHECK(e.channel_count == 1);
    CHECK(e.channels[0] == 0x12345678u);
    make_initial(pkt, 0x12345678u, FIDO_CTAPHID_CMD_INIT, 7, resync_nonce, 7);
    handle(&e, pkt, 0);
    expect_error(&e, 0x12345678u, FIDO_CTAPHID_ERR_INVALID_LENGTH);
    make_initial(pkt, 0x11111111u, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 0);
    expect_error(&e, 0x11111111u, FIDO_CTAPHID_ERR_INVALID_CHANNEL);

    /* Wrong broadcast nonce length. */
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 7, nonce, 7);
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_INVALID_LENGTH);
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 9, nonce, 8);
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_INVALID_LENGTH);
    CHECK(e.channel_count == 1);

    /* Table exhaustion: no eviction, channel busy. */
    rng_init(&rng);
    fido_ctaphid_init(&e, test_rng, &rng);
    uint32_t cids[FIDO_CTAPHID_MAX_CHANNELS];
    for (size_t i = 0; i < FIDO_CTAPHID_MAX_CHANNELS; i++) {
        cids[i] = alloc_channel(&e);
        CHECK(cids[i] != 0u && cids[i] != FIDO_CTAPHID_BROADCAST_CID);
        for (size_t j = 0; j < i; j++) {
            CHECK(cids[i] != cids[j]);
        }
    }
    CHECK(e.channel_count == FIDO_CTAPHID_MAX_CHANNELS);
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    CHECK(e.channel_count == FIDO_CTAPHID_MAX_CHANNELS);
    /* Allocated-CID INIT resync still works when the table is full. */
    make_initial(pkt, cids[2], FIDO_CTAPHID_CMD_INIT, 8, resync_nonce, 8);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, r));
    CHECK(r->cid == cids[2] && r->cmd == FIDO_CTAPHID_CMD_INIT);
    CHECK(memcmp(r->data, resync_nonce, 8) == 0);
    CHECK(get_be32(r->data + 8) == cids[2]);
    CHECK(e.channel_count == FIDO_CTAPHID_MAX_CHANNELS);
    for (size_t i = 0; i < FIDO_CTAPHID_MAX_CHANNELS; i++) {
        CHECK(e.channels[i] == cids[i]);
        make_initial(pkt, cids[i], FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
        handle(&e, pkt, 0);
        CHECK(drain_message(&e, r));
        CHECK(r->cid == cids[i] && r->cmd == FIDO_CTAPHID_CMD_PING);
    }

    /* Reset cancels channels/TX/RX and requires a fresh INIT. */
    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);
    uint8_t payload[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    uint8_t big[200];
    fill_pattern(big, sizeof(big), 1);
    make_initial(pkt, cids[0], FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 100);
    CHECK(e.rx_active);
    CHECK(fido_ctaphid_enqueue_keepalive(&e, cids[1],
                                         FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(fido_ctaphid_tx_pending(&e) == 1);
    fido_ctaphid_reset(&e);
    CHECK(e.channel_count == 0);
    CHECK(!e.rx_active && !e.dispatch_pending && !e.dispatch_claimed);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(is_zero(&e.txq[0][0], sizeof(e.txq)));
    make_initial(pkt, cids[0], FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    expect_error(&e, cids[0], FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    uint32_t fresh = alloc_channel(&e);
    CHECK(fresh != 0u);
    send_fragmented(&e, fresh, FIDO_CTAPHID_CMD_MSG, payload, 3, 0);
    CHECK(hs.calls == 0);
    CHECK(fido_ctaphid_dispatch_busy(&e));
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 1);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(drain_message(&e, r));
    CHECK(r->cid == fresh && r->cmd == FIDO_CTAPHID_CMD_MSG && r->len == 3);
    CHECK(memcmp(r->data, payload, 3) == 0);

    /* RNG collision retry. */
    fido_ctaphid_init(&e, test_rng, &rng);
    rng_init(&rng);
    rng.values[0] = 0x11111111u;
    rng.values[1] = 0x11111111u;
    rng.values[2] = 0x11111111u;
    rng.values[3] = 0x22222222u;
    rng.count = 4;
    uint32_t first = alloc_channel(&e);
    CHECK(first == 0x11111111u);
    uint32_t second = alloc_channel(&e);
    CHECK(second == 0x22222222u);
    CHECK(e.channel_count == 2);
    CHECK(rng.calls >= 4);

    /* Bounded retry when every candidate is invalid/colliding. */
    fido_ctaphid_init(&e, test_rng, &rng);
    rng_init(&rng);
    for (size_t i = 0; i < FIDO_CTAPHID_MAX_RNG_RETRIES; i++) {
        rng.values[i] = 0u;
    }
    rng.count = FIDO_CTAPHID_MAX_RNG_RETRIES;
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_OTHER);
    CHECK(e.channel_count == 0);
}

static void test_init_resync_aborts_pending(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t a = alloc_channel(&e);
    uint32_t b = alloc_channel(&e);
    CHECK(a != 0u && b != 0u && a != b);

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);

    uint8_t pkt[64];
    static uint8_t big[200];
    fill_pattern(big, sizeof(big), 0x21);
    const uint8_t nonce[8] = {9, 8, 7, 6, 5, 4, 3, 2};

    /* Resync on A while A has fragmented RX and queued TX: clears A's RX/TX
     * but leaves B's queued TX intact. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_PING, 100, big, 57);
    handle(&e, pkt, 100);
    make_cont(pkt, a, 0, big + 57, 43);
    handle(&e, pkt, 100);
    CHECK(fido_ctaphid_tx_pending(&e) == 2);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_PING, 100, big, 57);
    handle(&e, pkt, 100);
    make_cont(pkt, b, 0, big + 57, 43);
    handle(&e, pkt, 100);
    CHECK(fido_ctaphid_tx_pending(&e) == 4);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 100);
    CHECK(e.rx_active && e.rx_cid == a);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 100);
    CHECK(!e.rx_active);
    CHECK(e.channel_count == 2);
    /* A's two queued PING frames were purged; B's two remain, then INIT. */
    CHECK(fido_ctaphid_tx_pending(&e) == 3);
    response_t *r = &g_resp;
    CHECK(drain_message(&e, r));
    CHECK(r->cid == b && r->cmd == FIDO_CTAPHID_CMD_PING && r->len == 100);
    CHECK(memcmp(r->data, big, 100) == 0);
    CHECK(drain_message(&e, r));
    CHECK(r->cid == a && r->cmd == FIDO_CTAPHID_CMD_INIT && r->len == 17);
    CHECK(memcmp(r->data, nonce, 8) == 0 && get_be32(r->data + 8) == a);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Resync cancels pending deferred dispatch without invoking the handler. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 4, big, 4);
    handle(&e, pkt, 200);
    CHECK(e.dispatch_pending);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 200);
    CHECK(!e.dispatch_pending);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(hs.calls == 0);
    CHECK(drain_message(&e, r));
    CHECK(r->cid == a && r->cmd == FIDO_CTAPHID_CMD_INIT);

    /* Resync while handler is claimed marks dispatch cancelled and suppresses
     * the response; zeroize/release then completes safely. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 4, big, 4);
    handle(&e, pkt, 300);
    fido_ctaphid_dispatch_t d;
    CHECK(fido_ctaphid_claim_dispatch(&e, &d));
    make_initial(pkt, a, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 300);
    CHECK(fido_ctaphid_complete_dispatch(&e, 0, 4) == false);
    fido_ctaphid_zeroize_dispatch_buffers(&e);
    fido_ctaphid_release_dispatch(&e);
    CHECK(!fido_ctaphid_dispatch_busy(&e));
    CHECK(drain_message(&e, r));
    CHECK(r->cid == a && r->cmd == FIDO_CTAPHID_CMD_INIT);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
}

static void test_ping(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t cid = alloc_channel(&e);
    CHECK(cid != 0u);

    static uint8_t payload[MAX_MSG];
    static const uint16_t lengths[] = {0, 57, 58, 59, 7608, 7609};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        uint16_t len = lengths[i];
        fill_pattern(payload, len, (uint8_t)(i + 1));
        send_fragmented(&e, cid, FIDO_CTAPHID_CMD_PING, payload, len, 0);
        response_t *r = &g_resp;
        CHECK(drain_message(&e, r));
        CHECK(r->cid == cid);
        CHECK(r->cmd == FIDO_CTAPHID_CMD_PING);
        CHECK(r->len == len);
        CHECK(memcmp(r->data, payload, len) == 0);
        uint32_t expect_packets = 1u;
        if (len > 57u) {
            expect_packets += (uint32_t)((len - 57u + 58u) / 59u);
        }
        CHECK((uint32_t)r->packets == expect_packets);
        CHECK(fido_ctaphid_tx_pending(&e) == 0);
    }

    /* Oversized BCNT is rejected without allocating a pending request. */
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 7610, payload, 57);
    handle(&e, pkt, 0);
    expect_error(&e, cid, FIDO_CTAPHID_ERR_INVALID_LENGTH);
    CHECK(!e.rx_active);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 1, payload, 1);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 1 && g_resp.data[0] == payload[0]);

    /* Broadcast and unallocated channels are rejected. */
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    make_initial(pkt, 0xDEADBEEFu, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    expect_error(&e, 0xDEADBEEFu, FIDO_CTAPHID_ERR_INVALID_CHANNEL);

    /* Short message padding beyond BCNT is ignored. */
    uint8_t padded[57];
    memset(padded, 0xCC, sizeof(padded));
    memcpy(padded, (const uint8_t *)"\x01\x02\x03\x04\x05", 5);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 5, padded, 57);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 5);
    CHECK(memcmp(g_resp.data, "\x01\x02\x03\x04\x05", 5) == 0);

    /* Fragmented request padding on the final continuation is ignored. */
    uint8_t init57[57];
    fill_pattern(init57, 57, 0x20);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 58, init57, 57);
    handle(&e, pkt, 0);
    uint8_t cont_data[59];
    memset(cont_data, 0xEE, sizeof(cont_data));
    cont_data[0] = 0x5A;
    make_cont(pkt, cid, 0, cont_data, 59);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 58);
    CHECK(memcmp(g_resp.data, init57, 57) == 0);
    CHECK(g_resp.data[57] == 0x5A);
    CHECK(g_resp.packets == 2);
}

static void test_msg_and_handlers(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t cid = alloc_channel(&e);
    CHECK(cid != 0u);

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);

    static uint8_t payload[MAX_MSG];
    fill_pattern(payload, 200, 0x33);
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, payload, 200, 0);
    CHECK(hs.calls == 0);
    CHECK(e.dispatch_pending && fido_ctaphid_dispatch_busy(&e));
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 1);
    CHECK(hs.cid == cid && hs.cmd == FIDO_CTAPHID_CMD_MSG && hs.req_len == 200);
    CHECK(memcmp(hs.req, payload, 200) == 0);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cmd == FIDO_CTAPHID_CMD_MSG && g_resp.len == 200);
    CHECK(memcmp(g_resp.data, payload, 200) == 0);

    /* Max-size request reassembly and max-size response fragmentation. */
    fill_pattern(payload, MAX_MSG, 0x40);
    hs.mode = HANDLER_FILL;
    hs.out_len = MAX_MSG;
    hs.fill = 0xA5;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_CBOR, payload, MAX_MSG, 0);
    CHECK(hs.calls == 1);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 2);
    CHECK(hs.cmd == FIDO_CTAPHID_CMD_CBOR && hs.req_len == MAX_MSG);
    CHECK(memcmp(hs.req, payload, MAX_MSG) == 0);
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == cid && g_resp.cmd == FIDO_CTAPHID_CMD_CBOR);
    CHECK(g_resp.len == MAX_MSG);
    CHECK(g_resp.packets == (int)FIDO_CTAPHID_MAX_RESPONSE_PACKETS);
    CHECK(g_resp.packets == 129);
    bool fill_ok = true;
    for (size_t i = 0; i < MAX_MSG; i++) {
        if (g_resp.data[i] != 0xA5u) {
            fill_ok = false;
            break;
        }
    }
    CHECK(fill_ok);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Zero-length message is still delivered to the handler. */
    hs.mode = HANDLER_ECHO;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, NULL, 0, 0);
    CHECK(hs.calls == 2);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 3 && hs.req_len == 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cmd == FIDO_CTAPHID_CMD_MSG && g_resp.len == 0 && g_resp.packets == 1);

    /* Handler error propagation and invalid outputs are safe; handler output
     * buffers are zeroized even on rejection paths. */
    hs.mode = HANDLER_REJECT;
    hs.return_code = FIDO_CTAPHID_ERR_INVALID_PARAMETER;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, payload, 4, 0);
    CHECK(run_dispatch(&e));
    expect_error(&e, cid, FIDO_CTAPHID_ERR_INVALID_PARAMETER);
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));

    hs.return_code = 0x99;
    hs.fill = 0xEE;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, payload, 4, 0);
    CHECK(run_dispatch(&e));
    expect_error(&e, cid, FIDO_CTAPHID_ERR_OTHER);
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));

    hs.return_code = -1;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_CBOR, payload, 4, 0);
    CHECK(run_dispatch(&e));
    expect_error(&e, cid, FIDO_CTAPHID_ERR_OTHER);
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));

    hs.mode = HANDLER_FILL;
    hs.out_len = (uint16_t)(MAX_MSG + 1u);
    hs.fill = 0x11;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, payload, 4, 0);
    CHECK(run_dispatch(&e));
    expect_error(&e, cid, FIDO_CTAPHID_ERR_OTHER);
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));

    /* Context remains usable after invalid handler outputs. */
    hs.mode = HANDLER_ECHO;
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, payload, 7, 0);
    CHECK(run_dispatch(&e));
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 7 && memcmp(g_resp.data, payload, 7) == 0);

    /* Oversized request never calls the handler. */
    int before = hs.calls;
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 7610, payload, 57);
    handle(&e, pkt, 0);
    expect_error(&e, cid, FIDO_CTAPHID_ERR_INVALID_LENGTH);
    CHECK(hs.calls == before);
    CHECK(!e.rx_active && !e.dispatch_pending);

    /* A handler claimed while another request arrives keeps buffers safe. */
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_MSG, payload, 8, 0);
    fido_ctaphid_dispatch_t d;
    CHECK(fido_ctaphid_claim_dispatch(&e, &d));
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 3, payload, 3);
    handle(&e, pkt, 0);
    expect_error(&e, cid, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    uint16_t resp_len = 0;
    int rc = d.handler(d.handler_ctx, d.cid, d.cmd, d.req, d.len, d.resp,
                       d.resp_cap, &resp_len);
    CHECK(fido_ctaphid_complete_dispatch(&e, rc, resp_len));
    fido_ctaphid_zeroize_dispatch_buffers(&e);
    fido_ctaphid_release_dispatch(&e);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 8 && memcmp(g_resp.data, payload, 8) == 0);

    /* Default (no handler): MSG/CBOR/WINK/unknown -> INVALID_COMMAND. */
    fido_ctaphid_t plain;
    rng_state_t plain_rng;
    engine_init(&plain, &plain_rng);
    uint32_t p_cid = alloc_channel(&plain);
    CHECK(p_cid != 0u);
    uint8_t small[10] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
    send_fragmented(&plain, p_cid, FIDO_CTAPHID_CMD_MSG, small, 3, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    send_fragmented(&plain, p_cid, FIDO_CTAPHID_CMD_CBOR, small, 10, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    uint8_t frag[200];
    fill_pattern(frag, sizeof(frag), 1);
    send_fragmented(&plain, p_cid, FIDO_CTAPHID_CMD_MSG, frag, 200, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    make_initial(pkt, p_cid, FIDO_CTAPHID_CMD_WINK, 0, NULL, 0);
    handle(&plain, pkt, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    make_initial(pkt, p_cid, FIDO_CTAPHID_CMD_WINK, 4, small, 4);
    handle(&plain, pkt, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    make_initial(pkt, p_cid, FIDO_CTAPHID_CMD_KEEPALIVE, 1, small, 1);
    handle(&plain, pkt, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    make_initial(pkt, p_cid, FIDO_CTAPHID_CMD_ERROR, 1, small, 1);
    handle(&plain, pkt, 0);
    expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    static const uint8_t unknown_cmds[] = {0x80, 0x82, 0x89, 0x92, 0xBB, 0xFF};
    for (size_t i = 0; i < sizeof(unknown_cmds); i++) {
        if (unknown_cmds[i] == FIDO_CTAPHID_CMD_KEEPALIVE) {
            continue;
        }
        make_initial(pkt, p_cid, unknown_cmds[i], 0, NULL, 0);
        handle(&plain, pkt, 0);
        expect_error(&plain, p_cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    }
    /* High-bit commands validate CID before reporting INVALID_COMMAND. */
    static const uint8_t valid_cmds[] = {
        FIDO_CTAPHID_CMD_WINK, FIDO_CTAPHID_CMD_KEEPALIVE,
        FIDO_CTAPHID_CMD_ERROR, FIDO_CTAPHID_CMD_PING,
        FIDO_CTAPHID_CMD_MSG, FIDO_CTAPHID_CMD_CBOR, 0x80, 0xFF,
    };
    for (size_t i = 0; i < sizeof(valid_cmds); i++) {
        make_initial(pkt, 0xDEADBEEFu, valid_cmds[i], 0, NULL, 0);
        handle(&plain, pkt, 0);
        expect_error(&plain, 0xDEADBEEFu, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
        make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, valid_cmds[i], 0, NULL, 0);
        handle(&plain, pkt, 0);
        expect_error(&plain, FIDO_CTAPHID_BROADCAST_CID,
                     FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    }
}

static void test_continuations(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t a = alloc_channel(&e);
    uint32_t b = alloc_channel(&e);
    CHECK(a != 0u && b != 0u && a != b);

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);

    uint8_t pkt[64];
    static uint8_t big[200];
    fill_pattern(big, sizeof(big), 0x60);

    /* Spurious continuation without an active reassembly is ignored. */
    make_cont(pkt, a, 0, big, 59);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(!e.rx_active);
    make_cont(pkt, 0xDEADBEEFu, 0, big, 59);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Wrong first SEQ aborts the pending transaction and clears the buffer. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    CHECK(e.rx_active);
    make_cont(pkt, a, 1, big + 57, 59);
    handle(&e, pkt, 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_INVALID_SEQ);
    CHECK(!e.rx_active);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(hs.calls == 0);
    /* A stale continuation after abort is spurious and ignored. */
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Duplicate and out-of-order SEQ on the active CID abort with INVALID_SEQ. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    CHECK(e.rx_active);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_INVALID_SEQ);
    CHECK(!e.rx_active);

    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 2, big + 116, 59);
    handle(&e, pkt, 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_INVALID_SEQ);
    CHECK(!e.rx_active && hs.calls == 0);

    /* Continuation for another allocated CID is CHANNEL_BUSY and must not
     * abort the active transaction. Unallocated/broadcast CIDs are ignored. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, b, 0, big + 57, 59);
    handle(&e, pkt, 0);
    expect_error(&e, b, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    CHECK(e.rx_active && e.rx_cid == a);
    make_cont(pkt, 0xDEADBEEFu, 0, big + 57, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, FIDO_CTAPHID_BROADCAST_CID, 0, big + 57, 59);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(e.rx_active && e.rx_cid == a);

    /* High-bit byte is an initial unknown command: INVALID_COMMAND on a valid
     * CID without aborting the active transaction. */
    make_initial(pkt, a, 0x80, 0, NULL, 0);
    handle(&e, pkt, 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_INVALID_COMMAND);
    CHECK(e.rx_active && e.rx_cid == a);
    make_initial(pkt, 0xDEADBEEFu, 0x80, 0, NULL, 0);
    handle(&e, pkt, 0);
    expect_error(&e, 0xDEADBEEFu, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    CHECK(e.rx_active && e.rx_cid == a);

    /* Continue and finish the original A transaction. */
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 1, big + 116, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 2, big + 175, 25);
    handle(&e, pkt, 0);
    CHECK(!e.rx_active && e.dispatch_pending && hs.calls == 0);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 1 && hs.req_len == 200);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 200 && memcmp(g_resp.data, big, 200) == 0);

    /* Padding beyond BCNT on final continuation is ignored. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 58, big, 57);
    handle(&e, pkt, 0);
    uint8_t cont[59];
    memset(cont, 0x7E, sizeof(cont));
    cont[0] = 0xF1;
    make_cont(pkt, a, 0, cont, 59);
    handle(&e, pkt, 0);
    CHECK(e.dispatch_pending && hs.calls == 1);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 2 && hs.req_len == 58);
    CHECK(memcmp(hs.req, big, 57) == 0 && hs.req[57] == 0xF1);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cmd == FIDO_CTAPHID_CMD_MSG && g_resp.len == 58);

    /* Extra continuation after completion is spurious and ignored. */
    make_cont(pkt, a, 1, cont, 59);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(!e.rx_active && !e.dispatch_pending);

    /* Following transaction works after all errors. */
    send_fragmented(&e, a, FIDO_CTAPHID_CMD_MSG, big, 200, 0);
    CHECK(hs.calls == 2);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 3 && hs.req_len == 200);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 200 && memcmp(g_resp.data, big, 200) == 0);
}

static void test_busy_concurrency(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t a = alloc_channel(&e);
    uint32_t b = alloc_channel(&e);
    CHECK(a != 0u && b != 0u && a != b);

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);

    uint8_t pkt[64];
    static uint8_t big[200];
    fill_pattern(big, sizeof(big), 0x12);

    /* Start a fragmented transaction on A, then send requests elsewhere. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    CHECK(e.rx_active);

    make_initial(pkt, b, FIDO_CTAPHID_CMD_PING, 1, big, 1);
    handle(&e, pkt, 0);
    expect_error(&e, b, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    CHECK(e.rx_active && e.rx_cid == a);

    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    CHECK(e.rx_active && e.rx_cid == a);

    make_initial(pkt, 0xDEADBEEFu, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    expect_error(&e, 0xDEADBEEFu, FIDO_CTAPHID_ERR_INVALID_CHANNEL);

    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    CHECK(e.rx_active && e.rx_cid == a);

    /* WINK/KEEPALIVE/ERROR/unknown on a valid CID report INVALID_COMMAND and
     * do not disturb the active request. */
    static const uint8_t non_data_cmds[] = {
        FIDO_CTAPHID_CMD_WINK, FIDO_CTAPHID_CMD_KEEPALIVE,
        FIDO_CTAPHID_CMD_ERROR, 0x80, 0xFF,
    };
    for (size_t i = 0; i < sizeof(non_data_cmds); i++) {
        make_initial(pkt, b, non_data_cmds[i], 0, NULL, 0);
        handle(&e, pkt, 0);
        expect_error(&e, b, FIDO_CTAPHID_ERR_INVALID_COMMAND);
        CHECK(e.rx_active && e.rx_cid == a);
    }

    /* Finish A: the busy errors did not corrupt its pending transaction. */
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 1, big + 116, 59);
    handle(&e, pkt, 0);
    CHECK(e.rx_active);
    make_cont(pkt, a, 2, big + 175, 25);
    handle(&e, pkt, 0);
    CHECK(!e.rx_active && e.dispatch_pending && hs.calls == 0);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 1);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == a && g_resp.len == 200);
    CHECK(memcmp(g_resp.data, big, 200) == 0);

    /* A second request during pending dispatch is CHANNEL_BUSY. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    CHECK(e.dispatch_pending);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_PING, 1, big, 1);
    handle(&e, pkt, 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    CHECK(e.dispatch_pending && hs.calls == 1);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 2);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 5 && memcmp(g_resp.data, big, 5) == 0);

    /* CANCEL on another channel does not clear A's pending transaction. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(e.rx_active && e.rx_cid == a);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 1, big + 116, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 2, big + 175, 25);
    handle(&e, pkt, 0);
    CHECK(!e.rx_active && e.dispatch_pending && hs.calls == 2);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 3);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == a && g_resp.len == 200);
    CHECK(memcmp(g_resp.data, big, 200) == 0);

    /* PING on both channels remains independent. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_PING, 2, big, 2);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == a);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_PING, 2, big, 2);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == b);
}

static void test_cancel(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t a = alloc_channel(&e);
    uint32_t b = alloc_channel(&e);
    CHECK(a != 0u && b != 0u && a != b);

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);

    uint8_t pkt[64];
    static uint8_t big[200];
    fill_pattern(big, sizeof(big), 0x44);

    /* Abort mid-reassembly on the matching CID: no response, handler not
     * called, partial buffer cleared. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    CHECK(e.rx_active);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(!e.rx_active);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(hs.calls == 0);
    /* Late continuation after CANCEL is spurious: ignored silently. */
    make_cont(pkt, a, 1, big + 116, 59);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(!e.rx_active);
    send_fragmented(&e, a, FIDO_CTAPHID_CMD_PING, big, 1, 0);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == a && g_resp.cmd == FIDO_CTAPHID_CMD_PING &&
          g_resp.data[0] == big[0]);

    /* Nonzero BCNT is ignored silently: no error, no state change. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_CANCEL, 1, big, 1);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(e.rx_active && e.rx_cid == a);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 1, big + 116, 59);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 2, big + 175, 25);
    handle(&e, pkt, 0);
    CHECK(e.dispatch_pending);
    CHECK(run_dispatch(&e));
    CHECK(hs.calls == 1);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 200);

    /* Invalid/broadcast CANCEL and idle CANCEL are ignored silently. */
    make_initial(pkt, 0x01020304u, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* CANCEL does not purge already queued completed response frames. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_PING, 100, big, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, a, 0, big + 57, 43);
    handle(&e, pkt, 0);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_PING, 100, big, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, b, 0, big + 57, 43);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 4);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 4);

    /* Start a new request on B and CANCEL it while A/B responses stay queued. */
    make_initial(pkt, b, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 0);
    CHECK(e.rx_active && e.rx_cid == b);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(!e.rx_active && fido_ctaphid_tx_pending(&e) == 4);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == a && g_resp.cmd == FIDO_CTAPHID_CMD_PING && g_resp.len == 100);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == b && g_resp.cmd == FIDO_CTAPHID_CMD_PING && g_resp.len == 100);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* CANCEL of a pending deferred dispatch clears request and buffers. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    CHECK(e.dispatch_pending);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(!e.dispatch_pending);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(hs.calls == 1);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* CANCEL while a handler is claimed suppresses the eventual response. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    fido_ctaphid_dispatch_t d;
    CHECK(fido_ctaphid_claim_dispatch(&e, &d));
    make_initial(pkt, a, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_complete_dispatch(&e, 0, 5) == false);
    fido_ctaphid_zeroize_dispatch_buffers(&e);
    fido_ctaphid_release_dispatch(&e);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));

    /* Both channels remain allocated and usable after cancellation. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp) && g_resp.cid == a);
    make_initial(pkt, b, FIDO_CTAPHID_CMD_PING, 0, NULL, 0);
    handle(&e, pkt, 0);
    CHECK(drain_message(&e, &g_resp) && g_resp.cid == b);

    /* Reset clears pending dispatch and cancels a claimed handler safely. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    CHECK(e.dispatch_pending);
    fido_ctaphid_reset(&e);
    CHECK(!e.dispatch_pending && !e.dispatch_claimed);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(e.channel_count == 0);
    CHECK(!run_dispatch(&e));

    uint32_t fresh = alloc_channel(&e);
    CHECK(fresh != 0u);
    make_initial(pkt, fresh, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 0);
    fido_ctaphid_dispatch_t d2;
    CHECK(fido_ctaphid_claim_dispatch(&e, &d2));
    fido_ctaphid_reset(&e);
    CHECK(fido_ctaphid_complete_dispatch(&e, 0, 5) == false);
    fido_ctaphid_zeroize_dispatch_buffers(&e);
    fido_ctaphid_release_dispatch(&e);
    CHECK(!fido_ctaphid_dispatch_busy(&e));
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(is_zero(e.resp_buf, sizeof(e.resp_buf)));
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
}

static void test_timeout(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t a = alloc_channel(&e);
    uint32_t b = alloc_channel(&e);
    CHECK(a != 0u && b != 0u && a != b);

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.mode = HANDLER_ECHO;
    fido_ctaphid_set_handler(&e, test_handler, &hs);

    uint8_t pkt[64];
    static uint8_t big[200];
    fill_pattern(big, sizeof(big), 0x09);

    /* No pending transaction -> no spurious timeout error. */
    fido_ctaphid_tick(&e, 1000);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* 499 ms stays pending, 500 ms times out with ERROR MSG_TIMEOUT. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 1000);
    fido_ctaphid_tick(&e, 1499);
    CHECK(e.rx_active);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    fido_ctaphid_tick(&e, 1500);
    CHECK(!e.rx_active);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    CHECK(hs.calls == 0);
    expect_error(&e, a, FIDO_CTAPHID_ERR_MSG_TIMEOUT);
    fido_ctaphid_tick(&e, 1600);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Late continuation after timeout is spurious and ignored. */
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 1700);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(!e.rx_active);

    /* Continuation activity restarts the timeout window. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 1000);
    make_cont(pkt, a, 0, big + 57, 59);
    handle(&e, pkt, 1400);
    fido_ctaphid_tick(&e, 1899);
    CHECK(e.rx_active && fido_ctaphid_tx_pending(&e) == 0);
    fido_ctaphid_tick(&e, 1900);
    CHECK(!e.rx_active);
    expect_error(&e, a, FIDO_CTAPHID_ERR_MSG_TIMEOUT);

    /* uint32 wrap-safe timeout. */
    uint32_t start = 0xFFFFFF00u;
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, start);
    fido_ctaphid_tick(&e, (uint32_t)(start + 499u));
    CHECK(e.rx_active && fido_ctaphid_tx_pending(&e) == 0);
    fido_ctaphid_tick(&e, (uint32_t)(start + 500u));
    CHECK(!e.rx_active);
    expect_error(&e, a, FIDO_CTAPHID_ERR_MSG_TIMEOUT);

    /* Completed pending dispatch does not time out. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 5, big, 5);
    handle(&e, pkt, 2000);
    CHECK(e.dispatch_pending);
    fido_ctaphid_tick(&e, 9000);
    CHECK(e.dispatch_pending);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(run_dispatch(&e));
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == 5);

    /* Timeout error is ordered after an already queued keepalive. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 2000);
    CHECK(fido_ctaphid_enqueue_keepalive(&e, b, FIDO_CTAPHID_STATUS_PROCESSING));
    fido_ctaphid_tick(&e, 2500);
    uint8_t out[64];
    CHECK(drain_packet(&e, out));
    CHECK(get_be32(out) == b && out[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    CHECK(out[7] == FIDO_CTAPHID_STATUS_PROCESSING);
    expect_error(&e, a, FIDO_CTAPHID_ERR_MSG_TIMEOUT);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Timeout with a completely full TX queue drops the error safely without
     * corrupting or overwriting any queued frame. */
    static uint8_t payload[MAX_MSG];
    fill_pattern(payload, MAX_MSG, 0x77);
    for (uint8_t i = 0; i < FIDO_CTAPHID_KEEPALIVE_SLOTS; i++) {
        CHECK(fido_ctaphid_enqueue_keepalive(
            &e, b, (i & 1u) ? FIDO_CTAPHID_STATUS_UP_NEEDED
                            : FIDO_CTAPHID_STATUS_PROCESSING));
    }
    /* Queue the maximum response into the remaining reserved slots. */
    make_initial(pkt, a, FIDO_CTAPHID_CMD_PING, MAX_MSG, payload, 57);
    handle(&e, pkt, 0);
    size_t offset = 57;
    uint8_t seq = 0;
    while (offset < MAX_MSG) {
        size_t chunk = MAX_MSG - offset;
        if (chunk > 59) {
            chunk = 59;
        }
        make_cont(pkt, a, seq++, payload + offset, chunk);
        handle(&e, pkt, 0);
        offset += chunk;
    }
    CHECK(fido_ctaphid_tx_pending(&e) ==
          FIDO_CTAPHID_TX_QUEUE_PACKETS);
    make_initial(pkt, a, FIDO_CTAPHID_CMD_MSG, 200, big, 57);
    handle(&e, pkt, 3000);
    CHECK(e.rx_active);
    fido_ctaphid_tick(&e, 3500);
    CHECK(!e.rx_active);
    CHECK(fido_ctaphid_tx_pending(&e) ==
          FIDO_CTAPHID_TX_QUEUE_PACKETS);
    CHECK(is_zero(e.rx_buf, sizeof(e.rx_buf)));
    for (uint8_t i = 0; i < FIDO_CTAPHID_KEEPALIVE_SLOTS; i++) {
        CHECK(drain_packet(&e, out));
        CHECK(get_be32(out) == b && out[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
        CHECK(out[7] == ((i & 1u) ? FIDO_CTAPHID_STATUS_UP_NEEDED
                                  : FIDO_CTAPHID_STATUS_PROCESSING));
    }
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == a && g_resp.cmd == FIDO_CTAPHID_CMD_PING);
    CHECK(g_resp.len == MAX_MSG && g_resp.packets == 129);
    CHECK(memcmp(g_resp.data, payload, MAX_MSG) == 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
}

static void test_keepalive_and_queue_pressure(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);
    uint32_t cid = alloc_channel(&e);
    CHECK(cid != 0u);

    /* Golden KEEPALIVE packet layout: processing=1, up-needed=2. */
    CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_PROCESSING));
    uint8_t got[64];
    CHECK(drain_packet(&e, got));
    uint8_t expected[64];
    memset(expected, 0, sizeof(expected));
    put_be32(expected, cid);
    expected[4] = FIDO_CTAPHID_CMD_KEEPALIVE;
    put_be16(expected + 5, 1);
    expected[7] = 1;
    CHECK(memcmp(got, expected, 64) == 0);

    CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_UP_NEEDED));
    CHECK(drain_packet(&e, got));
    expected[7] = 2;
    CHECK(memcmp(got, expected, 64) == 0);

    /* Invalid arguments do not corrupt state. */
    CHECK(!fido_ctaphid_enqueue_keepalive(&e, cid, 0));
    CHECK(!fido_ctaphid_enqueue_keepalive(&e, cid, 3));
    CHECK(!fido_ctaphid_enqueue_keepalive(&e, cid, 0xFF));
    CHECK(!fido_ctaphid_enqueue_keepalive(&e, 0xDEADBEEFu,
                                          FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(!fido_ctaphid_enqueue_keepalive(&e, FIDO_CTAPHID_BROADCAST_CID,
                                          FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(!fido_ctaphid_enqueue_keepalive(NULL, cid, FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* FIFO ordering with a pending response. */
    CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_PROCESSING));
    uint8_t payload[4] = {0xAA, 0x55, 0x01, 0x02};
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 4, payload, 4);
    handle(&e, pkt, 0);
    CHECK(drain_packet(&e, got));
    CHECK(get_be32(got) == cid && got[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    CHECK(got[7] == FIDO_CTAPHID_STATUS_PROCESSING);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == cid && g_resp.cmd == FIDO_CTAPHID_CMD_PING && g_resp.len == 4);
    CHECK(memcmp(g_resp.data, payload, 4) == 0);

    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 4, payload, 4);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_UP_NEEDED));
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cmd == FIDO_CTAPHID_CMD_PING);
    CHECK(drain_packet(&e, got));
    CHECK(got[4] == FIDO_CTAPHID_CMD_KEEPALIVE && got[7] == 2);

    /* Golden ERROR packet layout and padding. */
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_KEEPALIVE, 1, payload, 1);
    handle(&e, pkt, 0);
    CHECK(drain_packet(&e, got));
    memset(expected, 0, sizeof(expected));
    put_be32(expected, cid);
    expected[4] = FIDO_CTAPHID_CMD_ERROR;
    put_be16(expected + 5, 1);
    expected[7] = FIDO_CTAPHID_ERR_INVALID_COMMAND;
    CHECK(memcmp(got, expected, 64) == 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Max response plus 6 reserved keepalive slots stays bounded and ordered. */
    for (uint8_t i = 0; i < FIDO_CTAPHID_KEEPALIVE_SLOTS; i++) {
        CHECK(fido_ctaphid_enqueue_keepalive(
            &e, cid, (i & 1u) ? FIDO_CTAPHID_STATUS_UP_NEEDED
                              : FIDO_CTAPHID_STATUS_PROCESSING));
    }
    CHECK(!fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(fido_ctaphid_tx_pending(&e) == FIDO_CTAPHID_KEEPALIVE_SLOTS);
    static uint8_t big[MAX_MSG];
    fill_pattern(big, MAX_MSG, 0x77);
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_PING, big, MAX_MSG, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == FIDO_CTAPHID_TX_QUEUE_PACKETS);
    for (uint8_t i = 0; i < FIDO_CTAPHID_KEEPALIVE_SLOTS; i++) {
        CHECK(drain_packet(&e, got));
        CHECK(get_be32(got) == cid && got[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
        CHECK(got[7] == ((i & 1u) ? FIDO_CTAPHID_STATUS_UP_NEEDED
                                  : FIDO_CTAPHID_STATUS_PROCESSING));
    }
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == MAX_MSG && g_resp.packets == 129);
    CHECK(memcmp(g_resp.data, big, MAX_MSG) == 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Response enqueue failure with some free space: no partial overwrite,
     * queue CHANNEL_BUSY error after existing frames. */
    uint8_t near_max[MAX_MSG];
    fill_pattern(near_max, 7550, 0x19);
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_PING, near_max, 7550, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 128);
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_PING, big, MAX_MSG, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 129);
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.cid == cid && g_resp.cmd == FIDO_CTAPHID_CMD_PING);
    CHECK(g_resp.len == 7550 && memcmp(g_resp.data, near_max, 7550) == 0);
    expect_error(&e, cid, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Full queue: response enqueue failure must drop safely without adding a
     * frame or corrupting any queued packet. */
    for (uint8_t i = 0; i < FIDO_CTAPHID_KEEPALIVE_SLOTS; i++) {
        CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_PROCESSING));
    }
    send_fragmented(&e, cid, FIDO_CTAPHID_CMD_PING, big, MAX_MSG, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == FIDO_CTAPHID_TX_QUEUE_PACKETS);
    uint8_t extra[4] = {1, 2, 3, 4};
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 4, extra, 4);
    handle(&e, pkt, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == FIDO_CTAPHID_TX_QUEUE_PACKETS);
    for (uint8_t i = 0; i < FIDO_CTAPHID_KEEPALIVE_SLOTS; i++) {
        CHECK(drain_packet(&e, got));
        CHECK(get_be32(got) == cid && got[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
        CHECK(got[7] == FIDO_CTAPHID_STATUS_PROCESSING);
    }
    CHECK(drain_message(&e, &g_resp));
    CHECK(g_resp.len == MAX_MSG && memcmp(g_resp.data, big, MAX_MSG) == 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
}

static void test_packet_validation_and_golden(void)
{
    fido_ctaphid_t e;
    rng_state_t rng;
    engine_init(&e, &rng);

    /* Non-64-byte reports are ignored safely. */
    uint8_t small[63];
    memset(small, 0xFF, sizeof(small));
    uint8_t out64[64];
    fido_ctaphid_handle_packet(&e, small, 0, 0);
    fido_ctaphid_handle_packet(&e, small, 1, 0);
    fido_ctaphid_handle_packet(&e, small, 63, 0);
    fido_ctaphid_handle_packet(&e, small, 65, 0);
    fido_ctaphid_handle_packet(&e, NULL, 64, 0);
    CHECK(fido_ctaphid_tx_pending(&e) == 0);
    CHECK(rng.calls == 0);

    /* NULL API guards. */
    fido_ctaphid_handle_packet(NULL, small, 64, 0);
    fido_ctaphid_tick(NULL, 0);
    fido_ctaphid_reset(NULL);
    fido_ctaphid_init(NULL, NULL, NULL);
    fido_ctaphid_set_handler(NULL, NULL, NULL);
    CHECK(!fido_ctaphid_tx_peek(NULL, out64));
    fido_ctaphid_tx_pop(NULL);
    CHECK(fido_ctaphid_tx_pending(NULL) == 0);
    CHECK(fido_ctaphid_tx_head_token(NULL) == 0);
    CHECK(!fido_ctaphid_dispatch_busy(NULL));
    fido_ctaphid_dispatch_t null_dispatch;
    CHECK(!fido_ctaphid_claim_dispatch(NULL, &null_dispatch));
    CHECK(!fido_ctaphid_complete_dispatch(NULL, 0, 0));
    fido_ctaphid_zeroize_dispatch_buffers(NULL);
    fido_ctaphid_release_dispatch(NULL);

    /* Malformed headers are handled without crashing. */
    uint8_t pkt[64];
    memset(pkt, 0xFF, sizeof(pkt));
    handle(&e, pkt, 0);
    expect_error(&e, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    memset(pkt, 0, sizeof(pkt));
    handle(&e, pkt, 0); /* zero SEQ continuation with no active transaction */
    CHECK(fido_ctaphid_tx_pending(&e) == 0);

    /* Golden INIT and PING wire vectors with fixed CID 0x12345678. */
    fido_ctaphid_init(&e, test_rng, &rng);
    rng_init(&rng);
    rng.values[0] = 0x12345678u;
    rng.count = 1;
    const uint8_t nonce[8] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x11, 0x22};
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    handle(&e, pkt, 0);
    uint8_t got[64];
    CHECK(drain_packet(&e, got));
    const uint8_t golden_init[64] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0x86, 0x00, 0x11,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x11, 0x22,
        0x12, 0x34, 0x56, 0x78,
        0x02, 0x01, 0x00, 0x00, 0x00,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0
    };
    CHECK(memcmp(got, golden_init, 64) == 0);

    uint32_t cid = 0x12345678u;
    uint8_t ping_data[2] = {0xAA, 0x55};
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 2, ping_data, 2);
    handle(&e, pkt, 0);
    CHECK(drain_packet(&e, got));
    const uint8_t golden_ping[64] = {
        0x12, 0x34, 0x56, 0x78, 0x81, 0x00, 0x02,
        0xAA, 0x55
    };
    CHECK(memcmp(got, golden_ping, 64) == 0);

    /* Golden KEEPALIVE status 1 and 2 packets. */
    CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(drain_packet(&e, got));
    const uint8_t golden_keepalive_processing[64] = {
        0x12, 0x34, 0x56, 0x78, 0xBB, 0x00, 0x01, 0x01
    };
    CHECK(memcmp(got, golden_keepalive_processing, 64) == 0);
    CHECK(fido_ctaphid_enqueue_keepalive(&e, cid, FIDO_CTAPHID_STATUS_UP_NEEDED));
    CHECK(drain_packet(&e, got));
    const uint8_t golden_keepalive_up[64] = {
        0x12, 0x34, 0x56, 0x78, 0xBB, 0x00, 0x01, 0x02
    };
    CHECK(memcmp(got, golden_keepalive_up, 64) == 0);

    /* Golden continuation response for a 59-byte PING (seq 0, 2 data bytes). */
    uint8_t data59[59];
    for (uint8_t i = 0; i < 59; i++) {
        data59[i] = i;
    }
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 59, data59, 57);
    handle(&e, pkt, 0);
    make_cont(pkt, cid, 0, data59 + 57, 2);
    handle(&e, pkt, 0);
    CHECK(drain_packet(&e, got));
    const uint8_t golden_init59_head[7] = {
        0x12, 0x34, 0x56, 0x78, 0x81, 0x00, 0x3B
    };
    CHECK(memcmp(got, golden_init59_head, 7) == 0);
    CHECK(memcmp(got + 7, data59, 57) == 0);
    CHECK(drain_packet(&e, got));
    const uint8_t expected_cont[64] = {
        0x12, 0x34, 0x56, 0x78, 0x00,
        0x39, 0x3A
    };
    CHECK(memcmp(got, expected_cont, 7) == 0);
    CHECK(is_zero(got + 7, 57));
}

int main(void)
{
    test_init();
    test_init_resync_aborts_pending();
    test_ping();
    test_msg_and_handlers();
    test_continuations();
    test_busy_concurrency();
    test_cancel();
    test_timeout();
    test_keepalive_and_queue_pressure();
    test_packet_validation_and_golden();

    if (failures) {
        fprintf(stderr, "CTAPHID transport tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS CTAPHID transport tests\n");
    return 0;
}
