/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure Add Password form/setup model.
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
    CHECK(state.focus == PM_SETUP_FOCUS_NAME);
    CHECK(state.gen_len == PM_GEN_DEFAULT_LEN);
    CHECK(state.gen_len == 16u);
    CHECK(state.saved_gen_len == 16u);
    CHECK(!pm_setup_add_focused(&state));
    CHECK(pm_setup_checkboxes_visible(&state));
    CHECK(pm_setup_focused_charset(&state) == 0u);

    /* Down / encoder CW cycles through visible Generate controls:
     * Name -> Mode -> Upper -> Lower -> Digits -> Symbols -> Length -> Add. */
    const uint8_t expected[] = {
        PM_SETUP_FOCUS_MODE,
        PM_SETUP_FOCUS_UPPER,
        PM_SETUP_FOCUS_LOWER,
        PM_SETUP_FOCUS_DIGITS,
        PM_SETUP_FOCUS_SYMBOLS,
        PM_SETUP_FOCUS_LENGTH,
        PM_SETUP_FOCUS_ADD,
    };
    const uint8_t bits[] = {
        0u,
        PM_CHARSET_UPPER,
        PM_CHARSET_LOWER,
        PM_CHARSET_DIGITS,
        PM_CHARSET_SYMBOLS,
        0u,
        0u,
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        CHECK(pm_setup_move_focus(&state, 1));
        CHECK(state.focus == expected[i]);
        CHECK(pm_setup_focused_charset(&state) == bits[i]);
        CHECK(pm_setup_add_focused(&state) == (i == 6u));
    }
    CHECK(!pm_setup_move_focus(&state, 0));
    CHECK(state.focus == PM_SETUP_FOCUS_ADD);

    /* Wrap forward to Name and backward through the same visible ring. */
    CHECK(pm_setup_move_focus(&state, 1));
    CHECK(state.focus == PM_SETUP_FOCUS_NAME);
    CHECK(pm_setup_move_focus(&state, -1));
    CHECK(state.focus == PM_SETUP_FOCUS_ADD);
    CHECK(pm_setup_move_focus(&state, -1));
    CHECK(state.focus == PM_SETUP_FOCUS_LENGTH);
    CHECK(pm_setup_move_focus(&state, -1));
    CHECK(state.focus == PM_SETUP_FOCUS_SYMBOLS);

    printf("PASS setup reset, focus mapping and encoder/direction navigation\n");
}

static void test_toggle_and_last_set_rejection(void)
{
    pm_setup_state_t state;
    pm_setup_reset(&state);

    /* Add focus is the continue action, not a toggle. */
    CHECK(pm_setup_control_visible(&state, PM_SETUP_FOCUS_ADD));
    CHECK(!pm_setup_control_visible(&state, PM_SETUP_FOCUS_MANUAL));
    CHECK(pm_setup_move_focus(&state, 1)); /* Mode */
    CHECK(pm_setup_move_focus(&state, 1)); /* Upper */
    CHECK(pm_setup_focused_charset(&state) == PM_CHARSET_UPPER);
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == (PM_CHARSET_ALL & ~PM_CHARSET_UPPER));
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);

    /* Disable three sets, then reject clearing the last enabled one. */
    pm_setup_reset(&state);
    CHECK(pm_setup_move_focus(&state, 1)); /* Mode */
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
    CHECK(pm_setup_move_focus(&state, 1)); /* Length */
    CHECK(pm_setup_move_focus(&state, 1)); /* Add */
    CHECK(pm_setup_move_focus(&state, 1)); /* Name */
    CHECK(pm_setup_move_focus(&state, 1)); /* Mode */
    CHECK(pm_setup_move_focus(&state, 1)); /* Upper */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    CHECK(state.enabled_mask == (PM_CHARSET_UPPER | PM_CHARSET_SYMBOLS));

    printf("PASS input toggle and last-enabled-set rejection\n");
}

