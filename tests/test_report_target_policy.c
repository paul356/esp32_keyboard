/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for report target readiness/routing policy and the bounded
 * async-output USB wait policy.
 */

#include <stdio.h>

#include "report_target_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static void expect_ready(target_conn_e target, bool usb_ready, bool ble_enabled,
                         bool ble_connected, bool expected)
{
    CHECK(report_target_is_ready(target, usb_ready, ble_enabled, ble_connected) == expected);
}

static void test_usb_target(void)
{
    /* USB target sends over USB whenever USB is ready, independent of BLE. */
    for (int ble_enabled = 0; ble_enabled <= 1; ble_enabled++) {
        for (int ble_connected = 0; ble_connected <= 1; ble_connected++) {
            expect_ready(TARGET_USB, false, ble_enabled, ble_connected, false);
            expect_ready(TARGET_USB, true, ble_enabled, ble_connected, true);
            CHECK(report_target_sends_usb(TARGET_USB, true, ble_enabled));
            CHECK(report_target_sends_usb(TARGET_USB, false, ble_enabled) == false);
            CHECK(!report_target_sends_ble(TARGET_USB, ble_enabled, ble_connected));
        }
    }
}

static void test_ble_target(void)
{
    /* BLE enabled + connected is ready even without USB. */
    expect_ready(TARGET_BLE, false, true, true, true);
    expect_ready(TARGET_BLE, true, true, true, true);
    CHECK(report_target_sends_ble(TARGET_BLE, true, true));
    CHECK(!report_target_sends_usb(TARGET_BLE, true, true));

    /* BLE enabled but disconnected is NOT ready and does not fall back to USB. */
    expect_ready(TARGET_BLE, false, true, false, false);
    expect_ready(TARGET_BLE, true, true, false, false);
    CHECK(!report_target_sends_ble(TARGET_BLE, true, false));
    CHECK(!report_target_sends_usb(TARGET_BLE, true, true));

    /* BLE disabled falls back to USB when USB is ready. */
    expect_ready(TARGET_BLE, false, false, false, false);
    expect_ready(TARGET_BLE, false, false, true, false);
    expect_ready(TARGET_BLE, true, false, false, true);
    expect_ready(TARGET_BLE, true, false, true, true);
    CHECK(report_target_sends_usb(TARGET_BLE, true, false));
    CHECK(!report_target_sends_usb(TARGET_BLE, false, false));
    CHECK(!report_target_sends_ble(TARGET_BLE, false, true));
}

static void test_broadcast_target(void)
{
    /* Broadcast sends USB and/or BLE according to each active path. */
    expect_ready(TARGET_BROADCAST, false, true, false, false);
    expect_ready(TARGET_BROADCAST, false, true, true, true);   /* BLE only */
    expect_ready(TARGET_BROADCAST, true, true, false, true);   /* USB only */
    expect_ready(TARGET_BROADCAST, true, true, true, true);    /* both */
    CHECK(report_target_sends_usb(TARGET_BROADCAST, true, true));
    CHECK(report_target_sends_ble(TARGET_BROADCAST, true, true));
    CHECK(report_target_sends_ble(TARGET_BROADCAST, true, false) == false);

    /* Broadcast BLE disabled: BLE path is off, but USB fallback remains. */
    expect_ready(TARGET_BROADCAST, false, false, false, false);
    expect_ready(TARGET_BROADCAST, false, false, true, false);
    expect_ready(TARGET_BROADCAST, true, false, false, true);
    expect_ready(TARGET_BROADCAST, true, false, true, true);
    CHECK(report_target_sends_usb(TARGET_BROADCAST, true, false));
    CHECK(!report_target_sends_ble(TARGET_BROADCAST, false, true));
}

static void test_invalid_targets(void)
{
    expect_ready(TARGET_BUTT, true, true, true, false);
    expect_ready((target_conn_e)99, true, true, true, false);
    CHECK(!report_target_sends_usb(TARGET_BUTT, true, true));
    CHECK(!report_target_sends_ble(TARGET_BUTT, true, true));
    CHECK(!report_target_sends_usb((target_conn_e)99, true, false));
    CHECK(!report_target_sends_ble((target_conn_e)99, true, true));
}

static void test_output_usb_wait(void)
{
    CHECK(report_output_usb_wait_step(false, false, 0) == REPORT_OUTPUT_USB_WAIT_ABORT);
    CHECK(report_output_usb_wait_step(false, true, 0) == REPORT_OUTPUT_USB_WAIT_ABORT);
    CHECK(report_output_usb_wait_step(false, false, 1000) == REPORT_OUTPUT_USB_WAIT_ABORT);

    CHECK(report_output_usb_wait_step(true, true, 0) == REPORT_OUTPUT_USB_WAIT_READY);
    CHECK(report_output_usb_wait_step(true, true, REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS - 1u) ==
          REPORT_OUTPUT_USB_WAIT_READY);
    CHECK(report_output_usb_wait_step(true, true, REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS) ==
          REPORT_OUTPUT_USB_WAIT_ABORT);

    CHECK(report_output_usb_wait_step(true, false, 0) == REPORT_OUTPUT_USB_WAIT_RETRY);
    CHECK(report_output_usb_wait_step(true, false, 1) == REPORT_OUTPUT_USB_WAIT_RETRY);
    CHECK(report_output_usb_wait_step(true, false, REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS - 1u) ==
          REPORT_OUTPUT_USB_WAIT_RETRY);
    CHECK(report_output_usb_wait_step(true, false, REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS) ==
          REPORT_OUTPUT_USB_WAIT_ABORT);
    CHECK(report_output_usb_wait_step(true, false, REPORT_OUTPUT_USB_WAIT_TIMEOUT_MS + 50u) ==
          REPORT_OUTPUT_USB_WAIT_ABORT);
}

int main(void)
{
    test_usb_target();
    test_ble_target();
    test_broadcast_target();
    test_invalid_targets();
    test_output_usb_wait();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All report target readiness and bounded output wait policy tests passed\n");
    return 0;
}
