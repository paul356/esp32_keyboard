/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure C CTAPHID transport engine.
 */

#include <string.h>

#include "fido_ctaphid.h"

_Static_assert(FIDO_CTAPHID_PACKET_SIZE == 64u, "CTAPHID report must be 64 bytes");
_Static_assert(FIDO_CTAPHID_INIT_DATA_SIZE + 7u == FIDO_CTAPHID_PACKET_SIZE,
               "initial packet data area must be 57 bytes");
_Static_assert(FIDO_CTAPHID_CONT_DATA_SIZE + 5u == FIDO_CTAPHID_PACKET_SIZE,
               "continuation packet data area must be 59 bytes");
_Static_assert(FIDO_CTAPHID_INIT_DATA_SIZE +
                       (FIDO_CTAPHID_MAX_SEQ + 1u) * FIDO_CTAPHID_CONT_DATA_SIZE ==
                   FIDO_CTAPHID_MAX_MESSAGE_SIZE,
               "maximum message size must be 57 + 128 * 59 = 7609");
_Static_assert(FIDO_CTAPHID_MAX_RESPONSE_PACKETS * FIDO_CTAPHID_CONT_DATA_SIZE >=
                   FIDO_CTAPHID_MAX_MESSAGE_SIZE,
               "maximum response must fit in 129 frames");
_Static_assert((FIDO_CTAPHID_MAX_RESPONSE_PACKETS - 1u) * FIDO_CTAPHID_CONT_DATA_SIZE +
                       FIDO_CTAPHID_INIT_DATA_SIZE - FIDO_CTAPHID_CONT_DATA_SIZE <
                   FIDO_CTAPHID_MAX_MESSAGE_SIZE,
               "128 response frames cannot carry the maximum message");
_Static_assert(FIDO_CTAPHID_TX_QUEUE_PACKETS >= FIDO_CTAPHID_MAX_RESPONSE_PACKETS,
               "TX queue must hold a maximum-length response");
_Static_assert(FIDO_CTAPHID_TX_QUEUE_PACKETS == 135u,
               "TX queue must reserve 129 response frames plus 6 control frames");
_Static_assert(FIDO_CTAPHID_MAX_CHANNELS <= 255u, "channel count must fit uint8_t");

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void write_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static int channel_index(const fido_ctaphid_t *t, uint32_t cid)
{
    for (uint8_t i = 0; i < t->channel_count; i++) {
        if (t->channels[i] == cid) {
            return (int)i;
        }
    }
    return -1;
}

static bool channel_allocated(const fido_ctaphid_t *t, uint32_t cid)
{
    return channel_index(t, cid) >= 0;
}

static uint16_t txq_free(const fido_ctaphid_t *t)
{
    return (uint16_t)(FIDO_CTAPHID_TX_QUEUE_PACKETS - t->txq_count);
}

static bool txq_push(fido_ctaphid_t *t, const uint8_t packet[FIDO_CTAPHID_PACKET_SIZE])
{
    if (t->txq_count >= FIDO_CTAPHID_TX_QUEUE_PACKETS) {
        return false;
    }
    uint16_t idx = (uint16_t)((t->txq_head + t->txq_count) %
                              FIDO_CTAPHID_TX_QUEUE_PACKETS);
    memcpy(t->txq[idx], packet, FIDO_CTAPHID_PACKET_SIZE);
    t->txq_count++;
    return true;
}

static bool txq_push_zero_padded(fido_ctaphid_t *t, uint32_t cid, uint8_t cmd,
                                 uint16_t bcnt, const uint8_t *data, uint16_t data_len)
{
    uint8_t packet[FIDO_CTAPHID_PACKET_SIZE];
    memset(packet, 0, sizeof(packet));
    write_be32(packet, cid);
    packet[4] = cmd;
    write_be16(packet + 5, bcnt);
    if (data_len > 0u && data != NULL) {
        memcpy(packet + 7, data, data_len);
    }
    return txq_push(t, packet);
}

