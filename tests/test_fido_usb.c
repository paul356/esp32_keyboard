#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "fido_ctaphid.h"
#include "fido_usb.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static int s_critical_depth;

void test_port_enter_critical(portMUX_TYPE *lock)
{
    (void)lock;
    s_critical_depth++;
}

void test_port_exit_critical(portMUX_TYPE *lock)
{
    (void)lock;
    if (s_critical_depth > 0) {
        s_critical_depth--;
    }
}

static int s_owner_task_storage;
static int s_other_task_storage;
static void *s_current_task = &s_owner_task_storage;

void *xTaskGetCurrentTaskHandle(void)
{
    return s_current_task;
}

static uint32_t s_random_value = 0x12345678u;

void esp_fill_random(void *buf, size_t len)
{
    CHECK(s_critical_depth == 0);
    uint8_t *out = (uint8_t *)buf;
    uint32_t value = s_random_value++;
    for (size_t i = 0; i < len; i++) {
        out[i] = (uint8_t)(value >> (8u * (uint8_t)(i & 3u)));
    }
}

static bool s_ready = true;
static bool s_mounted = true;
static bool s_hid_ready = true;
static bool s_report_return = true;
static int s_report_calls;
static uint8_t s_last_report[64];
static uint16_t s_last_report_len;

bool tud_ready(void)
{
    CHECK(s_critical_depth == 0);
    return s_ready;
}

bool tud_mounted(void)
{
    CHECK(s_critical_depth == 0);
    return s_mounted;
}

bool tud_hid_n_ready(uint8_t instance)
{
    CHECK(s_critical_depth == 0);
    return instance == FIDO_USB_HID_INTERFACE && s_hid_ready;
}

bool tud_hid_n_report(uint8_t instance, uint8_t report_id, const void *report,
                      uint16_t len)
{
    CHECK(s_critical_depth == 0);
    s_report_calls++;
    CHECK(instance == FIDO_USB_HID_INTERFACE);
    CHECK(report_id == 0);
    CHECK(len == 64);
    s_last_report_len = len;
    if (report != NULL && len <= sizeof(s_last_report)) {
        memcpy(s_last_report, report, len);
    }
    return s_report_return;
}

/* Linker --wrap hooks confirm every engine entry used by the glue runs with
 * interrupts/critical sections enabled (depth 0). */
static int s_engine_handle_packet_calls;
static int s_engine_reset_calls;
static int s_engine_tick_calls;
static int s_engine_tx_pop_calls;

extern void __real_fido_ctaphid_handle_packet(fido_ctaphid_t *t,
                                              const uint8_t *packet,
                                              size_t len, uint32_t now_ms);
void __wrap_fido_ctaphid_handle_packet(fido_ctaphid_t *t, const uint8_t *packet,
                                       size_t len, uint32_t now_ms)
{
    CHECK(s_critical_depth == 0);
    s_engine_handle_packet_calls++;
    __real_fido_ctaphid_handle_packet(t, packet, len, now_ms);
}

extern void __real_fido_ctaphid_reset(fido_ctaphid_t *t);
void __wrap_fido_ctaphid_reset(fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    s_engine_reset_calls++;
    __real_fido_ctaphid_reset(t);
}

extern void __real_fido_ctaphid_tick(fido_ctaphid_t *t, uint32_t now_ms);
void __wrap_fido_ctaphid_tick(fido_ctaphid_t *t, uint32_t now_ms)
{
    CHECK(s_critical_depth == 0);
    s_engine_tick_calls++;
    __real_fido_ctaphid_tick(t, now_ms);
}

extern bool __real_fido_ctaphid_claim_dispatch(fido_ctaphid_t *t,
                                               fido_ctaphid_dispatch_t *dispatch);
bool __wrap_fido_ctaphid_claim_dispatch(fido_ctaphid_t *t,
                                        fido_ctaphid_dispatch_t *dispatch)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_claim_dispatch(t, dispatch);
}

extern bool __real_fido_ctaphid_complete_dispatch(fido_ctaphid_t *t,
                                                  int handler_rc,
                                                  uint16_t resp_len);
bool __wrap_fido_ctaphid_complete_dispatch(fido_ctaphid_t *t, int handler_rc,
                                           uint16_t resp_len)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_complete_dispatch(t, handler_rc, resp_len);
}

extern bool __real_fido_ctaphid_complete_dispatch_with(
    fido_ctaphid_t *t, int handler_rc, const uint8_t *resp, uint16_t resp_len);
