/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "report_target_policy.h"

bool report_target_sends_usb(target_conn_e target, bool usb_ready, bool ble_enabled)
{
    if (target != TARGET_USB && target != TARGET_BLE && target != TARGET_BROADCAST) {
        return false;
    }
    return usb_ready &&
           (target == TARGET_USB || target == TARGET_BROADCAST || !ble_enabled);
}

bool report_target_sends_ble(target_conn_e target, bool ble_enabled, bool ble_connected)
{
    if (target != TARGET_BLE && target != TARGET_BROADCAST) {
        return false;
    }
    return ble_enabled && ble_connected;
}

bool report_target_is_ready(target_conn_e target, bool usb_ready,
                            bool ble_enabled, bool ble_connected)
{
    return report_target_sends_usb(target, usb_ready, ble_enabled) ||
           report_target_sends_ble(target, ble_enabled, ble_connected);
}

report_output_usb_wait_t report_output_usb_wait_step(bool usb_ready, bool hid_ready,
                                                      uint32_t elapsed_ms)
{
    if (!usb_ready || elapsed_ms >= REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS) {
        return REPORT_OUTPUT_USB_WAIT_ABORT;
    }
    if (hid_ready) {
        return REPORT_OUTPUT_USB_WAIT_READY;
    }
    return REPORT_OUTPUT_USB_WAIT_RETRY;
}