static bool enqueue_error(fido_ctaphid_t *t, uint32_t cid, uint8_t code)
{
    return txq_push_zero_padded(t, cid, FIDO_CTAPHID_CMD_ERROR, 1u, &code, 1u);
}

static bool enqueue_response(fido_ctaphid_t *t, uint32_t cid, uint8_t cmd,
                             const uint8_t *payload, uint16_t len)
{
    if (t == NULL || len > FIDO_CTAPHID_MAX_MESSAGE_SIZE) {
        return false;
    }
    if (len > 0u && payload == NULL) {
        return false;
    }

    uint32_t frames = 1u;
    if (len > FIDO_CTAPHID_INIT_DATA_SIZE) {
        uint32_t remaining = (uint32_t)len - FIDO_CTAPHID_INIT_DATA_SIZE;
        frames += (remaining + FIDO_CTAPHID_CONT_DATA_SIZE - 1u) /
                  FIDO_CTAPHID_CONT_DATA_SIZE;
    }
    if (frames > FIDO_CTAPHID_MAX_RESPONSE_PACKETS || txq_free(t) < frames) {
        return false;
    }

    uint16_t first = len < FIDO_CTAPHID_INIT_DATA_SIZE ? len
                                                       : (uint16_t)FIDO_CTAPHID_INIT_DATA_SIZE;
    if (!txq_push_zero_padded(t, cid, cmd, len, payload, first)) {
        return false;
    }

    uint16_t offset = first;
    uint8_t seq = 0u;
    uint8_t packet[FIDO_CTAPHID_PACKET_SIZE];
    while (offset < len) {
        memset(packet, 0, sizeof(packet));
        write_be32(packet, cid);
        packet[4] = seq;
        uint16_t chunk = (uint16_t)(len - offset);
        if (chunk > FIDO_CTAPHID_CONT_DATA_SIZE) {
            chunk = (uint16_t)FIDO_CTAPHID_CONT_DATA_SIZE;
        }
        memcpy(packet + 5, payload + offset, chunk);
        if (!txq_push(t, packet)) {
            /* The caller guarantees space for all frames before pushing. */
            return false;
        }
        seq++;
        offset = (uint16_t)(offset + chunk);
    }
    return true;
}

static bool enqueue_response_or_busy(fido_ctaphid_t *t, uint32_t cid, uint8_t cmd,
                                     const uint8_t *payload, uint16_t len)
{
    if (enqueue_response(t, cid, cmd, payload, len)) {
        return true;
    }
    /* Never overwrite queued response packets; report queue pressure instead
     * when there is room for one error packet. */
    if (txq_free(t) >= 1u) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    }
    return false;
}

static void abort_rx(fido_ctaphid_t *t)
{
    if (t->rx_received > 0u && t->rx_received <= FIDO_CTAPHID_MAX_MESSAGE_SIZE) {
        memset(t->rx_buf, 0, t->rx_received);
    }
    t->rx_active = false;
    t->rx_cid = 0u;
    t->rx_cmd = 0u;
    t->rx_bcnt = 0u;
    t->rx_received = 0u;
    t->rx_next_seq = 0u;
    t->rx_last_ms = 0u;
}

static void clear_pending_dispatch(fido_ctaphid_t *t)
{
    if (!t->dispatch_pending || t->dispatch_claimed) {
        return;
    }
    if (t->dispatch_len > 0u) {
        memset(t->rx_buf, 0, t->dispatch_len);
    }
    memset(t->resp_buf, 0, sizeof(t->resp_buf));
    t->dispatch_pending = false;
    t->dispatch_cancelled = false;
    t->dispatch_cid = 0u;
    t->dispatch_cmd = 0u;
    t->dispatch_len = 0u;
}

static bool cancel_request_for_cid(fido_ctaphid_t *t, uint32_t cid)
{
    bool matched = false;
    if (t->rx_active && t->rx_cid == cid) {
        abort_rx(t);
        matched = true;
    }
    if (t->dispatch_pending && t->dispatch_cid == cid) {
        clear_pending_dispatch(t);
        matched = true;
    }
    if (t->dispatch_claimed && t->dispatch_cid == cid) {
        t->dispatch_pending = false;
        t->dispatch_cancelled = true;
        matched = true;
    }
    return matched;
}