bool __wrap_fido_ctaphid_complete_dispatch_with(fido_ctaphid_t *t,
                                                int handler_rc,
                                                const uint8_t *resp,
                                                uint16_t resp_len)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_complete_dispatch_with(t, handler_rc, resp,
                                                      resp_len);
}

extern bool __real_fido_ctaphid_dispatch_cancelled(const fido_ctaphid_t *t);
bool __wrap_fido_ctaphid_dispatch_cancelled(const fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_dispatch_cancelled(t);
}

extern void __real_fido_ctaphid_zeroize_dispatch_buffers(fido_ctaphid_t *t);
void __wrap_fido_ctaphid_zeroize_dispatch_buffers(fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    __real_fido_ctaphid_zeroize_dispatch_buffers(t);
}

extern void __real_fido_ctaphid_release_dispatch(fido_ctaphid_t *t);
void __wrap_fido_ctaphid_release_dispatch(fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    __real_fido_ctaphid_release_dispatch(t);
}

extern void __real_fido_ctaphid_set_handler(fido_ctaphid_t *t,
                                            fido_ctaphid_handler_fn handler,
                                            void *ctx);
void __wrap_fido_ctaphid_set_handler(fido_ctaphid_t *t,
                                     fido_ctaphid_handler_fn handler, void *ctx)
{
    CHECK(s_critical_depth == 0);
    __real_fido_ctaphid_set_handler(t, handler, ctx);
}

extern bool __real_fido_ctaphid_enqueue_keepalive(fido_ctaphid_t *t,
                                                  uint32_t cid,
                                                  uint8_t status);
bool __wrap_fido_ctaphid_enqueue_keepalive(fido_ctaphid_t *t, uint32_t cid,
                                           uint8_t status)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_enqueue_keepalive(t, cid, status);
}

extern bool __real_fido_ctaphid_tx_peek(const fido_ctaphid_t *t,
                                        uint8_t packet[FIDO_CTAPHID_PACKET_SIZE]);
bool __wrap_fido_ctaphid_tx_peek(const fido_ctaphid_t *t,
                                 uint8_t packet[FIDO_CTAPHID_PACKET_SIZE])
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_tx_peek(t, packet);
}

extern void __real_fido_ctaphid_tx_pop(fido_ctaphid_t *t);
void __wrap_fido_ctaphid_tx_pop(fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    s_engine_tx_pop_calls++;
    __real_fido_ctaphid_tx_pop(t);
}

extern uint16_t __real_fido_ctaphid_tx_pending(const fido_ctaphid_t *t);
uint16_t __wrap_fido_ctaphid_tx_pending(const fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_tx_pending(t);
}

