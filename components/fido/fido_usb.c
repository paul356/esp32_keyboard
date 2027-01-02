/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Thin TinyUSB glue for the CTAPHID transport.
 *
 * Concurrency model (single-owner main task):
 *  - The CTAPHID engine is owned and mutated only by the main-loop task
 *    calling fido_usb_tick() (and by a handler invoked synchronously from
 *    that task). RNG calls, packet processing, reassembly, response frame
 *    construction, buffer zeroization, timeout handling, deferred dispatch
 *    and TinyUSB API calls all run outside critical sections.
 *  - USB callbacks only perform short critical-section flag/ring operations:
 *    the receive callback validates a 64-byte report and copies it into a
 *    bounded OUT-report ring; report-complete/failed callbacks set a pending
 *    TX event; mount/umount/suspend/resume callbacks set a reset flag.
 *  - Critical sections contain only bounded flag/index updates and at most
 *    one 64-byte packet copy. They never call the engine, RNG, TinyUSB,
 *    blocking APIs, loops, or multi-kilobyte copies/zeroization.
 */

#include "fido_usb.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_random.h"
#include "tinyusb.h"

#include "fido_ctaphid.h"

_Static_assert(FIDO_USB_HID_INTERFACE == 2u, "FIDO HID interface must be 2");
_Static_assert(TUD_HID_DESC_LEN == 25u, "HID descriptor template must be 25 bytes");
_Static_assert(TUD_HID_INOUT_DESC_LEN == 32u,
               "HID IN/OUT descriptor template must be 32 bytes");
_Static_assert(CFG_TUD_HID >= 3, "CONFIG_TINYUSB_HID_COUNT must be at least 3");
_Static_assert(CFG_TUD_HID_EP_BUFSIZE >= FIDO_CTAPHID_PACKET_SIZE,
               "TinyUSB HID endpoint buffer must hold a 64-byte CTAPHID packet");
_Static_assert(FIDO_CTAPHID_PACKET_SIZE == 64u, "CTAPHID report must be 64 bytes");
_Static_assert(FIDO_USB_RX_QUEUE_REPORTS > 0u,
               "OUT-report ring must have at least one slot");

#define FIDO_USB_TX_EVENT_NONE 0u
#define FIDO_USB_TX_EVENT_COMPLETE 1u
#define FIDO_USB_TX_EVENT_FAILED 2u

typedef struct {
    uint32_t cid;
    uint8_t status;
} fido_usb_keepalive_request_t;

static portMUX_TYPE s_fido_lock = portMUX_INITIALIZER_UNLOCKED;
static fido_ctaphid_t s_ctaphid;
static void *s_owner_task;

static uint8_t s_rxq[FIDO_USB_RX_QUEUE_REPORTS][FIDO_CTAPHID_PACKET_SIZE];
static uint8_t s_rxq_head;
static uint8_t s_rxq_tail;
static uint8_t s_rxq_count;

static fido_usb_keepalive_request_t s_kaq[FIDO_USB_KEEPALIVE_QUEUE_REQUESTS];
static uint8_t s_kaq_head;
static uint8_t s_kaq_tail;
static uint8_t s_kaq_count;

static bool s_tx_inflight;
static uint32_t s_tx_head_token;
static uint8_t s_tx_event;
static bool s_pump_busy;
static bool s_reset_pending;
static bool s_resetting;

static bool s_handler_update_pending;
static fido_ctaphid_handler_fn s_handler_update_fn;
static void *s_handler_update_ctx;

/* Deferred handler state. All fields are protected by s_fido_lock; the
 * response bytes stay owned by the worker until the owner task consumes the
 * pointer in fido_usb_service_dispatch(). */