static void txq_purge_cid(fido_ctaphid_t *t, uint32_t cid)
{
    if (t->txq_count == 0u) {
        return;
    }
    bool head_removed = (read_be32(t->txq[t->txq_head]) == cid);
    uint16_t old_count = t->txq_count;
    uint16_t keep = 0u;
    for (uint16_t i = 0; i < old_count; i++) {
        uint16_t src = (uint16_t)((t->txq_head + i) % FIDO_CTAPHID_TX_QUEUE_PACKETS);
        if (read_be32(t->txq[src]) == cid) {
            continue;
        }
        if (keep != i) {
            uint16_t dst =
                (uint16_t)((t->txq_head + keep) % FIDO_CTAPHID_TX_QUEUE_PACKETS);
            memcpy(t->txq[dst], t->txq[src], FIDO_CTAPHID_PACKET_SIZE);
        }
        keep++;
    }
    for (uint16_t i = keep; i < old_count; i++) {
        uint16_t idx = (uint16_t)((t->txq_head + i) % FIDO_CTAPHID_TX_QUEUE_PACKETS);
        memset(t->txq[idx], 0, FIDO_CTAPHID_PACKET_SIZE);
    }
    t->txq_count = keep;
    if (head_removed) {
        t->tx_head_token++;
    }
}

static void complete_request(fido_ctaphid_t *t, uint32_t cid, uint8_t cmd,
                             uint16_t len)
{
    t->rx_active = false;
    t->rx_cid = 0u;
    t->rx_cmd = 0u;
    t->rx_bcnt = 0u;
    t->rx_received = 0u;
    t->rx_next_seq = 0u;
    t->rx_last_ms = 0u;

    if (cmd == FIDO_CTAPHID_CMD_PING) {
        (void)enqueue_response_or_busy(t, cid, FIDO_CTAPHID_CMD_PING, t->rx_buf, len);
        if (len > 0u) {
            memset(t->rx_buf, 0, len);
        }
        return;
    }

    if (cmd == FIDO_CTAPHID_CMD_MSG || cmd == FIDO_CTAPHID_CMD_CBOR) {
        if (t->handler == NULL) {
            (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
            if (len > 0u) {
                memset(t->rx_buf, 0, len);
            }
            return;
        }
        /* Defer the handler to task context outside the transport lock. */
        t->dispatch_pending = true;
        t->dispatch_claimed = false;
        t->dispatch_cancelled = false;
        t->dispatch_cid = cid;
        t->dispatch_cmd = cmd;
        t->dispatch_len = len;
    }
}

static void build_init_payload(uint8_t payload[17], const uint8_t *packet,
                               uint32_t assigned_cid)
{
    memcpy(payload, packet + 7, 8u);
    write_be32(payload + 8, assigned_cid);
    payload[12] = FIDO_CTAPHID_PROTOCOL_VERSION;
    payload[13] = FIDO_CTAPHID_DEVICE_MAJOR;
    payload[14] = FIDO_CTAPHID_DEVICE_MINOR;
    payload[15] = FIDO_CTAPHID_DEVICE_BUILD;
    payload[16] = FIDO_CTAPHID_CAPABILITIES;
}

static void enqueue_init_response(fido_ctaphid_t *t, uint32_t response_cid,
                                  uint32_t assigned_cid, const uint8_t *packet)
{
    uint8_t payload[17];
    build_init_payload(payload, packet, assigned_cid);
    if (!enqueue_response(t, response_cid, FIDO_CTAPHID_CMD_INIT, payload,
                          sizeof(payload))) {
        if (txq_free(t) >= 1u) {
            (void)enqueue_error(t, response_cid, FIDO_CTAPHID_ERR_OTHER);
        }
    }
}

static void handle_init(fido_ctaphid_t *t, uint32_t cid, uint16_t bcnt,
                        const uint8_t *packet)
{
    if (cid != FIDO_CTAPHID_BROADCAST_CID) {
        if (!channel_allocated(t, cid)) {
            (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
            return;
        }
        if (bcnt != 8u) {
            (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_LENGTH);
            return;
        }
        /* CTAP resynchronization on an allocated CID: cancel any in-flight
         * transaction and queued frames for this channel, keep the channel
         * allocation unchanged, and answer on the same CID. */
        (void)cancel_request_for_cid(t, cid);
        txq_purge_cid(t, cid);
        enqueue_init_response(t, cid, cid, packet);
        return;
    }

    if (bcnt != 8u) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_LENGTH);
        return;
    }
    if (t->channel_count >= FIDO_CTAPHID_MAX_CHANNELS) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
        return;
    }
    if (t->rng == NULL) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_OTHER);
        return;
    }

    uint32_t new_cid = 0u;
    bool allocated = false;
    for (uint32_t attempt = 0; attempt < FIDO_CTAPHID_MAX_RNG_RETRIES; attempt++) {
        uint32_t candidate = t->rng(t->rng_ctx);
        if (candidate == 0u || candidate == FIDO_CTAPHID_BROADCAST_CID) {
            continue;
        }
        if (channel_index(t, candidate) >= 0) {
            continue;
        }
        new_cid = candidate;
        allocated = true;
        break;
    }
    if (!allocated) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_OTHER);
        return;
    }

    uint8_t payload[17];
    build_init_payload(payload, packet, new_cid);
    if (!enqueue_response(t, cid, FIDO_CTAPHID_CMD_INIT, payload, sizeof(payload))) {
        /* Keep the channel table untouched when no response can be queued. */
        if (txq_free(t) >= 1u) {
            (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_OTHER);
        }
        return;
    }
    t->channels[t->channel_count++] = new_cid;
}