extern uint32_t __real_fido_ctaphid_tx_head_token(const fido_ctaphid_t *t);
uint32_t __wrap_fido_ctaphid_tx_head_token(const fido_ctaphid_t *t)
{
    CHECK(s_critical_depth == 0);
    return __real_fido_ctaphid_tx_head_token(t);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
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

static void feed(const uint8_t pkt[64])
{
    fido_usb_receive(pkt, 64);
}

static void reset_capture(void)
{
    s_report_calls = 0;
    s_last_report_len = 0;
    memset(s_last_report, 0, sizeof(s_last_report));
}

static uint32_t init_channel(void)
{
    reset_capture();
    s_ready = true;
    s_mounted = true;
    s_hid_ready = true;
    s_report_return = true;
    s_random_value = 0x12345678u;
    uint8_t nonce[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t pkt[64];
    make_initial(pkt, FIDO_CTAPHID_BROADCAST_CID, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    feed(pkt);
    fido_usb_tick(0);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == FIDO_CTAPHID_BROADCAST_CID);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_INIT);
    CHECK(s_last_report[6] == 17);
    uint32_t cid = get_be32(s_last_report + 15);
    CHECK(cid == 0x12345678u);
    fido_usb_tx_complete();
    fido_usb_tick(1);
    CHECK(s_report_calls == 1);
    return cid;
}

typedef struct {
    uint32_t cid;
    int calls;
    int critical_depth_in_handler;
    bool send_keepalive;
    bool keepalive_result;
    bool reset_during_handler;
    int return_code;
    uint16_t req_len;
    uint8_t req[64];
} handler_state_t;

static int glue_handler(void *ctx, uint32_t cid, uint8_t cmd, const uint8_t *req,
                        uint16_t req_len, uint8_t *resp, uint16_t resp_cap,
                        uint16_t *resp_len)
{
    handler_state_t *h = (handler_state_t *)ctx;
    h->calls++;
    h->cid = cid;
    h->critical_depth_in_handler = s_critical_depth;
    h->req_len = req_len;
    if (req_len <= sizeof(h->req)) {
        memcpy(h->req, req, req_len);
    }
    if (h->send_keepalive) {
        h->keepalive_result =
            fido_usb_send_keepalive(cid, FIDO_CTAPHID_STATUS_PROCESSING);
    }
    if (h->reset_during_handler) {
        fido_usb_reset();
    }
    if (h->return_code != 0) {
        return h->return_code;
    }
    uint16_t n = req_len <= resp_cap ? req_len : resp_cap;
    if (n > 0) {
        memcpy(resp, req, n);
    }
    *resp_len = n;
    (void)cmd;
    return 0;
}

static void test_tx_failure_retry_and_ordering(void)
{
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    CHECK(cid == 0x12345678u);

    /* Queue a two-packet PING response. */
    uint8_t data[60];
    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(0x30 + i);
    }
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 60, data, 57);
    feed(pkt);
    make_cont(pkt, cid, 0, data + 57, 3);
    feed(pkt);
    reset_capture();

    fido_usb_tick(10);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_PING);
    CHECK(s_last_report[5] == 0 && s_last_report[6] == 60);
    CHECK(memcmp(s_last_report + 7, data, 57) == 0);
    uint8_t first[64];
    memcpy(first, s_last_report, 64);

    /* A failed IN report must not pop the head; the next pump retries it. */
    fido_usb_tx_failed();
    fido_usb_tick(11);
    CHECK(s_report_calls == 2);
    CHECK(memcmp(s_last_report, first, 64) == 0);

    /* report_complete only advances the queue; it does not send from callback. */
    fido_usb_tx_complete();
    CHECK(s_report_calls == 2);
    fido_usb_tick(12);
    CHECK(s_report_calls == 3);
    CHECK(s_last_report[4] == 0);
    CHECK(memcmp(s_last_report + 5, data + 57, 3) == 0);
    uint8_t continuation[64];
    memcpy(continuation, s_last_report, 64);

    /* Fail the continuation too and retry it in place. */
    fido_usb_tx_failed();
    fido_usb_tick(13);
    CHECK(s_report_calls == 4);
    CHECK(memcmp(s_last_report, continuation, 64) == 0);

    fido_usb_tx_complete();
    fido_usb_tick(14);
    CHECK(s_report_calls == 4);

    /* An endpoint-not-ready/refused submission leaves the head queued. */
    s_report_return = false;
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 2, data, 2);
    feed(pkt);
    reset_capture();
    fido_usb_tick(20);
    CHECK(s_report_calls == 1);
    s_report_return = true;
    fido_usb_tick(21);
    CHECK(s_report_calls == 2);
    CHECK(get_be32(s_last_report) == cid && s_last_report[4] == FIDO_CTAPHID_CMD_PING);
    CHECK(s_last_report[6] == 2 && memcmp(s_last_report + 7, data, 2) == 0);
    fido_usb_tx_complete();
    fido_usb_tick(22);

    /* Missing TinyUSB readiness also leaves the queue untouched. */
    s_ready = false;
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 1, data, 1);
    feed(pkt);
    reset_capture();
    fido_usb_tick(30);
    CHECK(s_report_calls == 0);
    s_ready = true;
    fido_usb_tick(31);
    CHECK(s_report_calls == 1);
    fido_usb_tx_complete();
}

