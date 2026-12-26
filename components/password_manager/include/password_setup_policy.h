/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable Add Password character-set setup model.
 * This module must not depend on ESP-IDF APIs.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "password_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Focus indices 0..3 correspond to PM_CHARSET_UPPER..PM_CHARSET_SYMBOLS. */
#define PM_SETUP_CHECKBOX_COUNT 4u
typedef enum {
    PM_SETUP_FOCUS_UPPER = 0,
    PM_SETUP_FOCUS_LOWER,
    PM_SETUP_FOCUS_DIGITS,
    PM_SETUP_FOCUS_SYMBOLS,
    PM_SETUP_FOCUS_CONTINUE,
    PM_SETUP_FOCUS_COUNT
} pm_setup_focus_t;

typedef struct {
    uint8_t enabled_mask;
    uint8_t focus;
    bool manual_mode;
} pm_setup_state_t;

typedef enum {
    PM_SETUP_TOGGLE_NONE = 0,
    PM_SETUP_TOGGLE_CHANGED,
    PM_SETUP_TOGGLE_REJECTED_LAST
} pm_setup_toggle_result_t;

/* Fresh Add Password session: all four sets enabled, Generate mode, focus on
 * the Continue action. */
void pm_setup_reset(pm_setup_state_t *state);

/* Switch Generate/Manual. Manual hides/disables checkboxes and forces focus
 * onto Continue; the enabled mask is preserved. */
void pm_setup_set_manual(pm_setup_state_t *state, bool manual);
bool pm_setup_checkboxes_visible(const pm_setup_state_t *state);

/* Move focus across checkboxes and Continue. direction > 0 is Down / encoder
 * CW, direction < 0 is Up / encoder CCW; wraps and is ignored in Manual mode.
 * Returns true when focus changed. */
bool pm_setup_move_focus(pm_setup_state_t *state, int direction);

/* Charset bit for the focused checkbox, or 0 when Continue is focused or
 * checkboxes are hidden. */
uint8_t pm_setup_focused_charset(const pm_setup_state_t *state);

/* Toggle the focused checkbox; clearing the last enabled set is rejected
 * without changing the mask. */
pm_setup_toggle_result_t pm_setup_toggle_focus(pm_setup_state_t *state);

/* True when Enter should run the Generate/Manual continue action. */
bool pm_setup_continue_focused(const pm_setup_state_t *state);

#ifdef __cplusplus
}
#endif