static bool s_deferred_active;
static bool s_deferred_cancelled;
static bool s_deferred_resp_ready;
static bool s_deferred_writing;
static uint32_t s_deferred_cid;
static int s_deferred_resp_rc;
static uint8_t s_deferred_resp_buf[FIDO_USB_DEFERRED_RESPONSE_MAX];
static uint16_t s_deferred_resp_len;
static fido_usb_deferred_notify_fn s_deferred_notify;
static void *s_deferred_notify_ctx;

static uint32_t fido_usb_rng(void *ctx)
{
    (void)ctx;
    uint32_t value = 0u;
    esp_fill_random(&value, sizeof(value));
    return value;
}

static bool fido_usb_is_accepting(void)
{
    bool accepting = false;
    portENTER_CRITICAL(&s_fido_lock);
    accepting = !s_reset_pending && !s_resetting;
    portEXIT_CRITICAL(&s_fido_lock);
    return accepting;
}

/*
 * Pump at most one queued packet from the main-loop task.
 *
 * The queue head stays in the TX FIFO while the IN transfer is in flight. A
 * report-complete callback only records an event; the next tick pops the head
 * after verifying its head token still matches (INIT resync may have purged
 * it). A failed callback leaves the head queued so the next pump retries the
 * same packet. TinyUSB readiness/send calls always happen outside critical
 * sections and only in task context.
 */