static void handle_cancel(fido_ctaphid_t *t, uint32_t cid, uint16_t bcnt)
{
    /* CTAP 2.x section 11.2.9.1.5: CANCEL never produces a response. It is
     * ignored unless it targets an allocated CID with BCNT=0 and that CID has
     * an active request/reassembly or pending deferred dispatch. Completed
     * queued response frames are not purged. */
    if (bcnt != 0u || !channel_allocated(t, cid)) {
        return;
    }
    (void)cancel_request_for_cid(t, cid);
}

static void handle_initial(fido_ctaphid_t *t, uint32_t cid, uint8_t cmd,
                           uint16_t bcnt, const uint8_t *packet, uint32_t now_ms)
{
    if (cmd == FIDO_CTAPHID_CMD_INIT) {
        handle_init(t, cid, bcnt, packet);
        return;
    }
    if (cmd == FIDO_CTAPHID_CMD_CANCEL) {
        handle_cancel(t, cid, bcnt);
        return;
    }

    /* Every other initial command requires an allocated (non-broadcast) CID. */
    if (!channel_allocated(t, cid)) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_CHANNEL);
        return;
    }

    if (cmd == FIDO_CTAPHID_CMD_PING || cmd == FIDO_CTAPHID_CMD_MSG ||
        cmd == FIDO_CTAPHID_CMD_CBOR) {
        if (t->rx_active || t->dispatch_pending || t->dispatch_claimed) {
            (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
            return;
        }
        if (bcnt > FIDO_CTAPHID_MAX_MESSAGE_SIZE) {
            (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_LENGTH);
            return;
        }
        if (bcnt <= FIDO_CTAPHID_INIT_DATA_SIZE) {
            if (bcnt > 0u) {
                memcpy(t->rx_buf, packet + 7, bcnt);
            }
            complete_request(t, cid, cmd, bcnt);
            return;
        }
        t->rx_active = true;
        t->rx_cid = cid;
        t->rx_cmd = cmd;
        t->rx_bcnt = bcnt;
        t->rx_received = (uint16_t)FIDO_CTAPHID_INIT_DATA_SIZE;
        t->rx_next_seq = 0u;
        t->rx_last_ms = now_ms;
        memcpy(t->rx_buf, packet + 7, FIDO_CTAPHID_INIT_DATA_SIZE);
        return;
    }

    if (cmd == FIDO_CTAPHID_CMD_WINK || cmd == FIDO_CTAPHID_CMD_KEEPALIVE ||
        cmd == FIDO_CTAPHID_CMD_ERROR) {
        /* Device-to-host commands or unsupported WINK: INVALID_COMMAND on a
         * valid CID, without aborting any pending transaction. */
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
        return;
    }

    /* Unknown initial command on a valid CID: INVALID_COMMAND without
     * disturbing an active request. */
    (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
}

static void handle_continuation(fido_ctaphid_t *t, const uint8_t *packet,
                                uint32_t now_ms)
{
    /* A non-initial packet carries SEQ 0x00..0x7F in byte 4. Spurious
     * continuations without an active reassembly are ignored per CTAP 2.x
     * section 11.2.5.4; they do not produce an error or change state. */
    if (!t->rx_active) {
        return;
    }

    uint32_t cid = read_be32(packet);
    uint8_t seq = packet[4];

    if (!channel_allocated(t, cid)) {
        /* Never abort the active transaction for an unrelated/broadcast CID. */
        return;
    }
    if (cid != t->rx_cid) {
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_CHANNEL_BUSY);
        return;
    }
    if (seq != t->rx_next_seq) {
        uint32_t active_cid = t->rx_cid;
        abort_rx(t);
        (void)enqueue_error(t, active_cid, FIDO_CTAPHID_ERR_INVALID_SEQ);
        return;
    }

    uint16_t remaining = (uint16_t)(t->rx_bcnt - t->rx_received);
    if (remaining == 0u) {
        uint32_t active_cid = t->rx_cid;
        abort_rx(t);
        (void)enqueue_error(t, active_cid, FIDO_CTAPHID_ERR_INVALID_SEQ);
        return;
    }
    uint16_t chunk = remaining < FIDO_CTAPHID_CONT_DATA_SIZE
                         ? remaining
                         : (uint16_t)FIDO_CTAPHID_CONT_DATA_SIZE;
    memcpy(t->rx_buf + t->rx_received, packet + 5, chunk);
    t->rx_received = (uint16_t)(t->rx_received + chunk);
    t->rx_next_seq = (uint8_t)(seq + 1u);
    t->rx_last_ms = now_ms;

    if (t->rx_received == t->rx_bcnt) {
        uint32_t cid_done = t->rx_cid;
        uint8_t cmd_done = t->rx_cmd;
        uint16_t len_done = t->rx_bcnt;
        complete_request(t, cid_done, cmd_done, len_done);
    } else if (seq == FIDO_CTAPHID_MAX_SEQ) {
        /* All 128 continuation sequence numbers were consumed without
         * reaching BCNT; abort instead of wrapping SEQ. */
        uint32_t active_cid = t->rx_cid;
        abort_rx(t);
        (void)enqueue_error(t, active_cid, FIDO_CTAPHID_ERR_INVALID_SEQ);
    }
}

