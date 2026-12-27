/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable password name picker selection policy.
 * This module must not depend on ESP-IDF APIs.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Selection state for the on-screen password name picker. The entry list is
 * ordered by canonical ASCII-case-insensitive name and the selected index
 * always addresses that list. */
typedef struct {
    size_t count;
    size_t selected;
    size_t scroll_offset;
    size_t visible_rows;
} pm_picker_state_t;

/* Sort entries by canonical ASCII-case-insensitive name (insertion sort;
 * stable for equal names). */
void pm_picker_sort_entries(pm_entry_t *entries, size_t count);

/* Initialize a picker for count sorted entries with the given visible row
 * budget. Empty lists keep selection/scroll at zero. */
void pm_picker_init(pm_picker_state_t *state, size_t count, size_t visible_rows);

/* Move the selection by direction (>0 down, <0 up) with wrap-around and
 * keep the selection inside the visible window. Returns true when the
 * selected index changed, false for empty lists or direction 0. */
bool pm_picker_move(pm_picker_state_t *state, int direction);

/* Confirm the selected entry and return a pointer to it. Returns false for an
 * empty or out-of-range selection without writing *out_entry. */
bool pm_picker_confirm(const pm_picker_state_t *state, const pm_entry_t *entries,
                       size_t entry_count, const pm_entry_t **out_entry);

/* Cancel the picker: clears selection and scroll position. */
void pm_picker_cancel(pm_picker_state_t *state);

/* Visible window helpers; start is clamped and count is limited by both the
 * remaining entries and visible_rows. */
size_t pm_picker_visible_start(const pm_picker_state_t *state);
size_t pm_picker_visible_count(const pm_picker_state_t *state);

#ifdef __cplusplus
}
#endif