static void test_deferred_handler_and_keepalive(void)
{
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.send_keepalive = true;
    fido_usb_set_handler(glue_handler, &hs);

    uint8_t data[5] = {0x10, 0x20, 0x30, 0x40, 0x50};
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 5, data, 5);
    feed(pkt);

    /* The handler is deferred: nothing runs inside fido_usb_receive. */
    CHECK(hs.calls == 0);
    CHECK(s_report_calls == 0);

    reset_capture();
    fido_usb_tick(100);
    CHECK(hs.calls == 1);
    CHECK(hs.cid == cid && hs.req_len == 5);
    CHECK(memcmp(hs.req, data, 5) == 0);
    CHECK(hs.critical_depth_in_handler == 0);
    CHECK(hs.keepalive_result);
    /* handler's keepalive was pumped from task context, before its response. */
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    CHECK(s_last_report[5] == 0 && s_last_report[6] == 1);
    CHECK(s_last_report[7] == FIDO_CTAPHID_STATUS_PROCESSING);

    fido_usb_tx_complete();
    fido_usb_tick(101);
    CHECK(s_report_calls == 2);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_MSG);
    CHECK(s_last_report[5] == 0 && s_last_report[6] == 5);
    CHECK(memcmp(s_last_report + 7, data, 5) == 0);
    fido_usb_tx_complete();
    fido_usb_tick(102);
    CHECK(s_report_calls == 2);

    /* Handler error becomes an ERROR response outside the critical section. */
    hs.send_keepalive = false;
    hs.return_code = FIDO_CTAPHID_ERR_INVALID_PARAMETER;
    reset_capture();
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 5, data, 5);
    feed(pkt);
    CHECK(hs.calls == 1);
    fido_usb_tick(110);
    CHECK(hs.calls == 2);
    CHECK(hs.critical_depth_in_handler == 0);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[6] == 1);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_INVALID_PARAMETER);
    fido_usb_tx_complete();
    fido_usb_tick(111);

    /* Deferred dispatch blocks new requests with CHANNEL_BUSY until claimed. */
    hs.return_code = 0;
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 5, data, 5);
    feed(pkt);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 1, data, 1);
    feed(pkt);
    reset_capture();
    fido_usb_tick(120); /* dispatches MSG and queues PING's busy error */
    CHECK(hs.calls == 3);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    fido_usb_tx_complete();
    fido_usb_tick(121);
    CHECK(s_report_calls == 2);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_MSG);
    fido_usb_tx_complete();
    fido_usb_tick(122);
    CHECK(s_report_calls == 2);
}

static void test_reset_and_cancel_during_handler(void)
{
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.reset_during_handler = true;
    fido_usb_set_handler(glue_handler, &hs);

    uint8_t data[4] = {1, 2, 3, 4};
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 4, data, 4);
    feed(pkt);
    reset_capture();
    fido_usb_tick(200); /* handler calls fido_usb_reset() */
    CHECK(hs.calls == 1);
    CHECK(hs.critical_depth_in_handler == 0);
    CHECK(s_report_calls == 0); /* response suppressed by pending reset */
    fido_usb_tick(201);         /* performs deferred reset */
    CHECK(s_report_calls == 0);

    /* The old CID is gone and receives INVALID_CHANNEL; pending RX is zeroed. */
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 200, data, 4);
    feed(pkt);
    fido_usb_reset();
    fido_usb_tick(202);
    /* Packets are dropped while reset is pending; after tick fresh INIT is needed. */
    reset_capture();
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 4, data, 4);
    feed(pkt);
    fido_usb_tick(203);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    fido_usb_tx_complete();

    /* CANCEL targeting a deferred request suppresses handler invocation. */
    reset_capture();
    s_random_value = 0x33333333u;
    fido_usb_init();
    uint32_t cid2 = init_channel();
    hs.reset_during_handler = false;
    hs.calls = 0;
    fido_usb_set_handler(glue_handler, &hs);
    make_initial(pkt, cid2, FIDO_CTAPHID_CMD_MSG, 4, data, 4);
    feed(pkt);
    make_initial(pkt, cid2, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    feed(pkt);
    reset_capture();
    fido_usb_tick(300);
    CHECK(hs.calls == 0);
    CHECK(s_report_calls == 0);
}

static void test_init_resync_inflight_token(void)
{
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    uint8_t data[100];
    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)i;
    }
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 100, data, 57);
    feed(pkt);
    make_cont(pkt, cid, 0, data + 57, 43);
    feed(pkt);
    fido_usb_tick(400);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_PING);

    /* INIT resync purges the in-flight packet's queued head and enqueues an
     * INIT response. Completion of the old transfer must not pop the new head. */
    uint8_t nonce[8] = {7, 6, 5, 4, 3, 2, 1, 0};
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    feed(pkt);
    fido_usb_tick(401);
    CHECK(s_report_calls == 1); /* old transfer still in flight */
    fido_usb_tx_complete();
    fido_usb_tick(402);
    CHECK(s_report_calls == 2);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_INIT);
    CHECK(s_last_report[6] == 17);
    CHECK(memcmp(s_last_report + 7, nonce, 8) == 0);
    fido_usb_tx_complete();
    fido_usb_tick(403);
    CHECK(s_report_calls == 2);
}

