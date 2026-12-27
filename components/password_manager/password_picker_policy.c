/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable password name picker selection policy.
 */

#include "password_picker_policy.h"

void pm_picker_sort_entries(pm_entry_t *entries, size_t count)
{
    if (!entries || count < 2u) {
        return;
    }
    for (size_t i = 1u; i < count; i++) {
        pm_entry_t key = entries[i];
        size_t j = i;
        while (j > 0u &&
               pm_name_canonical_compare(entries[j - 1u].name,
                                         entries[j - 1u].name_len,
                                         key.name, key.name_len) > 0) {
            entries[j] = entries[j - 1u];
            j--;
        }
        entries[j] = key;
    }
}

void pm_picker_init(pm_picker_state_t *state, size_t count, size_t visible_rows)
{
    if (!state) {
        return;
    }
    state->count = count;
    state->selected = 0u;
    state->scroll_offset = 0u;
    state->visible_rows = visible_rows;
}

bool pm_picker_move(pm_picker_state_t *state, int direction)
{
    if (!state || state->count == 0u || direction == 0) {
        return false;
    }
    size_t previous = state->selected;
    if (direction > 0) {
        state->selected = (state->selected + 1u) % state->count;
    } else {
        state->selected = (state->selected + state->count - 1u) % state->count;
    }

    if (state->visible_rows == 0u) {
        state->scroll_offset = 0u;
    } else if (state->selected < state->scroll_offset) {
        state->scroll_offset = state->selected;
    } else if (state->selected >= state->scroll_offset + state->visible_rows) {
        state->scroll_offset = state->selected - state->visible_rows + 1u;
    }
    size_t max_start = state->count > state->visible_rows
                           ? state->count - state->visible_rows
                           : 0u;
    if (state->scroll_offset > max_start) {
        state->scroll_offset = max_start;
    }
    return state->selected != previous;
}

bool pm_picker_confirm(const pm_picker_state_t *state, const pm_entry_t *entries,
                       size_t entry_count, const pm_entry_t **out_entry)
{
    if (!state || !entries || !out_entry || state->count == 0u) {
        return false;
    }
    if (state->selected >= state->count || state->selected >= entry_count) {
        return false;
    }
    *out_entry = &entries[state->selected];
    return true;
}

void pm_picker_cancel(pm_picker_state_t *state)
{
    if (!state) {
        return;
    }
    state->selected = 0u;
    state->scroll_offset = 0u;
}

size_t pm_picker_visible_start(const pm_picker_state_t *state)
{
    if (!state || state->count == 0u) {
        return 0u;
    }
    return state->scroll_offset < state->count ? state->scroll_offset : state->count - 1u;
}

size_t pm_picker_visible_count(const pm_picker_state_t *state)
{
    if (!state || state->count == 0u || state->visible_rows == 0u) {
        return 0u;
    }
    size_t start = pm_picker_visible_start(state);
    size_t remaining = state->count - start;
    return remaining < state->visible_rows ? remaining : state->visible_rows;
}
