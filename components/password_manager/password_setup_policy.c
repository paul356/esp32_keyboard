/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable Add Password character-set setup model.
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
    state->focus = PM_SETUP_FOCUS_CONTINUE;
    state->manual_mode = false;
}

void pm_setup_set_manual(pm_setup_state_t *state, bool manual)
{
    if (!state) {
        return;
    }
    state->manual_mode = manual;
    if (manual) {
        state->focus = PM_SETUP_FOCUS_CONTINUE;
    }
}

bool pm_setup_checkboxes_visible(const pm_setup_state_t *state)
{
    return state && !state->manual_mode;
}

uint8_t pm_setup_focused_charset(const pm_setup_state_t *state)
{
    if (!state || state->manual_mode || state->focus >= PM_SETUP_CHECKBOX_COUNT) {
        return 0u;
    }
    return pm_setup_checkbox_bits[state->focus];
}

bool pm_setup_move_focus(pm_setup_state_t *state, int direction)
{
    if (!state || state->manual_mode || direction == 0) {
        return false;
    }
    int next = (int)state->focus + (direction > 0 ? 1 : -1);
    if (next < 0) {
        next = (int)PM_SETUP_FOCUS_COUNT - 1;
    } else if (next >= (int)PM_SETUP_FOCUS_COUNT) {
        next = 0;
    }
    if ((uint8_t)next == state->focus) {
        return false;
    }
    state->focus = (uint8_t)next;
    return true;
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

bool pm_setup_continue_focused(const pm_setup_state_t *state)
{
    if (!state) {
        return false;
    }
    return state->manual_mode || state->focus == PM_SETUP_FOCUS_CONTINUE;
}
