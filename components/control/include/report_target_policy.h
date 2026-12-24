/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure report-target readiness policy shared by keyboard routing and the
 * password output worker. Host-testable without ESP-IDF.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum _target_conn_e {
    TARGET_USB,
    TARGET_BLE,
    TARGET_BROADCAST,
    TARGET_BUTT
} target_conn_e;

/* Maximum wait for the USB HID endpoint/transmit in the async password output
 * worker path. Normal keyboard reporting keeps its original wait behavior. */
#define REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS 100u

/* Whether the real keyboard routing attempt would send to USB for the selected
 * target right now. Mirrors send_keyboard_to_queue(): USB target, broadcast, or
 * the legacy USB fallback when BLE is disabled, gated by USB readiness. */
bool report_target_sends_usb(target_conn_e target, bool usb_ready, bool ble_enabled);

/* Whether the real keyboard routing attempt would send to BLE for the selected
 * target right now. BLE must be enabled, its HID stack ready, and a BLE HID
 * host actively connected. */
bool report_target_sends_ble(target_conn_e target, bool ble_enabled, bool ble_connected);

/* Whether the selected target has at least one active send path matching the
 * actual routing above. ble_connected must include BLE stack-ready state and
 * an active connected HID host. */
bool report_target_is_ready(target_conn_e target, bool usb_ready,
                            bool ble_enabled, bool ble_connected);

typedef enum {
    REPORT_OUTPUT_USB_WAIT_READY = 0,
    REPORT_OUTPUT_USB_WAIT_RETRY,
    REPORT_OUTPUT_USB_WAIT_ABORT
} report_output_usb_wait_t;

/* Bounded USB output wait decision:
 * - abort immediately if USB is no longer ready;
 * - abort at/after REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS (total per-report budget);
 * - send when the HID endpoint is ready within the budget;
 * - retry while USB stays ready and the deadline has not elapsed. */
report_output_usb_wait_t report_output_usb_wait_step(bool usb_ready, bool hid_ready,
                                                      uint32_t elapsed_ms);

#ifdef __cplusplus
}
#endif
