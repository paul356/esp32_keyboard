/*
 * USB boot deferral policy.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "boot_gate_policy.h"

#include <stddef.h>

boot_gate_action_t boot_gate_evaluate(boot_gate_state_t *state,
                                      const boot_gate_input_t *input)
{
    if (state == NULL || input == NULL) {
        return BOOT_GATE_ERROR;
    }

    if (state->initialized) {
        return BOOT_GATE_ALREADY;
    }

    bool should_initialize = !input->usb_powered ||
                             input->usb_ready ||
                             input->elapsed_ms >= input->timeout_ms;
    if (!should_initialize) {
        return BOOT_GATE_WAIT;
    }

    state->initialized = true;
    return BOOT_GATE_INITIALIZE;
}