static void test_generated_length_control(void)
{
    pm_setup_state_t state;
    pm_setup_reset(&state);
    CHECK(pm_setup_adjust_length(&state, 0) == false);
    CHECK(pm_setup_adjust_length(&state, 1) == true);
    CHECK(state.gen_len == 17u);
    CHECK(state.saved_gen_len == 17u);
    CHECK(pm_setup_adjust_length(&state, -2) == true);
    CHECK(state.gen_len == 15u);
    CHECK(pm_setup_adjust_length(&state, -100) == true);
    CHECK(state.gen_len == PM_GEN_MIN_LEN);
    CHECK(pm_setup_adjust_length(&state, -1) == false);
    CHECK(state.gen_len == PM_GEN_MIN_LEN);
    CHECK(pm_setup_adjust_length(&state, 1000) == true);
    CHECK(state.gen_len == PM_GEN_MAX_LEN);
    CHECK(pm_setup_adjust_length(&state, 1) == false);
    CHECK(state.gen_len == PM_GEN_MAX_LEN);

    /* Manual mode uses gen_len = 0 and ignores length adjustment; switching
     * back restores the last Generate length. */
    CHECK(pm_setup_adjust_length(&state, -44) == true);
    CHECK(state.gen_len == 20u);
    pm_setup_set_manual(&state, true);
    CHECK(state.manual_mode);
    CHECK(state.gen_len == 0u);
    CHECK(state.saved_gen_len == 20u);
    CHECK(!pm_setup_adjust_length(&state, 1));
    CHECK(state.gen_len == 0u);
    pm_setup_set_manual(&state, false);
    CHECK(!state.manual_mode);
    CHECK(state.gen_len == 20u);

    printf("PASS generated length control (8-64, default 16, manual gen_len=0)\n");
}

static void test_mode_switch_and_reset(void)
{
    pm_setup_state_t state;
    pm_setup_reset(&state);
    CHECK(pm_setup_move_focus(&state, 1)); /* Mode */
    CHECK(pm_setup_move_focus(&state, 1)); /* Upper */
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_CHANGED);
    uint8_t saved_mask = state.enabled_mask;
    CHECK(saved_mask == (PM_CHARSET_ALL & ~PM_CHARSET_UPPER));

    /* Focus on a hidden control is moved to Mode when switching to Manual. */
    pm_setup_set_manual(&state, true);
    CHECK(state.manual_mode);
    CHECK(!pm_setup_checkboxes_visible(&state));
    CHECK(state.focus == PM_SETUP_FOCUS_MODE);
    CHECK(pm_setup_focused_charset(&state) == 0u);
    CHECK(pm_setup_move_focus(&state, 1));
    CHECK(state.focus == PM_SETUP_FOCUS_MANUAL);
    CHECK(pm_setup_move_focus(&state, 1));
    CHECK(state.focus == PM_SETUP_FOCUS_ADD);
    CHECK(pm_setup_move_focus(&state, 1));
    CHECK(state.focus == PM_SETUP_FOCUS_NAME);

    /* Manual visible ring skips checkboxes and the length selector. */
    CHECK(pm_setup_move_focus(&state, 1)); /* Mode */
    CHECK(pm_setup_move_focus(&state, 1)); /* Manual */
    CHECK(state.focus == PM_SETUP_FOCUS_MANUAL);
    CHECK(pm_setup_toggle_focus(&state) == PM_SETUP_TOGGLE_NONE);
    CHECK(state.enabled_mask == saved_mask);

    /* Focus on the Manual field moves back to Mode when returning to Generate. */
    pm_setup_set_manual(&state, false);
    CHECK(!state.manual_mode);
    CHECK(pm_setup_checkboxes_visible(&state));
    CHECK(state.focus == PM_SETUP_FOCUS_MODE);
    CHECK(state.enabled_mask == saved_mask);

    /* Re-entering Add Password restores all four sets, Generate mode, 16. */
    pm_setup_reset(&state);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);
    CHECK(state.manual_mode == false);
    CHECK(state.focus == PM_SETUP_FOCUS_NAME);
    CHECK(state.gen_len == 16u);

    pm_setup_set_manual(&state, true);
    pm_setup_reset(&state);
    CHECK(!state.manual_mode);
    CHECK(state.enabled_mask == PM_CHARSET_ALL);
    CHECK(state.gen_len == 16u && state.saved_gen_len == 16u);

    printf("PASS mode switch preservation and reset-to-all\n");
}

static void test_null_safety(void)
{
    CHECK(!pm_setup_checkboxes_visible(NULL));
    CHECK(!pm_setup_control_visible(NULL, PM_SETUP_FOCUS_NAME));
    CHECK(pm_setup_focused_charset(NULL) == 0u);
    CHECK(!pm_setup_move_focus(NULL, 1));
    CHECK(pm_setup_toggle_focus(NULL) == PM_SETUP_TOGGLE_NONE);
    CHECK(!pm_setup_adjust_length(NULL, 1));
    CHECK(!pm_setup_add_focused(NULL));
    pm_setup_reset(NULL);
    pm_setup_set_manual(NULL, true);
    CHECK(!pm_setup_checkboxes_visible(NULL));

    printf("PASS setup model null safety\n");
}

int main(void)
{
    test_reset_and_focus_navigation();
    test_toggle_and_last_set_rejection();
    test_generated_length_control();
    test_mode_switch_and_reset();
    test_null_safety();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password setup policy tests passed\n");
    return 0;
}
