/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Thin TinyUSB glue for the CTAPHID transport engine.
 */

#ifndef FIDO_USB_H
#define FIDO_USB_H

#include <stdbool.h>
#include <stdint.h>

#include "fido_ctaphid.h"

#ifdef __cplusplus
extern "C" {
#endif

/* HID interface index of the FIDO function (ITF_NUM_FIDO in hid_desc.h).
 * Kept here so the fido component does not depend on hid_desc. */
#define FIDO_USB_HID_INTERFACE 2u

/* Bounded OUT-report ring filled by the TinyUSB receive callback and drained
 * by fido_usb_tick() in the main task. The newest report is dropped when the
 * ring is full. 32 slots cover more than six 5 ms main-loop periods at the
 * USB full-speed 1 ms report interval. */
#define FIDO_USB_RX_QUEUE_REPORTS 32u

/* Bounded queue for keepalive requests submitted from tasks other than the
 * main-loop owner task. Calls from the owner/handler task take the direct
 * main-task path instead. */
#define FIDO_USB_KEEPALIVE_QUEUE_REQUESTS 8u

/* Maximum deferred response accepted from a worker (U2F responses are <1 KiB;
 * inputs are bounded by the U2F engine and unsupported commands return an
 * immediate CTAPHID error). */
#define FIDO_USB_DEFERRED_RESPONSE_MAX 1024u

typedef void (*fido_usb_deferred_notify_fn)(void *ctx);

void fido_usb_init(void);
void fido_usb_reset(void);
void fido_usb_tick(uint32_t now_ms);
void fido_usb_receive(const uint8_t *report, uint16_t len);
void fido_usb_tx_complete(void);
void fido_usb_tx_failed(void);
void fido_usb_set_handler(fido_ctaphid_handler_fn handler, void *ctx);

/*
 * Deferred/asynchronous handler support.
 *
 * A handler may return FIDO_CTAPHID_HANDLER_DEFER after handing the request
 * to a worker task. The dispatch remains claimed (new MSG/CBOR requests get
 * CHANNEL_BUSY) and the main-loop tick keeps pumping TX/keepalives without
 * blocking. The worker later publishes its response with
 * fido_usb_deferred_respond(); the main-loop tick completes, zeroizes and
 * releases the dispatch on the owner task. The response buffer pointer must
 * stay valid and unchanged until the next request notification (the transport
 * keeps the dispatch claimed and does not accept a new request until the
 * main-loop tick consumed it).
 *
 * fido_usb_deferred_notify is called on the main-loop task after the deferred
 * state is armed, so the worker can safely check fido_usb_deferred_cancelled().
 * fido_usb_deferred_cancelled() becomes true on CANCEL, INIT resynchronization
 * or USB reset/suspend/resume while a deferred request is outstanding; the
 * worker must abort the prompt/operation and not touch engine buffers.
 *
 * fido_usb_deferred_respond() copies the bounded response into transport-
 * owned storage (outside critical sections), so the caller may zeroize/reuse
 * its buffer as soon as the call returns. Transport-owned copies are zeroized
 * after the main-loop tick completes/releases the dispatch or cancels it.
 */
void fido_usb_set_deferred_notify(fido_usb_deferred_notify_fn notify, void *ctx);
bool fido_usb_deferred_respond(uint32_t cid, int rc, const uint8_t *resp,
                               uint16_t len);
bool fido_usb_deferred_cancelled(void);

/*
 * Queue a device-to-host KEEPALIVE (status 1 or 2).
 *
 * When called from the main-loop owner task (including from a deferred MSG/
 * CBOR handler), the keepalive is enqueued directly into the transport TX
 * FIFO and the task-context pump is invoked immediately. From other tasks it
 * is placed in a small bounded queue that the next main-loop tick drains.
 * Returns false for invalid status, invalid/broadcast CID, queue pressure or
 * while a USB reset is pending.
 */
bool fido_usb_send_keepalive(uint32_t cid, uint8_t status);

#ifdef __cplusplus
}
#endif

#endif
