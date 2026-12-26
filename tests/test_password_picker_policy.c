/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure password ID picker selection policy.
 */

#include <stdio.h>
#include <string.h>

#include "password_picker_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static void make_entry(pm_entry_t *entry, uint8_t id, const char *name)
{
    memset(entry, 0, sizeof(*entry));
    entry->id = id;
    snprintf(entry->name, sizeof(entry->name), "%s", name);
}

static void test_sort_ascending_ids(void)
{
    pm_entry_t entries[4];
    make_entry(&entries[0], 9, "Nine");
    make_entry(&entries[1], 2, "Two");
    make_entry(&entries[2], 7, "Seven");
    make_entry(&entries[3], 1, "One");

    pm_picker_sort_entries(entries, 4);
    CHECK(entries[0].id == 1 && strcmp(entries[0].name, "One") == 0);
    CHECK(entries[1].id == 2 && strcmp(entries[1].name, "Two") == 0);
    CHECK(entries[2].id == 7 && strcmp(entries[2].name, "Seven") == 0);
    CHECK(entries[3].id == 9 && strcmp(entries[3].name, "Nine") == 0);

    pm_picker_sort_entries(entries, 1);
    pm_picker_sort_entries(NULL, 4);
}

static void test_empty_picker(void)
{
    pm_picker_state_t state;
    pm_entry_t entries[1];
    uint8_t id = 0xAAu;

    pm_picker_init(&state, 0, 3);
    CHECK(state.selected == 0u);
    CHECK(state.scroll_offset == 0u);
    CHECK(pm_picker_visible_start(&state) == 0u);
    CHECK(pm_picker_visible_count(&state) == 0u);
    CHECK(!pm_picker_move(&state, 1));
    CHECK(!pm_picker_move(&state, -1));
    CHECK(!pm_picker_confirm(&state, entries, 1, &id));
    CHECK(id == 0xAAu);
    pm_picker_cancel(&state);
    CHECK(state.selected == 0u && state.scroll_offset == 0u);
}

static void test_navigation_wrap_and_scroll(void)
{
    pm_entry_t entries[4];
    make_entry(&entries[0], 1, "One");
    make_entry(&entries[1], 4, "Four");
    make_entry(&entries[2], 8, "Eight");
    make_entry(&entries[3], 12, "Twelve");

    pm_picker_state_t state;
    pm_picker_init(&state, 4, 3);
    CHECK(pm_picker_visible_start(&state) == 0u);
    CHECK(pm_picker_visible_count(&state) == 3u);

    uint8_t id = 0;
    CHECK(pm_picker_confirm(&state, entries, 4, &id) && id == 1u);

    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 1u && state.scroll_offset == 0u);
    CHECK(pm_picker_confirm(&state, entries, 4, &id) && id == 4u);

    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 2u && state.scroll_offset == 0u);
    CHECK(pm_picker_confirm(&state, entries, 4, &id) && id == 8u);

    /* Moving to index 3 scrolls the 3-row window to start at index 1. */
    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 3u && state.scroll_offset == 1u);
    CHECK(pm_picker_visible_start(&state) == 1u);
    CHECK(pm_picker_visible_count(&state) == 3u);
    CHECK(pm_picker_confirm(&state, entries, 4, &id) && id == 12u);

    /* Down wraps to the first entry and back to the top window. */
    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 0u && state.scroll_offset == 0u);

    /* Up wraps to the last entry and shows the bottom window. */
    CHECK(pm_picker_move(&state, -1));
    CHECK(state.selected == 3u && state.scroll_offset == 1u);

    /* Up inside the visible window keeps the scroll offset. */
    CHECK(pm_picker_move(&state, -1));
    CHECK(state.selected == 2u && state.scroll_offset == 1u);
    CHECK(pm_picker_move(&state, -1));
    CHECK(state.selected == 1u && state.scroll_offset == 1u);
    CHECK(pm_picker_move(&state, -1));
    CHECK(state.selected == 0u && state.scroll_offset == 0u);

    CHECK(!pm_picker_move(&state, 0));
    CHECK(state.selected == 0u);
}

static void test_confirm_cancel_bounds(void)
{
    pm_entry_t entries[2];
    make_entry(&entries[0], 3, "Three");
    make_entry(&entries[1], 5, "Five");

    pm_picker_state_t state;
    pm_picker_init(&state, 2, 3);
    CHECK(pm_picker_visible_count(&state) == 2u);
    CHECK(pm_picker_move(&state, 1));
    CHECK(pm_picker_confirm(&state, entries, 2, &(uint8_t){0}) == true);

    uint8_t id = 0xEEu;
    pm_picker_cancel(&state);
    CHECK(state.selected == 0u && state.scroll_offset == 0u);
    CHECK(pm_picker_confirm(&state, entries, 2, &id) && id == 3u);

    /* Entry list shorter than state.count or corrupt selection rejects. */
    CHECK(!pm_picker_confirm(&state, entries, 0, &id));
    state.selected = 9u;
    CHECK(!pm_picker_confirm(&state, entries, 2, &id));
    CHECK(!pm_picker_confirm(&state, NULL, 2, &id));
    CHECK(!pm_picker_confirm(&state, entries, 2, NULL));
}

int main(void)
{
    test_sort_ascending_ids();
    test_empty_picker();
    test_navigation_wrap_and_scroll();
    test_confirm_cancel_bounds();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password picker policy tests passed\n");
    return 0;
}