void fido_ctaphid_init(fido_ctaphid_t *t, fido_ctaphid_rng_fn rng, void *rng_ctx)
{
    if (t == NULL) {
        return;
    }
    memset(t, 0, sizeof(*t));
    t->rng = rng;
    t->rng_ctx = rng_ctx;
}

void fido_ctaphid_reset(fido_ctaphid_t *t)
{
    if (t == NULL) {
        return;
    }
    fido_ctaphid_rng_fn rng = t->rng;
    void *rng_ctx = t->rng_ctx;
    fido_ctaphid_handler_fn handler = t->handler;
    void *handler_ctx = t->handler_ctx;
    bool claimed = t->dispatch_claimed;
    uint32_t dispatch_cid = t->dispatch_cid;
    uint8_t dispatch_cmd = t->dispatch_cmd;
    uint16_t dispatch_len = t->dispatch_len;
    uint32_t next_token = t->tx_head_token + 1u;

    if (!claimed) {
        memset(t, 0, sizeof(*t));
    } else {
        /* The glue must not reset synchronously while its handler is running;
         * if a pure-engine caller does, keep the borrowed buffers valid until
         * zeroize_dispatch_buffers + release_dispatch are called. */
        memset(t->channels, 0, sizeof(t->channels));
        t->channel_count = 0u;
        t->rx_active = false;
        t->rx_cid = 0u;
        t->rx_cmd = 0u;
        t->rx_bcnt = 0u;
        t->rx_received = 0u;
        t->rx_next_seq = 0u;
        t->rx_last_ms = 0u;
        memset(t->txq, 0, sizeof(t->txq));
        t->txq_head = 0u;
        t->txq_count = 0u;
        t->dispatch_pending = false;
        t->dispatch_claimed = true;
        t->dispatch_cancelled = true;
        t->dispatch_cid = dispatch_cid;
        t->dispatch_cmd = dispatch_cmd;
        t->dispatch_len = dispatch_len;
    }

    t->tx_head_token = next_token;
    t->rng = rng;
    t->rng_ctx = rng_ctx;
    t->handler = handler;
    t->handler_ctx = handler_ctx;
}