static void test_rx_queue_burst_and_overflow(void)
{
    reset_capture();
    s_current_task = &s_owner_task_storage;
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    uint8_t value = 0x5A;
    uint8_t pkt[64];
    /* One extra report over the ring capacity must be dropped, not
     * overwrite older queued reports. */
    for (uint32_t i = 0; i < FIDO_USB_RX_QUEUE_REPORTS + 1u; i++) {
        make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 1, &value, 1);
        feed(pkt);
    }
    fido_usb_tick(500);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_PING);
    CHECK(s_last_report[6] == 1 && s_last_report[7] == value);

    for (uint32_t i = 1; i < FIDO_USB_RX_QUEUE_REPORTS; i++) {
        fido_usb_tx_complete();
        fido_usb_tick(501 + i);
        CHECK(s_report_calls == (int)(i + 1));
        CHECK(get_be32(s_last_report) == cid);
        CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_PING);
        CHECK(s_last_report[6] == 1 && s_last_report[7] == value);
    }
    fido_usb_tx_complete();
    fido_usb_tick(600);
    CHECK(s_report_calls == (int)FIDO_USB_RX_QUEUE_REPORTS);
    CHECK(s_engine_handle_packet_calls > 0);
}

static void test_rx_queue_reset_with_pending_reports(void)
{
    reset_capture();
    s_current_task = &s_owner_task_storage;
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    uint8_t data[4] = {0x11, 0x22, 0x33, 0x44};
    uint8_t pkt[64];
    for (int i = 0; i < 3; i++) {
        make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 4, data, 4);
        feed(pkt);
    }
    fido_usb_reset();
    fido_usb_tick(700);
    CHECK(s_report_calls == 0);
    CHECK(s_engine_reset_calls > 0);

    /* The pre-reset reports are discarded and the old CID is invalid. */
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 4, data, 4);
    feed(pkt);
    fido_usb_tick(701);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    fido_usb_tx_complete();
}

static void test_keepalive_non_owner_queue(void)
{
    reset_capture();
    s_current_task = &s_owner_task_storage;
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    s_current_task = &s_other_task_storage;
    CHECK(!fido_usb_send_keepalive(cid, 0u));
    CHECK(!fido_usb_send_keepalive(cid, 3u));
    CHECK(fido_usb_send_keepalive(cid, FIDO_CTAPHID_STATUS_UP_NEEDED));
    CHECK(s_report_calls == 0); /* queued, not pumped by a non-owner task */

    s_current_task = &s_owner_task_storage;
    fido_usb_tick(800);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    CHECK(s_last_report[6] == 1);
    CHECK(s_last_report[7] == FIDO_CTAPHID_STATUS_UP_NEEDED);
    fido_usb_tx_complete();
    fido_usb_tick(801);

    s_current_task = &s_other_task_storage;
    for (uint32_t i = 0; i < FIDO_USB_KEEPALIVE_QUEUE_REQUESTS; i++) {
        CHECK(fido_usb_send_keepalive(cid, FIDO_CTAPHID_STATUS_PROCESSING));
    }
    CHECK(!fido_usb_send_keepalive(cid, FIDO_CTAPHID_STATUS_PROCESSING));
    s_current_task = &s_owner_task_storage;
    fido_usb_tick(802);
    CHECK(s_report_calls == 2);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    fido_usb_tx_complete();
}


/* ------------------------------------------------------------------------- */
/* Async/deferred handler + transport-owned response buffer tests.           */
/* ------------------------------------------------------------------------- */

typedef struct {
    int calls;
    uint32_t cid;
    uint8_t cmd;
    uint16_t req_len;
    uint8_t req[64];
} defer_handler_state_t;

static int defer_handler(void *ctx, uint32_t cid, uint8_t cmd,
                         const uint8_t *req, uint16_t req_len, uint8_t *resp,
                         uint16_t resp_cap, uint16_t *resp_len)
{
    defer_handler_state_t *h = (defer_handler_state_t *)ctx;
    h->calls++;
    h->cid = cid;
    h->cmd = cmd;
    h->req_len = req_len;
    if (req_len <= sizeof(h->req) && req != NULL) {
        memcpy(h->req, req, req_len);
    }
    (void)resp;
    (void)resp_cap;
    *resp_len = 0;
    return FIDO_CTAPHID_HANDLER_DEFER;
}

static int s_defer_notify_calls;
static void *s_defer_notify_seen;
static bool s_defer_notify_critical_ok = true;

