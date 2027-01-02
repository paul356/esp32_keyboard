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

void fido_usb_init(void);
void fido_usb_reset(void);
void fido_usb_tick(uint32_t now_ms);
void fido_usb_receive(const uint8_t *report, uint16_t len);
void fido_usb_tx_complete(void);
void fido_usb_tx_failed(void);
void fido_usb_set_handler(fido_ctaphid_handler_fn handler, void *ctx);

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
