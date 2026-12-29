/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable Add Password form/setup model.
 * This module must not depend on ESP-IDF APIs.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "password_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Focusable controls on the single-screen Add Password form. */
typedef enum {
    PM_SETUP_FOCUS_NAME = 0,
    PM_SETUP_FOCUS_MODE,
    PM_SETUP_FOCUS_UPPER,
    PM_SETUP_FOCUS_LOWER,
    PM_SETUP_FOCUS_DIGITS,
    PM_SETUP_FOCUS_SYMBOLS,
    PM_SETUP_FOCUS_LENGTH,
    PM_SETUP_FOCUS_MANUAL,
    PM_SETUP_FOCUS_ADD,
    PM_SETUP_FOCUS_COUNT
} pm_setup_focus_t;

#define PM_SETUP_CHECKBOX_COUNT 4u

typedef struct {
    /* Character sets offered in Generate mode (PM_CHARSET_* bits). */
    uint8_t enabled_mask;
    /* Currently focused control (pm_setup_focus_t). */
    uint8_t focus;
    bool manual_mode;
    /* Active generated length: PM_GEN_MIN_LEN..PM_GEN_MAX_LEN in Generate
     * mode, 0 in Manual mode. */
    uint8_t gen_len;
    /* Last Generate-mode length, restored when switching back from Manual. */
    uint8_t saved_gen_len;
} pm_setup_state_t;

typedef enum {
    PM_SETUP_TOGGLE_NONE = 0,
    PM_SETUP_TOGGLE_CHANGED,
    PM_SETUP_TOGGLE_REJECTED_LAST
} pm_setup_toggle_result_t;

/* Fresh Add Password form: all four sets enabled, Generate mode, length 16,
 * focus on the name field. */
void pm_setup_reset(pm_setup_state_t *state);

/* Switch Generate/Manual. Manual hides checkboxes/length and sets gen_len to
 * 0 while remembering the Generate length; focus moves to Mode if it was on a
 * now-hidden control. The enabled mask is preserved. */
void pm_setup_set_manual(pm_setup_state_t *state, bool manual);

bool pm_setup_checkboxes_visible(const pm_setup_state_t *state);
bool pm_setup_control_visible(const pm_setup_state_t *state, uint8_t control);

/* Move focus across visible controls. direction > 0 is Down/Right/encoder CW,
 * direction < 0 is Up/Left/encoder CCW; wraps and skips hidden controls. */
bool pm_setup_move_focus(pm_setup_state_t *state, int direction);

/* Charset bit for the focused checkbox, or 0 when another control is focused
 * or checkboxes are hidden. */
uint8_t pm_setup_focused_charset(const pm_setup_state_t *state);

/* Toggle the focused checkbox; clearing the last enabled set is rejected
 * without changing the mask. */
pm_setup_toggle_result_t pm_setup_toggle_focus(pm_setup_state_t *state);

/* Adjust the Generate-mode length by delta, clamped to 8..64. No-op in
 * Manual mode. Returns true when gen_len changed. */
bool pm_setup_adjust_length(pm_setup_state_t *state, int delta);

/* True when the Add action row has focus. */
bool pm_setup_add_focused(const pm_setup_state_t *state);

#ifdef __cplusplus
}
#endif
