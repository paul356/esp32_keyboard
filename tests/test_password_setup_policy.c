/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure Add Password character-set setup model.
 */

#include <stdio.h>

#include "password_setup_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static void test_reset_and_focus_navigation(void)
{
    pm_setup_state_t state;
    pm_setup_reset(&state);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);
    CHECK(state.manual_mode == false);
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);
    CHECK(pm_setup_continue_focused(&state));
    CHECK(pm_setup_checkboxes_visible(&state));
    CHECK(pm_setup_focused_charset(&state) == 0u);

    /* Down / encoder CW cycles Continue -> Upper -> Lower -> Digits ->
     * Symbols -> Continue. */
    const uint8_t expected[] = {
        PM_SETUP_FOCUS_UPPER,
        PM_SETUP_FOCUS_LOWER,
        PM_SETUP_FOCUS_DIGITS,
        PM_SETUP_FOCUS_SYMBOLS,
        PM_SETUP_FOCUS_CONTINUE,
    };
    const uint8_t bits[] = {
        PM_CHARSET_UPPER,
        PM_CHARSET_LOWER,
        PM_CHARSET_DIGITS,
        PM_CHARSET_SYMBOLS,
        0u,
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        CHECK(pm_setup_move_focus(&state, 1));
        CHECK(state.focus == expected[i]);
        CHECK(pm_setup_focused_charset(&state) == bits[i]);
        CHECK(pm_setup_continue_focused(&state) == (i == 4u));
    }
    CHECK(!pm_setup_move_focus(&state, 0));
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);

    /* Up / encoder CCW moves the opposite direction with wrap-around. */
    CHECK(pm_setup_move_focus(&state, -1));
    CHECK(state.focus == PM_SETUP_FOCUS_SYMBOLS);
    CHECK(pm_setup_move_focus(&state, -1));
    CHECK(state.focus == PM_SETUP_FOCUS_DIGITS);
    CHECK(pm_setup_move_focus(&state, 1));
    CHECK(state.focus == PM_SETUP_FOCUS_SYMBOLS);
    CHECK(pm_setup_move_focus(&state, 1));
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);

    printf("PASS setup reset, focus mapping and encoder/direction navigation\n");
}

static void test_toggle_and_last_set_rejection(void)
{
    pm_setup_state_t state;
    pm_setup_reset(&state);

    /* Enter on Continue is the continue action, not a toggle. */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_NONE);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);

    CHECK(pm_setup_move_focus(&state, 1)); /* Upper */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == (PM_CHARSET_ALL & ~PM_CHARSET_UPPER));
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);

    /* Disable three sets, then reject clearing the last enabled one. */
    pm_setup_reset(&state);
    CHECK(pm_setup_move_focus(&state, 1)); /* Upper */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(pm_setup_move_focus(&state, 1)); /* Lower */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(pm_setup_move_focus(&state, 1)); /* Digits */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == PM_CHARSET_SYMBOLS);
    CHECK(pm_setup_move_focus(&state, 1)); /* Symbols */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_REJECTED_LAST);
    CHECK(state.enabled_mask == PM_CHARSET_SYMBOLS);
    CHECK(state.focus == PM_SETUP_FOCUS_SYMBOLS);

    /* Re-enable another set, then the last one can be turned off. */
    CHECK(pm_setup_move_focus(&state, 1)); /* Symbols -> Continue */
    CHECK(pm_setup_move_focus(&state, 1)); /* Continue -> Upper */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == (PM_CHARSET_UPPER | PM_CHARSET_SYMBOLS));
    CHECK(pm_setup_move_focus(&state, 1)); /* Lower */
    CHECK(pm_setup_move_focus(&state, 1)); /* Digits */
    CHECK(pm_setup_move_focus(&state, 1)); /* Symbols */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == PM_CHARSET_UPPER);

    printf("PASS input toggle and last-enabled-set rejection\n");
}

static void test_mode_switch_and_reset(void)
{
    pm_setup_state_t state;
    pm_setup_reset(&state);
    CHECK(pm_setup_move_focus(&state, 1)); /* Upper */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    uint8_t saved_mask = state.enabled_mask;
    CHECK(saved_mask == (PM_CHARSET_ALL & ~PM_CHARSET_UPPER));

    pm_setup_set_manual(&state, true);
    CHECK(state.manual_mode);
    CHECK(!pm_setup_checkboxes_visible(&state));
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);
    CHECK(pm_setup_continue_focused(&state));
    CHECK(pm_setup_focused_charset(&state) == 0u);
    CHECK(!pm_setup_move_focus(&state, 1));
    CHECK(!pm_setup_move_focus(&state, -1));
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_NONE);
    CHECK(state.enabled_mask == saved_mask);

    pm_setup_set_manual(&state, false);
    CHECK(!state.manual_mode);
    CHECK(pm_setup_checkboxes_visible(&state));
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);
    CHECK(state.enabled_mask == saved_mask);

    /* Re-entering Add Password restores all four sets and Generate mode. */
    pm_setup_reset(&state);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);
    CHECK(state.manual_mode == false);
    CHECK(state.focus == PM_SETUP_FOCUS_CONTINUE);

    pm_setup_set_manual(&state, true);
    pm_setup_reset(&state);
    CHECK(!state.manual_mode);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);

    printf("PASS mode switch preservation and reset-to-all\n");
}

static void test_null_safety(void)
{
    CHECK(!pm_setup_checkboxes_visible(NULL));
    CHECK(pm_setup_focused_charset(NULL) == 0u);
    CHECK(!pm_setup_move_focus(NULL, 1));
    CHECK(pm_setup_toggle_focus(NULL) == PM_SETUP_TOGGLE_NONE);
    CHECK(!pm_setup_continue_focused(NULL));
    pm_setup_reset(NULL);
    pm_setup_set_manual(NULL, true);
    CHECK(!pm_setup_checkboxes_visible(NULL));

    printf("PASS setup model null safety\n");
}

int main(void)
{
    test_reset_and_focus_navigation();
    test_toggle_and_last_set_rejection();
    test_mode_switch_and_reset();
    test_null_safety();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password setup policy tests passed\n");
    return 0;
}
