/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable Add Password form/setup model.
 */

#include "password_setup_policy.h"

static const uint8_t pm_setup_checkbox_bits[PM_SETUP_CHECKBOX_COUNT] = {
    PM_CHARSET_UPPER,
    PM_CHARSET_LOWER,
    PM_CHARSET_DIGITS,
    PM_CHARSET_SYMBOLS
};

void pm_setup_reset(pm_setup_state_t *state)
{
    if (!state) {
        return;
    }
    state->enabled_mask = (uint8_t)PM_CHARSET_ALL;
    state->focus = PM_SETUP_FOCUS_NAME;
    state->manual_mode = false;
    state->gen_len = PM_GEN_DEFAULT_LEN;
    state->saved_gen_len = PM_GEN_DEFAULT_LEN;
}

bool pm_setup_control_visible(const pm_setup_state_t *state, uint8_t control)
{
    if (!state || control >= PM_SETUP_FOCUS_COUNT) {
        return false;
    }
    switch (control) {
    case PM_SETUP_FOCUS_UPPER:
    case PM_SETUP_FOCUS_LOWER:
    case PM_SETUP_FOCUS_DIGITS:
    case PM_SETUP_FOCUS_SYMBOLS:
    case PM_SETUP_FOCUS_LENGTH:
        return !state->manual_mode;
    case PM_SETUP_FOCUS_MANUAL:
        return state->manual_mode;
    case PM_SETUP_FOCUS_NAME:
    case PM_SETUP_FOCUS_MODE:
    case PM_SETUP_FOCUS_ADD:
    default:
        return true;
    }
}

void pm_setup_set_manual(pm_setup_state_t *state, bool manual)
{
    if (!state) {
        return;
    }
    if (manual == state->manual_mode) {
        return;
    }
    if (manual) {
        if (state->gen_len != 0) {
            state->saved_gen_len = state->gen_len;
        }
        state->gen_len = 0;
    } else {
        state->gen_len = state->saved_gen_len >= PM_GEN_MIN_LEN &&
                                 state->saved_gen_len <= PM_GEN_MAX_LEN
                             ? state->saved_gen_len
                             : PM_GEN_DEFAULT_LEN;
    }
    state->manual_mode = manual;
    if (!pm_setup_control_visible(state, state->focus)) {
        state->focus = PM_SETUP_FOCUS_MODE;
    }
}

bool pm_setup_checkboxes_visible(const pm_setup_state_t *state)
{
    return state && !state->manual_mode;
}

uint8_t pm_setup_focused_charset(const pm_setup_state_t *state)
{
    if (!state || state->manual_mode ||
        state->focus < PM_SETUP_FOCUS_UPPER ||
        state->focus > PM_SETUP_FOCUS_SYMBOLS) {
        return 0u;
    }
    return pm_setup_checkbox_bits[state->focus - PM_SETUP_FOCUS_UPPER];
}

bool pm_setup_move_focus(pm_setup_state_t *state, int direction)
{
    if (!state || direction == 0) {
        return false;
    }
    uint8_t index = state->focus;
    if (index >= PM_SETUP_FOCUS_COUNT) {
        index = 0;
    }
    for (unsigned step = 0; step < PM_SETUP_FOCUS_COUNT; step++) {
        if (direction > 0) {
            index = (uint8_t)((index + 1u) % PM_SETUP_FOCUS_COUNT);
        } else {
            index = (uint8_t)((index + PM_SETUP_FOCUS_COUNT - 1u) % PM_SETUP_FOCUS_COUNT);
        }
        if (!pm_setup_control_visible(state, index)) {
            continue;
        }
        if (index == state->focus) {
            return false;
        }
        state->focus = index;
        return true;
    }
    return false;
}

pm_setup_toggle_result_t pm_setup_toggle_focus(pm_setup_state_t *state)
{
    uint8_t bit = pm_setup_focused_charset(state);
    if (bit == 0u) {
        return PM_SETUP_TOGGLE_NONE;
    }
    if ((state->enabled_mask & bit) != 0u) {
        uint8_t remaining = (uint8_t)(state->enabled_mask & (uint8_t)~bit);
        if (remaining == 0u) {
            return PM_SETUP_TOGGLE_REJECTED_LAST;
        }
        state->enabled_mask = remaining;
    } else {
        state->enabled_mask = (uint8_t)(state->enabled_mask | bit);
    }
    return PM_SETUP_TOGGLE_CHANGED;
}

bool pm_setup_adjust_length(pm_setup_state_t *state, int delta)
{
    if (!state || state->manual_mode || delta == 0) {
        return false;
    }
    int current = (int)state->gen_len;
    if (current < (int)PM_GEN_MIN_LEN || current > (int)PM_GEN_MAX_LEN) {
        current = PM_GEN_DEFAULT_LEN;
    }
    int next = current + delta;
    if (next < (int)PM_GEN_MIN_LEN) {
        next = (int)PM_GEN_MIN_LEN;
    } else if (next > (int)PM_GEN_MAX_LEN) {
        next = (int)PM_GEN_MAX_LEN;
    }
    if (next == current) {
        return false;
    }
    state->gen_len = (uint8_t)next;
    state->saved_gen_len = state->gen_len;
    return true;
}

bool pm_setup_add_focused(const pm_setup_state_t *state)
{
    return state && state->focus == PM_SETUP_FOCUS_ADD;
}
