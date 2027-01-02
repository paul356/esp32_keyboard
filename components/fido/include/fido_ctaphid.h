/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure C CTAPHID transport engine. This module is host-testable and has no
 * TinyUSB or ESP-IDF dependencies.
 */

#ifndef FIDO_CTAPHID_H
#define FIDO_CTAPHID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed HID report/frame layout: 64-byte reports, no report ID prefix. */
#define FIDO_CTAPHID_PACKET_SIZE 64u
#define FIDO_CTAPHID_INIT_DATA_SIZE 57u
#define FIDO_CTAPHID_CONT_DATA_SIZE 59u
#define FIDO_CTAPHID_MAX_MESSAGE_SIZE 7609u
#define FIDO_CTAPHID_MAX_CHANNELS 4u
#define FIDO_CTAPHID_CHANNEL_TIMEOUT_MS 500u
#define FIDO_CTAPHID_MAX_RNG_RETRIES 32u
#define FIDO_CTAPHID_BROADCAST_CID 0xFFFFFFFFu

/* A maximum-length response is 57 + 128 * 59 = 7609 bytes: one initial
 * packet plus 128 continuation packets (SEQ 0x00..0x7F) = 129 frames.
 * The TX FIFO reserves those 129 slots for one response and leaves 6 slots
 * for keepalives/errors without ever overwriting a pending response. */
#define FIDO_CTAPHID_MAX_RESPONSE_PACKETS 129u
#define FIDO_CTAPHID_KEEPALIVE_SLOTS 6u
#define FIDO_CTAPHID_TX_QUEUE_PACKETS \
    (FIDO_CTAPHID_MAX_RESPONSE_PACKETS + FIDO_CTAPHID_KEEPALIVE_SLOTS)

/* CTAPHID commands. */
#define FIDO_CTAPHID_CMD_PING 0x81u
#define FIDO_CTAPHID_CMD_MSG 0x83u
#define FIDO_CTAPHID_CMD_INIT 0x86u
#define FIDO_CTAPHID_CMD_WINK 0x88u
#define FIDO_CTAPHID_CMD_CBOR 0x90u
#define FIDO_CTAPHID_CMD_CANCEL 0x91u
#define FIDO_CTAPHID_CMD_KEEPALIVE 0xBBu
#define FIDO_CTAPHID_CMD_ERROR 0xBFu

/* CTAPHID error codes. */
#define FIDO_CTAPHID_ERR_INVALID_COMMAND 0x01u
#define FIDO_CTAPHID_ERR_INVALID_PARAMETER 0x02u
#define FIDO_CTAPHID_ERR_INVALID_LENGTH 0x03u
#define FIDO_CTAPHID_ERR_INVALID_SEQ 0x04u
#define FIDO_CTAPHID_ERR_MSG_TIMEOUT 0x05u
#define FIDO_CTAPHID_ERR_CHANNEL_BUSY 0x06u
#define FIDO_CTAPHID_ERR_INVALID_CHANNEL 0x0Bu
#define FIDO_CTAPHID_ERR_OTHER 0x7Fu

/* INIT response protocol identity. */
#define FIDO_CTAPHID_PROTOCOL_VERSION 2u
#define FIDO_CTAPHID_DEVICE_MAJOR 1u
#define FIDO_CTAPHID_DEVICE_MINOR 0u
#define FIDO_CTAPHID_DEVICE_BUILD 0u
#define FIDO_CTAPHID_CAPABILITIES 0x00u

/* KEEPALIVE status byte values (CTAP 2.x section 11.2.9.1.7). */
#define FIDO_CTAPHID_STATUS_PROCESSING 1u
#define FIDO_CTAPHID_STATUS_UP_NEEDED 2u

#define FIDO_CTAPHID_MAX_SEQ 0x7Fu

typedef uint32_t (*fido_ctaphid_rng_fn)(void *ctx);

/* Handler for complete reassembled MSG/CBOR requests.
 *
 * Handlers are invoked by the transport glue in task context, outside any
 * critical section. The request and response buffers are owned by the
 * transport engine and remain valid only for the duration of the call; the
 * handler must copy anything it needs and must not retain either pointer.
 * The handler may call the keepalive API (for example fido_usb_send_keepalive)
 * without deadlocking. It must not call transport reset/init recursively.
 *
 * Return 0 on success and set *resp_len to the response length (0..resp_cap).
 * Return a non-zero CTAPHID error code to send an ERROR response. Values
 * outside the CTAPHID error range are mapped to FIDO_CTAPHID_ERR_OTHER.
 * Invalid output lengths are mapped to FIDO_CTAPHID_ERR_OTHER.
 *
 * Return FIDO_CTAPHID_HANDLER_DEFER to indicate the request was handed to a
 * worker and the response will be supplied later through the glue's deferred
 * response API. The dispatch stays claimed (CHANNEL_BUSY for new requests)
 * until the glue completes and releases it.
 */
#define FIDO_CTAPHID_HANDLER_DEFER (-2147483647)
typedef int (*fido_ctaphid_handler_fn)(
    void *ctx,
    uint32_t cid,
    uint8_t cmd,
    const uint8_t *req,
    uint16_t req_len,
    uint8_t *resp,
    uint16_t resp_cap,
    uint16_t *resp_len);