static void defer_notify(void *ctx)
{
    if (s_critical_depth != 0) {
        s_defer_notify_critical_ok = false;
    }
    s_defer_notify_calls++;
    s_defer_notify_seen = ctx;
}

static void test_deferred_dispatch_and_late_response(void)
{
    reset_capture();
    s_current_task = &s_owner_task_storage;
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    defer_handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    s_defer_notify_calls = 0;
    s_defer_notify_seen = NULL;
    s_defer_notify_critical_ok = true;
    fido_usb_set_handler(defer_handler, &hs);
    fido_usb_set_deferred_notify(defer_notify, &hs);

    uint8_t data[5] = {0x10, 0x20, 0x30, 0x40, 0x50};
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 5, data, 5);
    feed(pkt);
    CHECK(hs.calls == 0);
    CHECK(s_report_calls == 0);

    /* The owner tick invokes the handler; it returns DEFER and arms the
     * transport-owned deferred response state, notifying the worker. */
    fido_usb_tick(900);
    CHECK(hs.calls == 1);
    CHECK(hs.cid == cid && hs.cmd == FIDO_CTAPHID_CMD_MSG);
    CHECK(hs.req_len == 5 && memcmp(hs.req, data, 5) == 0);
    CHECK(s_defer_notify_calls == 1);
    CHECK(s_defer_notify_seen == &hs);
    CHECK(s_defer_notify_critical_ok);
    CHECK(s_report_calls == 0);

    /* While deferred, a new request receives CHANNEL_BUSY and does not
     * invoke the handler or disturb the pending request. */
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 1, data, 1);
    feed(pkt);
    fido_usb_tick(901);
    CHECK(hs.calls == 1);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[6] == 1);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    fido_usb_tx_complete();
    fido_usb_tick(902);

    /* The worker (non-owner task) queues keepalive requests while waiting;
     * the owner tick drains and sends them. */
    reset_capture();
    s_current_task = &s_other_task_storage;
    CHECK(fido_usb_send_keepalive(cid, FIDO_CTAPHID_STATUS_UP_NEEDED));
    CHECK(fido_usb_send_keepalive(cid, FIDO_CTAPHID_STATUS_PROCESSING));
    CHECK(s_report_calls == 0);
    s_current_task = &s_owner_task_storage;
    fido_usb_tick(903);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    CHECK(s_last_report[5] == 0 && s_last_report[6] == 1);
    CHECK(s_last_report[7] == FIDO_CTAPHID_STATUS_UP_NEEDED);
    fido_usb_tx_complete();
    fido_usb_tick(904);
    CHECK(s_report_calls == 2);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_KEEPALIVE);
    CHECK(s_last_report[7] == FIDO_CTAPHID_STATUS_PROCESSING);
    fido_usb_tx_complete();
    fido_usb_tick(905);

    /* Late response validation: wrong CID, overlong, NULL with data and a
     * duplicate response are all rejected without touching the transport. */
    reset_capture();
    uint8_t response[5] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5};
    s_current_task = &s_other_task_storage;
    CHECK(!fido_usb_deferred_respond(cid + 1u, 0, response, 5));
    CHECK(!fido_usb_deferred_respond(cid, 0, response,
                                     FIDO_USB_DEFERRED_RESPONSE_MAX + 1u));
    CHECK(!fido_usb_deferred_respond(cid, 0, NULL, 1));
    CHECK(fido_usb_deferred_respond(cid, 0, response, 5));
    CHECK(!fido_usb_deferred_respond(cid, 0, response, 5));
    memset(response, 0, sizeof(response)); /* transport must own its copy */
    CHECK(s_report_calls == 0);

    /* The owner tick completes the deferred dispatch from the copied buffer. */
    s_current_task = &s_owner_task_storage;
    fido_usb_tick(906);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_MSG);
    CHECK(s_last_report[5] == 0 && s_last_report[6] == 5);
    static const uint8_t expected_resp[5] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5};
    CHECK(memcmp(s_last_report + 7, expected_resp, 5) == 0);
    fido_usb_tx_complete();
    fido_usb_tick(907);
    CHECK(s_report_calls == 1);
    CHECK(!fido_usb_deferred_cancelled());

    /* A fresh deferred request still works after completion. */
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 2, data, 2);
    feed(pkt);
    fido_usb_tick(908);
    CHECK(hs.calls == 2);
    CHECK(s_defer_notify_calls == 2);
    s_current_task = &s_other_task_storage;
    CHECK(fido_usb_deferred_respond(cid, 0, expected_resp, 5));
    s_current_task = &s_owner_task_storage;
    fido_usb_tick(909);
    CHECK(s_report_calls == 2);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_MSG);
    CHECK(s_last_report[6] == 5);
    fido_usb_tx_complete();
    fido_usb_tick(910);

    /* CTAP2-sized deferred response (2048 bytes) is accepted and sent with
     * the CTAPHID CBOR command and correct BCNT; the next request still works
     * after the transport drains/resets. */
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_CBOR, 2, data, 2);
    feed(pkt);
    fido_usb_tick(911);
    CHECK(hs.calls == 3);
    CHECK(hs.cmd == FIDO_CTAPHID_CMD_CBOR);
    static uint8_t big_resp[FIDO_USB_DEFERRED_RESPONSE_MAX];
    memset(big_resp, 0x5A, sizeof(big_resp));
    s_current_task = &s_other_task_storage;
    CHECK(!fido_usb_deferred_respond(cid, 0, big_resp,
                                     FIDO_USB_DEFERRED_RESPONSE_MAX + 1u));
    CHECK(fido_usb_deferred_respond(cid, 0, big_resp, sizeof(big_resp)));
    s_current_task = &s_owner_task_storage;
    reset_capture();
    fido_usb_tick(912);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_CBOR);
    CHECK(s_last_report[5] == (uint8_t)(sizeof(big_resp) >> 8));
    CHECK(s_last_report[6] == (uint8_t)sizeof(big_resp));
    CHECK(s_last_report[7] == 0x5A);
}

