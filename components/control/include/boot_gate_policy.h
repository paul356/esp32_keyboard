/*
 * USB boot deferral policy.
 *
 * Pure C decision logic shared by the firmware and host unit tests. It has no
 * ESP-IDF dependencies so the policy can be exercised with a system compiler.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef BOOT_GATE_POLICY_H
#define BOOT_GATE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BOOT_GATE_WAIT = 0,      /* Keep deferring high-current peripherals */
    BOOT_GATE_INITIALIZE,    /* Run deferred initialization now (once) */
    BOOT_GATE_ALREADY,       /* Deferred initialization already triggered */
    BOOT_GATE_ERROR          /* Invalid arguments; no state change */
} boot_gate_action_t;

typedef struct {
    bool initialized;        /* Set after BOOT_GATE_INITIALIZE is returned */
} boot_gate_state_t;

typedef struct {
    bool usb_powered;        /* miscs_is_usb_powered() at startup/poll time */
    bool usb_ready;          /* tud_ready() && tud_mounted() */
    uint64_t elapsed_ms;     /* Monotonic time since the USB wait started */
    uint64_t timeout_ms;     /* Maximum wait before timeout fallback */
} boot_gate_input_t;

/*
 * Evaluate whether deferred peripheral initialization may run.
 *
 * Battery-powered boots (usb_powered=false) initialize immediately without
 * waiting for USB. USB-powered boots wait until usb_ready is true or the
 * monotonic elapsed time reaches timeout_ms (inclusive), then initialize once.
 * Subsequent calls after initialization return BOOT_GATE_ALREADY, including
 * when a ready event races with the timeout boundary.
 *
 * Invalid NULL arguments return BOOT_GATE_ERROR and leave state unchanged.
 */
boot_gate_action_t boot_gate_evaluate(boot_gate_state_t *state,
                                      const boot_gate_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* BOOT_GATE_POLICY_H */