void fido_ctaphid_set_handler(fido_ctaphid_t *t, fido_ctaphid_handler_fn handler,
                              void *ctx)
{
    if (t == NULL) {
        return;
    }
    t->handler = handler;
    t->handler_ctx = ctx;
}

void fido_ctaphid_handle_packet(fido_ctaphid_t *t, const uint8_t *packet, size_t len,
                                uint32_t now_ms)
{
    if (t == NULL || packet == NULL || len != FIDO_CTAPHID_PACKET_SIZE) {
        return;
    }
    uint8_t cmd = packet[4];
    if ((cmd & 0x80u) == 0u) {
        handle_continuation(t, packet, now_ms);
        return;
    }
    uint32_t cid = read_be32(packet);
    uint16_t bcnt = read_be16(packet + 5);
    handle_initial(t, cid, cmd, bcnt, packet, now_ms);
}

void fido_ctaphid_tick(fido_ctaphid_t *t, uint32_t now_ms)
{
    if (t == NULL || !t->rx_active) {
        return;
    }
    uint32_t elapsed = (uint32_t)(now_ms - t->rx_last_ms);
    if (elapsed >= FIDO_CTAPHID_CHANNEL_TIMEOUT_MS) {
        uint32_t cid = t->rx_cid;
        abort_rx(t);
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_MSG_TIMEOUT);
    }
}

bool fido_ctaphid_claim_dispatch(fido_ctaphid_t *t,
                                 fido_ctaphid_dispatch_t *dispatch)
{
    if (t == NULL || dispatch == NULL || !t->dispatch_pending ||
        t->dispatch_claimed) {
        return false;
    }
    if (t->handler == NULL) {
        uint32_t cid = t->dispatch_cid;
        uint16_t len = t->dispatch_len;
        t->dispatch_pending = false;
        t->dispatch_cancelled = false;
        t->dispatch_cid = 0u;
        t->dispatch_cmd = 0u;
        t->dispatch_len = 0u;
        if (len > 0u) {
            memset(t->rx_buf, 0, len);
        }
        (void)enqueue_error(t, cid, FIDO_CTAPHID_ERR_INVALID_COMMAND);
        return false;
    }
    dispatch->cid = t->dispatch_cid;
    dispatch->cmd = t->dispatch_cmd;
    dispatch->len = t->dispatch_len;
    dispatch->req = t->rx_buf;
    dispatch->resp = t->resp_buf;
    dispatch->resp_cap = (uint16_t)FIDO_CTAPHID_MAX_MESSAGE_SIZE;
    dispatch->handler = t->handler;
    dispatch->handler_ctx = t->handler_ctx;

    t->dispatch_pending = false;
    t->dispatch_claimed = true;
    t->dispatch_cancelled = false;
    return true;
}