static void fido_usb_pump(void)
{
    bool blocked = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (s_reset_pending || s_resetting || s_tx_inflight ||
        s_tx_event != FIDO_USB_TX_EVENT_NONE || s_pump_busy) {
        blocked = true;
    } else {
        s_pump_busy = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    if (blocked) {
        return;
    }

    uint8_t packet[FIDO_CTAPHID_PACKET_SIZE];
    if (!fido_ctaphid_tx_peek(&s_ctaphid, packet)) {
        portENTER_CRITICAL(&s_fido_lock);
        s_pump_busy = false;
        portEXIT_CRITICAL(&s_fido_lock);
        return;
    }
    uint32_t head_token = fido_ctaphid_tx_head_token(&s_ctaphid);

    bool started = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (!s_reset_pending && !s_resetting && !s_tx_inflight &&
        s_tx_event == FIDO_USB_TX_EVENT_NONE) {
        s_tx_inflight = true;
        s_tx_head_token = head_token;
        started = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    if (!started) {
        portENTER_CRITICAL(&s_fido_lock);
        s_pump_busy = false;
        portEXIT_CRITICAL(&s_fido_lock);
        return;
    }

    bool sent = false;
    if (tud_ready() && tud_mounted() &&
        tud_hid_n_ready(FIDO_USB_HID_INTERFACE)) {
        sent = tud_hid_n_report(FIDO_USB_HID_INTERFACE, 0, packet,
                                FIDO_CTAPHID_PACKET_SIZE);
    }

    portENTER_CRITICAL(&s_fido_lock);
    if (!sent && s_tx_inflight && s_tx_head_token == head_token) {
        /* Submission failed or the endpoint was not ready: keep the head
         * packet queued and allow a later pump/retry. */
        s_tx_inflight = false;
    }
    s_pump_busy = false;
    portEXIT_CRITICAL(&s_fido_lock);
}

void fido_usb_init(void)
{
    /* Called once from the owner task before the TinyUSB driver is installed. */
    memset(s_rxq, 0, sizeof(s_rxq));
    memset(s_kaq, 0, sizeof(s_kaq));
    memset(s_deferred_resp_buf, 0, sizeof(s_deferred_resp_buf));
    s_owner_task = (void *)xTaskGetCurrentTaskHandle();
    fido_ctaphid_init(&s_ctaphid, fido_usb_rng, NULL);

    portENTER_CRITICAL(&s_fido_lock);
    s_rxq_head = 0u;
    s_rxq_tail = 0u;
    s_rxq_count = 0u;
    s_kaq_head = 0u;
    s_kaq_tail = 0u;
    s_kaq_count = 0u;
    s_tx_inflight = false;
    s_tx_head_token = 0u;
    s_tx_event = FIDO_USB_TX_EVENT_NONE;
    s_pump_busy = false;
    s_reset_pending = false;
    s_resetting = false;
    s_handler_update_pending = false;
    s_handler_update_fn = NULL;
    s_handler_update_ctx = NULL;
    s_deferred_active = false;
    s_deferred_cancelled = false;
    s_deferred_resp_ready = false;
    s_deferred_writing = false;
    s_deferred_cid = 0u;
    s_deferred_resp_rc = 0;
    s_deferred_resp_len = 0u;
    s_deferred_notify = NULL;
    s_deferred_notify_ctx = NULL;
    portEXIT_CRITICAL(&s_fido_lock);
}

void fido_usb_reset(void)
{
    /* USB mount/umount/suspend/resume callback: set a flag only. */
    portENTER_CRITICAL(&s_fido_lock);
    s_reset_pending = true;
    portEXIT_CRITICAL(&s_fido_lock);
}

void fido_usb_receive(const uint8_t *report, uint16_t len)
{
    /* TinyUSB OUT callback: queue one 64-byte report, never touch the engine.
     * When the bounded ring is full the newest report is dropped; the host
     * observes a timeout/invalid-sequence error for the missing fragment. */
    if (report == NULL || len != FIDO_CTAPHID_PACKET_SIZE) {
        return;
    }
    portENTER_CRITICAL(&s_fido_lock);
    if (!s_reset_pending && !s_resetting &&
        s_rxq_count < FIDO_USB_RX_QUEUE_REPORTS) {
        memcpy(s_rxq[s_rxq_tail], report, FIDO_CTAPHID_PACKET_SIZE);
        s_rxq_tail = (uint8_t)((s_rxq_tail + 1u) % FIDO_USB_RX_QUEUE_REPORTS);
        s_rxq_count++;
    }
    portEXIT_CRITICAL(&s_fido_lock);
}

static bool fido_usb_take_report(uint8_t packet[FIDO_CTAPHID_PACKET_SIZE])
{
    bool have = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (!s_reset_pending && !s_resetting && s_rxq_count > 0u) {
        memcpy(packet, s_rxq[s_rxq_head], FIDO_CTAPHID_PACKET_SIZE);
        s_rxq_head = (uint8_t)((s_rxq_head + 1u) % FIDO_USB_RX_QUEUE_REPORTS);
        s_rxq_count--;
        have = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    return have;
}

static void fido_usb_drain_reports(uint32_t now_ms)
{
    uint8_t packet[FIDO_CTAPHID_PACKET_SIZE];
    while (fido_usb_take_report(packet)) {
        fido_ctaphid_handle_packet(&s_ctaphid, packet,
                                   FIDO_CTAPHID_PACKET_SIZE, now_ms);
    }
}

static bool fido_usb_take_keepalive_request(
    fido_usb_keepalive_request_t *request)
{
    bool have = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (!s_reset_pending && !s_resetting && s_kaq_count > 0u) {
        *request = s_kaq[s_kaq_head];
        s_kaq_head =
            (uint8_t)((s_kaq_head + 1u) % FIDO_USB_KEEPALIVE_QUEUE_REQUESTS);
        s_kaq_count--;
        have = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    return have;
}

static void fido_usb_drain_keepalive_requests(void)
{
    fido_usb_keepalive_request_t request;
    while (fido_usb_take_keepalive_request(&request)) {
        (void)fido_ctaphid_enqueue_keepalive(&s_ctaphid, request.cid,
                                             request.status);
    }
}

static void fido_usb_service_pending_handler(void)
{
    bool apply = false;
    fido_ctaphid_handler_fn handler = NULL;
    void *ctx = NULL;
    portENTER_CRITICAL(&s_fido_lock);
    if (s_handler_update_pending) {
        handler = s_handler_update_fn;
        ctx = s_handler_update_ctx;
        s_handler_update_pending = false;
        apply = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    if (apply) {
        fido_ctaphid_set_handler(&s_ctaphid, handler, ctx);
    }
}

static void fido_usb_service_reset(void)
{
    bool do_reset = false;
    bool had_deferred = false;
    bool zero_resp = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (s_reset_pending) {
        s_reset_pending = false;
        s_resetting = true;
        s_rxq_head = 0u;
        s_rxq_tail = 0u;
        s_rxq_count = 0u;
        s_kaq_head = 0u;
        s_kaq_tail = 0u;
        s_kaq_count = 0u;
        s_tx_inflight = false;
        s_tx_event = FIDO_USB_TX_EVENT_NONE;
        s_tx_head_token = 0u;
        had_deferred = s_deferred_active;
        if (s_deferred_active) {
            s_deferred_cancelled = true;
        }
        s_deferred_active = false;
        s_deferred_resp_ready = false;
        zero_resp = !s_deferred_writing;
        s_deferred_resp_len = 0u;
        s_deferred_resp_rc = 0;
        do_reset = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    if (!do_reset) {
        return;
    }

    /* Full ring/queue zeroization and engine reset happen outside the
     * critical section while callbacks drop new work due to s_resetting. */
    memset(s_rxq, 0, sizeof(s_rxq));
    memset(s_kaq, 0, sizeof(s_kaq));
    fido_ctaphid_reset(&s_ctaphid);
    if (had_deferred) {
        fido_ctaphid_zeroize_dispatch_buffers(&s_ctaphid);
        fido_ctaphid_release_dispatch(&s_ctaphid);
    }
    if (zero_resp) {
        memset(s_deferred_resp_buf, 0, sizeof(s_deferred_resp_buf));
    }

    portENTER_CRITICAL(&s_fido_lock);
    s_resetting = false;
    portEXIT_CRITICAL(&s_fido_lock);
}

static void fido_usb_service_tx_event(void)
{
    uint8_t event = FIDO_USB_TX_EVENT_NONE;
    portENTER_CRITICAL(&s_fido_lock);
    event = s_tx_event;
    if (event != FIDO_USB_TX_EVENT_NONE) {
        s_tx_event = FIDO_USB_TX_EVENT_NONE;
        s_tx_inflight = false;
    }
    portEXIT_CRITICAL(&s_fido_lock);

    if (event == FIDO_USB_TX_EVENT_COMPLETE) {
        uint32_t expected_token = s_tx_head_token;
        if (fido_ctaphid_tx_pending(&s_ctaphid) > 0u &&
            fido_ctaphid_tx_head_token(&s_ctaphid) == expected_token) {
            fido_ctaphid_tx_pop(&s_ctaphid);
        }
    }
    /* A failed INPUT event leaves the head queued for retry. */
}

static void fido_usb_service_dispatch(void)
{
    if (!fido_usb_is_accepting()) {
        return;
    }

    bool deferred = false;
    bool cancelled = false;
    bool ready = false;
    bool zero_resp = false;
    int resp_rc = 0;
    uint16_t resp_len = 0u;
    portENTER_CRITICAL(&s_fido_lock);
    deferred = s_deferred_active;
    cancelled = s_deferred_cancelled;
    ready = s_deferred_resp_ready;
    resp_rc = s_deferred_resp_rc;
    resp_len = s_deferred_resp_len;
    portEXIT_CRITICAL(&s_fido_lock);

    if (deferred) {
        if (fido_ctaphid_dispatch_cancelled(&s_ctaphid)) {
            portENTER_CRITICAL(&s_fido_lock);
            s_deferred_cancelled = true;
            s_deferred_resp_ready = false;
            s_deferred_active = false;
            zero_resp = !s_deferred_writing;
            s_deferred_resp_len = 0u;
            s_deferred_resp_rc = 0;
            portEXIT_CRITICAL(&s_fido_lock);
            fido_ctaphid_zeroize_dispatch_buffers(&s_ctaphid);
            fido_ctaphid_release_dispatch(&s_ctaphid);
            if (zero_resp) {
                memset(s_deferred_resp_buf, 0, sizeof(s_deferred_resp_buf));
            }
            return;
        }
        if (!cancelled && ready) {
            portENTER_CRITICAL(&s_fido_lock);
            s_deferred_active = false;
            s_deferred_resp_ready = false;
            s_deferred_resp_len = 0u;
            s_deferred_resp_rc = 0;
            portEXIT_CRITICAL(&s_fido_lock);
            (void)fido_ctaphid_complete_dispatch_with(&s_ctaphid, resp_rc,
                                                      s_deferred_resp_buf,
                                                      resp_len);
            fido_ctaphid_zeroize_dispatch_buffers(&s_ctaphid);
            fido_ctaphid_release_dispatch(&s_ctaphid);
            memset(s_deferred_resp_buf, 0, sizeof(s_deferred_resp_buf));
        }
        return;
    }

    fido_ctaphid_dispatch_t dispatch;
    if (!fido_ctaphid_claim_dispatch(&s_ctaphid, &dispatch)) {
        return;
    }

    uint16_t handler_resp_len = 0u;
    int rc = dispatch.handler(dispatch.handler_ctx, dispatch.cid, dispatch.cmd,
                              dispatch.req, dispatch.len, dispatch.resp,
                              dispatch.resp_cap, &handler_resp_len);

    if (rc == FIDO_CTAPHID_HANDLER_DEFER) {
        portENTER_CRITICAL(&s_fido_lock);
        s_deferred_active = true;
        s_deferred_cancelled = false;
        s_deferred_resp_ready = false;
        s_deferred_writing = false;
        s_deferred_cid = dispatch.cid;
        s_deferred_resp_len = 0u;
        s_deferred_resp_rc = 0;
        portEXIT_CRITICAL(&s_fido_lock);
        fido_usb_deferred_notify_fn notify = s_deferred_notify;
        void *notify_ctx = s_deferred_notify_ctx;
        if (notify != NULL) {
            notify(notify_ctx);
        }
        return;
    }

    if (fido_usb_is_accepting()) {
        (void)fido_ctaphid_complete_dispatch(&s_ctaphid, rc,
                                             handler_resp_len);
    }
    fido_ctaphid_zeroize_dispatch_buffers(&s_ctaphid);
    fido_ctaphid_release_dispatch(&s_ctaphid);
}

void fido_usb_tick(uint32_t now_ms)
{
    fido_usb_service_reset();
    fido_usb_service_pending_handler();
    fido_usb_service_tx_event();
    fido_usb_drain_keepalive_requests();
    fido_usb_drain_reports(now_ms);
    fido_usb_service_dispatch();
    fido_usb_drain_keepalive_requests();
    if (fido_usb_is_accepting()) {
        fido_ctaphid_tick(&s_ctaphid, now_ms);
    }
    fido_usb_pump();
}

void fido_usb_tx_complete(void)
{
    /* Callback context: record completion only; the main-loop tick pops the
     * queue head outside the critical section. */
    portENTER_CRITICAL(&s_fido_lock);
    if (s_tx_inflight && !s_reset_pending && !s_resetting &&
        s_tx_event == FIDO_USB_TX_EVENT_NONE) {
        s_tx_event = FIDO_USB_TX_EVENT_COMPLETE;
    }
    portEXIT_CRITICAL(&s_fido_lock);
}

void fido_usb_tx_failed(void)
{
    /* Only FIDO INPUT failures reach here. Record the event; the head stays
     * queued and is retried by the next main-loop pump. */
    portENTER_CRITICAL(&s_fido_lock);
    if (s_tx_inflight && !s_reset_pending && !s_resetting &&
        s_tx_event == FIDO_USB_TX_EVENT_NONE) {
        s_tx_event = FIDO_USB_TX_EVENT_FAILED;
    }
    portEXIT_CRITICAL(&s_fido_lock);
}

void fido_usb_set_deferred_notify(fido_usb_deferred_notify_fn notify, void *ctx)
{
    portENTER_CRITICAL(&s_fido_lock);
    s_deferred_notify = notify;
    s_deferred_notify_ctx = ctx;
    portEXIT_CRITICAL(&s_fido_lock);
}

bool fido_usb_deferred_respond(uint32_t cid, int rc, const uint8_t *resp,
                               uint16_t len)
{
    if (len > FIDO_USB_DEFERRED_RESPONSE_MAX ||
        (len > 0u && resp == NULL)) {
        return false;
    }
    bool eligible = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (s_deferred_active && !s_deferred_cancelled &&
        !s_deferred_resp_ready && !s_deferred_writing &&
        s_deferred_cid == cid) {
        s_deferred_writing = true;
        eligible = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    if (!eligible) {
        return false;
    }

    if (len > 0u) {
        memcpy(s_deferred_resp_buf, resp, len);
    }

    bool accepted = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (s_deferred_active && !s_deferred_cancelled && s_deferred_cid == cid) {
        s_deferred_resp_len = len;
        s_deferred_resp_rc = rc;
        s_deferred_resp_ready = true;
        accepted = true;
    }
    s_deferred_writing = false;
    portEXIT_CRITICAL(&s_fido_lock);
    if (!accepted) {
        memset(s_deferred_resp_buf, 0, sizeof(s_deferred_resp_buf));
    }
    return accepted;
}

bool fido_usb_deferred_cancelled(void)
{
    bool cancelled = false;
    portENTER_CRITICAL(&s_fido_lock);
    cancelled = s_deferred_cancelled;
    portEXIT_CRITICAL(&s_fido_lock);
    return cancelled;
}

void fido_usb_set_handler(fido_ctaphid_handler_fn handler, void *ctx)
{
    if ((void *)xTaskGetCurrentTaskHandle() == s_owner_task) {
        /* Owner/main task (normally pre-tick setup) owns the engine. */
        fido_ctaphid_set_handler(&s_ctaphid, handler, ctx);
        return;
    }
    portENTER_CRITICAL(&s_fido_lock);
    s_handler_update_fn = handler;
    s_handler_update_ctx = ctx;
    s_handler_update_pending = true;
    portEXIT_CRITICAL(&s_fido_lock);
}

bool fido_usb_send_keepalive(uint32_t cid, uint8_t status)
{
    if (status != FIDO_CTAPHID_STATUS_PROCESSING &&
        status != FIDO_CTAPHID_STATUS_UP_NEEDED) {
        return false;
    }
    if (cid == 0u || cid == FIDO_CTAPHID_BROADCAST_CID) {
        return false;
    }

    if ((void *)xTaskGetCurrentTaskHandle() == s_owner_task) {
        /* Main task or a deferred handler running on it: safe to mutate the
         * single-owner engine and pump outside any critical section. */
        if (!fido_usb_is_accepting()) {
            return false;
        }
        if (!fido_ctaphid_enqueue_keepalive(&s_ctaphid, cid, status)) {
            return false;
        }
        fido_usb_pump();
        return true;
    }

    bool queued = false;
    portENTER_CRITICAL(&s_fido_lock);
    if (!s_reset_pending && !s_resetting &&
        s_kaq_count < FIDO_USB_KEEPALIVE_QUEUE_REQUESTS) {
        s_kaq[s_kaq_tail].cid = cid;
        s_kaq[s_kaq_tail].status = status;
        s_kaq_tail =
            (uint8_t)((s_kaq_tail + 1u) % FIDO_USB_KEEPALIVE_QUEUE_REQUESTS);
        s_kaq_count++;
        queued = true;
    }
    portEXIT_CRITICAL(&s_fido_lock);
    return queued;
}
