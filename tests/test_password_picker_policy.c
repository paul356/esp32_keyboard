/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure password name picker selection policy.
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

static void make_entry(pm_entry_t *entry, const char *name)
{
    memset(entry, 0, sizeof(*entry));
    entry->name_len = strlen(name);
    snprintf(entry->name, sizeof(entry->name), "%s", name);
}

static void test_sort_canonical_names(void)
{
    pm_entry_t entries[6];
    make_entry(&entries[0], "zeta");
    make_entry(&entries[1], "Alpha");
    make_entry(&entries[2], "albert");
    make_entry(&entries[3], "Beta");
    make_entry(&entries[4], "alpha two");
    make_entry(&entries[5], "ALPHA");

    pm_picker_sort_entries(entries, 6);
    CHECK(strcmp(entries[0].name, "albert") == 0);
    CHECK(strcmp(entries[1].name, "Alpha") == 0);
    CHECK(strcmp(entries[2].name, "ALPHA") == 0);
    CHECK(strcmp(entries[3].name, "alpha two") == 0);
    CHECK(strcmp(entries[4].name, "Beta") == 0);
    CHECK(strcmp(entries[5].name, "zeta") == 0);
    CHECK(entries[0].name_len == 6);
    CHECK(entries[4].name_len == 4);

    pm_picker_sort_entries(entries, 1);
    pm_picker_sort_entries(NULL, 6);
}

static void test_empty_picker(void)
{
    pm_picker_state_t state;
    pm_entry_t entries[1];
    const pm_entry_t *selected = (const pm_entry_t *)&state;

    pm_picker_init(&state, 0, 3);
    CHECK(state.selected == 0u);
    CHECK(state.scroll_offset == 0u);
    CHECK(pm_picker_visible_start(&state) == 0u);
    CHECK(pm_picker_visible_count(&state) == 0u);
    CHECK(!pm_picker_move(&state, 1));
    CHECK(!pm_picker_move(&state, -1));
    CHECK(!pm_picker_confirm(&state, entries, 1, &selected));
    CHECK(selected == (const pm_entry_t *)&state);
    pm_picker_cancel(&state);
    CHECK(state.selected == 0u && state.scroll_offset == 0u);
}

static void test_navigation_wrap_and_scroll(void)
{
    pm_entry_t entries[4];
    make_entry(&entries[0], "One");
    make_entry(&entries[1], "Four");
    make_entry(&entries[2], "Eight");
    make_entry(&entries[3], "Twelve");

    pm_picker_state_t state;
    pm_picker_init(&state, 4, 3);
    CHECK(pm_picker_visible_start(&state) == 0u);
    CHECK(pm_picker_visible_count(&state) == 3u);

    const pm_entry_t *selected = NULL;
    CHECK(pm_picker_confirm(&state, entries, 4, &selected) &&
          selected == &entries[0]);

    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 1u && state.scroll_offset == 0u);
    CHECK(pm_picker_confirm(&state, entries, 4, &selected) &&
          selected == &entries[1]);

    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 2u && state.scroll_offset == 0u);
    CHECK(pm_picker_confirm(&state, entries, 4, &selected) &&
          selected == &entries[2]);

    /* Moving to index 3 scrolls the 3-row window to start at index 1. */
    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 3u && state.scroll_offset == 1u);
    CHECK(pm_picker_visible_start(&state) == 1u);
    CHECK(pm_picker_visible_count(&state) == 3u);
    CHECK(pm_picker_confirm(&state, entries, 4, &selected) &&
          selected == &entries[3]);

    /* Down wraps to the first entry and back to the top window. */
    CHECK(pm_picker_move(&state, 1));
    CHECK(state.selected == 0u && state.scroll_offset == 0u);

    /* Up wraps to the last entry and shows the bottom window. */
    CHECK(pm_picker_move(&state, -1));
    CHECK(state.selected == 3u && state.scroll_offset == 1u);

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
    make_entry(&entries[0], "Three");
    make_entry(&entries[1], "Five");

    pm_picker_state_t state;
    pm_picker_init(&state, 2, 3);
    CHECK(pm_picker_visible_count(&state) == 2u);
    CHECK(pm_picker_move(&state, 1));
    const pm_entry_t *selected = NULL;
    CHECK(pm_picker_confirm(&state, entries, 2, &selected) &&
          selected == &entries[1] && strcmp(selected->name, "Five") == 0);

    pm_picker_cancel(&state);
    CHECK(state.selected == 0u && state.scroll_offset == 0u);
    selected = NULL;
    CHECK(pm_picker_confirm(&state, entries, 2, &selected) &&
          selected == &entries[0] && strcmp(selected->name, "Three") == 0);

    /* Entry list shorter than state.count or corrupt selection rejects. */
    selected = &entries[0];
    CHECK(!pm_picker_confirm(&state, entries, 0, &selected));
    CHECK(selected == &entries[0]);
    state.selected = 9u;
    CHECK(!pm_picker_confirm(&state, entries, 2, &selected));
    state.selected = 0u;
    CHECK(!pm_picker_confirm(&state, NULL, 2, &selected));
    CHECK(!pm_picker_confirm(&state, entries, 2, NULL));
}

int main(void)
{
    test_sort_canonical_names();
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