static void test_deferred_error_and_missing_notify(void)
{
    reset_capture();
    s_current_task = &s_owner_task_storage;
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    defer_handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    s_defer_notify_calls = 0;
    fido_usb_set_handler(defer_handler, &hs);
    fido_usb_set_deferred_notify(NULL, NULL);

    uint8_t data[3] = {1, 2, 3};
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 3, data, 3);
    feed(pkt);
    fido_usb_tick(1000);
    CHECK(hs.calls == 1);
    CHECK(s_defer_notify_calls == 0);
    CHECK(s_report_calls == 0);

    /* Deferred handler error maps to an ERROR packet on completion. */
    s_current_task = &s_other_task_storage;
    CHECK(fido_usb_deferred_respond(cid, FIDO_CTAPHID_ERR_INVALID_PARAMETER,
                                    NULL, 0));
    s_current_task = &s_owner_task_storage;
    fido_usb_tick(1001);
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[6] == 1);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_INVALID_PARAMETER);
    fido_usb_tx_complete();
    fido_usb_tick(1002);
}

static void test_deferred_cancel_reset_and_init_resync(void)
{
    /* CANCEL targets only the deferred request; worker observes cancellation,
     * late response is rejected and no response is emitted. */
    reset_capture();
    s_current_task = &s_owner_task_storage;
    s_random_value = 0x12345678u;
    fido_usb_init();
    uint32_t cid = init_channel();
    reset_capture();

    defer_handler_state_t hs;
    memset(&hs, 0, sizeof(hs));
    s_defer_notify_calls = 0;
    fido_usb_set_handler(defer_handler, &hs);
    fido_usb_set_deferred_notify(defer_notify, &hs);

    uint8_t data[4] = {1, 2, 3, 4};
    uint8_t pkt[64];
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 4, data, 4);
    feed(pkt);
    fido_usb_tick(1100);
    CHECK(hs.calls == 1 && s_defer_notify_calls == 1);
    CHECK(!fido_usb_deferred_cancelled());

    make_initial(pkt, cid, FIDO_CTAPHID_CMD_CANCEL, 0, NULL, 0);
    feed(pkt);
    fido_usb_tick(1101);
    CHECK(hs.calls == 1);
    CHECK(fido_usb_deferred_cancelled());
    CHECK(s_report_calls == 0);
    CHECK(!fido_usb_deferred_respond(cid, 0, data, sizeof(data)));
    fido_usb_tick(1102);
    CHECK(s_report_calls == 0);

    /* A new request re-arms the deferred state cleanly. */
    memset(&hs, 0, sizeof(hs));
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 2, data, 2);
    feed(pkt);
    fido_usb_tick(1103);
    CHECK(hs.calls == 1 && s_defer_notify_calls == 2);
    CHECK(!fido_usb_deferred_cancelled());
    s_current_task = &s_other_task_storage;
    CHECK(fido_usb_deferred_respond(cid, 0, data, 2));
    s_current_task = &s_owner_task_storage;
    fido_usb_tick(1104);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_MSG);
    fido_usb_tx_complete();
    fido_usb_tick(1105);

    /* USB reset/suspend cancels the deferred request, releases the dispatch,
     * drops late responses and invalidates the channel. */
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    cid = init_channel();
    reset_capture();
    memset(&hs, 0, sizeof(hs));
    s_defer_notify_calls = 0;
    fido_usb_set_handler(defer_handler, &hs);
    fido_usb_set_deferred_notify(defer_notify, &hs);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 4, data, 4);
    feed(pkt);
    fido_usb_tick(1200);
    CHECK(hs.calls == 1 && !fido_usb_deferred_cancelled());
    fido_usb_reset();
    fido_usb_tick(1201);
    CHECK(fido_usb_deferred_cancelled());
    CHECK(!fido_usb_deferred_respond(cid, 0, data, sizeof(data)));
    CHECK(s_report_calls == 0);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_PING, 1, data, 1);
    feed(pkt);
    fido_usb_tick(1202);
    CHECK(s_report_calls == 1);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_ERROR);
    CHECK(s_last_report[7] == FIDO_CTAPHID_ERR_INVALID_CHANNEL);
    fido_usb_tx_complete();
    fido_usb_tick(1203);

    /* INIT resync on the allocated CID cancels the deferred dispatch while
     * keeping the channel allocation and returning the INIT response. */
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    cid = init_channel();
    reset_capture();
    memset(&hs, 0, sizeof(hs));
    s_defer_notify_calls = 0;
    fido_usb_set_handler(defer_handler, &hs);
    fido_usb_set_deferred_notify(defer_notify, &hs);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 4, data, 4);
    feed(pkt);
    fido_usb_tick(1300);
    CHECK(hs.calls == 1);
    uint8_t nonce[8] = {9, 8, 7, 6, 5, 4, 3, 2};
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_INIT, 8, nonce, 8);
    feed(pkt);
    fido_usb_tick(1301);
    CHECK(fido_usb_deferred_cancelled());
    CHECK(!fido_usb_deferred_respond(cid, 0, data, sizeof(data)));
    CHECK(s_report_calls == 1);
    CHECK(get_be32(s_last_report) == cid);
    CHECK(s_last_report[4] == FIDO_CTAPHID_CMD_INIT);
    CHECK(s_last_report[6] == 17);
    CHECK(memcmp(s_last_report + 7, nonce, 8) == 0);
    fido_usb_tx_complete();
    fido_usb_tick(1302);
    CHECK(s_report_calls == 1);
    CHECK(hs.calls == 1);

    /* fido_usb_init() clears all deferred state and rejects late responses. */
    reset_capture();
    s_random_value = 0x12345678u;
    fido_usb_init();
    cid = init_channel();
    reset_capture();
    memset(&hs, 0, sizeof(hs));
    fido_usb_set_handler(defer_handler, &hs);
    fido_usb_set_deferred_notify(defer_notify, &hs);
    make_initial(pkt, cid, FIDO_CTAPHID_CMD_MSG, 4, data, 4);
    feed(pkt);
    fido_usb_tick(1400);
    CHECK(hs.calls == 1);
    fido_usb_init();
    CHECK(!fido_usb_deferred_cancelled());
    CHECK(!fido_usb_deferred_respond(cid, 0, data, sizeof(data)));
}

int main(void)
{
    test_tx_failure_retry_and_ordering();
    test_deferred_handler_and_keepalive();
    test_reset_and_cancel_during_handler();
    test_init_resync_inflight_token();
    test_rx_queue_burst_and_overflow();
    test_rx_queue_reset_with_pending_reports();
    test_keepalive_non_owner_queue();
    test_deferred_dispatch_and_late_response();
    test_deferred_error_and_missing_notify();
    test_deferred_cancel_reset_and_init_resync();
    CHECK(s_engine_handle_packet_calls > 0);
    CHECK(s_engine_reset_calls > 0);
    CHECK(s_engine_tick_calls > 0);
    CHECK(s_engine_tx_pop_calls > 0);
    CHECK(s_critical_depth == 0);

    if (failures) {
        fprintf(stderr, "FIDO USB glue tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS FIDO USB glue tests\n");
    return 0;
}