bool fido_ctaphid_complete_dispatch_with(fido_ctaphid_t *t, int handler_rc,
                                         const uint8_t *resp,
                                         uint16_t resp_len)
{
    if (t == NULL || !t->dispatch_claimed) {
        return false;
    }
    if (t->dispatch_cancelled) {
        return false;
    }

    if (handler_rc != 0) {
        uint8_t code = FIDO_CTAPHID_ERR_OTHER;
        if (handler_rc > 0 && handler_rc <= 0x7F) {
            code = (uint8_t)handler_rc;
        }
        (void)enqueue_error(t, t->dispatch_cid, code);
        return true;
    }
    if (resp_len > FIDO_CTAPHID_MAX_MESSAGE_SIZE ||
        (resp_len > 0u && resp == NULL)) {
        (void)enqueue_error(t, t->dispatch_cid, FIDO_CTAPHID_ERR_OTHER);
        return true;
    }
    (void)enqueue_response_or_busy(t, t->dispatch_cid, t->dispatch_cmd, resp,
                                   resp_len);
    return true;
}

bool fido_ctaphid_complete_dispatch(fido_ctaphid_t *t, int handler_rc,
                                    uint16_t resp_len)
{
    if (t == NULL) {
        return false;
    }
    return fido_ctaphid_complete_dispatch_with(t, handler_rc, t->resp_buf,
                                               resp_len);
}

void fido_ctaphid_zeroize_dispatch_buffers(fido_ctaphid_t *t)
{
    if (t == NULL || !t->dispatch_claimed) {
        return;
    }
    memset(t->rx_buf, 0, sizeof(t->rx_buf));
    memset(t->resp_buf, 0, sizeof(t->resp_buf));
}

void fido_ctaphid_release_dispatch(fido_ctaphid_t *t)
{
    if (t == NULL || !t->dispatch_claimed) {
        return;
    }
    t->dispatch_claimed = false;
    t->dispatch_cancelled = false;
    t->dispatch_pending = false;
    t->dispatch_cid = 0u;
    t->dispatch_cmd = 0u;
    t->dispatch_len = 0u;
}

bool fido_ctaphid_dispatch_busy(const fido_ctaphid_t *t)
{
    return t != NULL && (t->dispatch_pending || t->dispatch_claimed);
}

bool fido_ctaphid_dispatch_cancelled(const fido_ctaphid_t *t)
{
    return t != NULL && t->dispatch_claimed && t->dispatch_cancelled;
}

bool fido_ctaphid_enqueue_keepalive(fido_ctaphid_t *t, uint32_t cid, uint8_t status)
{
    if (t == NULL || !channel_allocated(t, cid)) {
        return false;
    }
    if (status != FIDO_CTAPHID_STATUS_PROCESSING &&
        status != FIDO_CTAPHID_STATUS_UP_NEEDED) {
        return false;
    }
    if (txq_free(t) <= FIDO_CTAPHID_MAX_RESPONSE_PACKETS) {
        return false;
    }
    return txq_push_zero_padded(t, cid, FIDO_CTAPHID_CMD_KEEPALIVE, 1u, &status, 1u);
}

bool fido_ctaphid_tx_peek(const fido_ctaphid_t *t,
                          uint8_t packet[FIDO_CTAPHID_PACKET_SIZE])
{
    if (t == NULL || packet == NULL || t->txq_count == 0u) {
        return false;
    }
    memcpy(packet, t->txq[t->txq_head], FIDO_CTAPHID_PACKET_SIZE);
    return true;
}

void fido_ctaphid_tx_pop(fido_ctaphid_t *t)
{
    if (t == NULL || t->txq_count == 0u) {
        return;
    }
    memset(t->txq[t->txq_head], 0, FIDO_CTAPHID_PACKET_SIZE);
    t->txq_head =
        (uint16_t)((t->txq_head + 1u) % FIDO_CTAPHID_TX_QUEUE_PACKETS);
    t->txq_count--;
    t->tx_head_token++;
}

uint16_t fido_ctaphid_tx_pending(const fido_ctaphid_t *t)
{
    if (t == NULL) {
        return 0u;
    }
    return t->txq_count;
}

uint32_t fido_ctaphid_tx_head_token(const fido_ctaphid_t *t)
{
    return t == NULL ? 0u : t->tx_head_token;
}