/* Snapshot of one completed request claimed for task-context dispatch. */
typedef struct {
    uint32_t cid;
    uint8_t cmd;
    uint16_t len;
    const uint8_t *req;
    uint8_t *resp;
    uint16_t resp_cap;
    fido_ctaphid_handler_fn handler;
    void *handler_ctx;
} fido_ctaphid_dispatch_t;

typedef struct {
    uint32_t channels[FIDO_CTAPHID_MAX_CHANNELS];
    uint8_t channel_count;

    bool rx_active;
    uint32_t rx_cid;
    uint8_t rx_cmd;
    uint16_t rx_bcnt;
    uint16_t rx_received;
    uint8_t rx_next_seq;
    uint32_t rx_last_ms;

    /* Request buffer is used for reassembly and then remains stable while a
     * completed request is pending/claimed for task-context dispatch. */
    uint8_t rx_buf[FIDO_CTAPHID_MAX_MESSAGE_SIZE];
    uint8_t resp_buf[FIDO_CTAPHID_MAX_MESSAGE_SIZE];

    bool dispatch_pending;
    bool dispatch_claimed;
    bool dispatch_cancelled;
    uint32_t dispatch_cid;
    uint8_t dispatch_cmd;
    uint16_t dispatch_len;

    uint8_t txq[FIDO_CTAPHID_TX_QUEUE_PACKETS][FIDO_CTAPHID_PACKET_SIZE];
    uint16_t txq_head;
    uint16_t txq_count;
    /* Increments whenever the queue head identity changes due to pop, purge
     * of the head, or reset. The USB glue uses it to avoid popping a new head
     * when an in-flight packet was discarded by INIT resynchronization. */
    uint32_t tx_head_token;

    fido_ctaphid_rng_fn rng;
    void *rng_ctx;
    fido_ctaphid_handler_fn handler;
    void *handler_ctx;
} fido_ctaphid_t;

void fido_ctaphid_init(fido_ctaphid_t *t, fido_ctaphid_rng_fn rng, void *rng_ctx);
void fido_ctaphid_reset(fido_ctaphid_t *t);
void fido_ctaphid_set_handler(fido_ctaphid_t *t, fido_ctaphid_handler_fn handler,
                              void *ctx);

/* Process one 64-byte OUT report. Reports whose length is not exactly 64 are
 * ignored without touching transport state. Completed MSG/CBOR requests are
 * queued for deferred task-context dispatch instead of invoking the handler
 * here (this function may run from a TinyUSB callback). */
void fido_ctaphid_handle_packet(fido_ctaphid_t *t, const uint8_t *packet, size_t len,
                                uint32_t now_ms);

/* Advance the incomplete-message timeout (every 5 ms from the main loop). */
void fido_ctaphid_tick(fido_ctaphid_t *t, uint32_t now_ms);

/*
 * Deferred handler dispatch API. The glue claims a completed request under a
 * short critical section, runs the handler outside any critical section, then
 * completes and zeroizes/releases the buffers:
 *
 *   claim -> handler(...) -> complete(rc, len) -> zeroize -> release
 *
 * zeroize/release are safe even if reset/INIT-resync/CANCEL marked the
 * dispatch cancelled while the handler was running. Buffers stay untouched by
 * packet handling until release.
 */
bool fido_ctaphid_claim_dispatch(fido_ctaphid_t *t,
                                 fido_ctaphid_dispatch_t *dispatch);
bool fido_ctaphid_complete_dispatch(fido_ctaphid_t *t, int handler_rc,
                                    uint16_t resp_len);
/* Complete a claimed dispatch using an external response buffer (used for
 * asynchronous/deferred responses). The buffer is only read during the call
 * and copied into the transport TX queue. */
bool fido_ctaphid_complete_dispatch_with(fido_ctaphid_t *t, int handler_rc,
                                         const uint8_t *resp,
                                         uint16_t resp_len);
void fido_ctaphid_zeroize_dispatch_buffers(fido_ctaphid_t *t);
void fido_ctaphid_release_dispatch(fido_ctaphid_t *t);
bool fido_ctaphid_dispatch_busy(const fido_ctaphid_t *t);
bool fido_ctaphid_dispatch_cancelled(const fido_ctaphid_t *t);

/* Queue a device-to-host KEEPALIVE initial packet (status 1 or 2). */
bool fido_ctaphid_enqueue_keepalive(fido_ctaphid_t *t, uint32_t cid, uint8_t status);

/* Peek/pop the next queued 64-byte IN report. */
bool fido_ctaphid_tx_peek(const fido_ctaphid_t *t,
                          uint8_t packet[FIDO_CTAPHID_PACKET_SIZE]);
void fido_ctaphid_tx_pop(fido_ctaphid_t *t);
uint16_t fido_ctaphid_tx_pending(const fido_ctaphid_t *t);
uint32_t fido_ctaphid_tx_head_token(const fido_ctaphid_t *t);

#ifdef __cplusplus
}
#endif

#endif
