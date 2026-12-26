/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the password list pixel budget on the 284x76 panel.
 */

#include <stdio.h>

#include "password_layout.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

int main(void)
{
    CHECK(LCD_WIDTH == 284);
    CHECK(LCD_HEIGHT == 76);
    CHECK(PW_LIST_VISIBLE_ITEMS == 3u);
    CHECK(PW_LIST_REQUIRED_HEIGHT(PW_LIST_VISIBLE_ITEMS) <= LCD_HEIGHT);
    CHECK(PW_LIST_REQUIRED_HEIGHT(PW_LIST_VISIBLE_ITEMS) == 67u);
    CHECK(PW_LIST_REQUIRED_HEIGHT(PW_LIST_VISIBLE_ITEMS + 1u) > LCD_HEIGHT);
    CHECK(PW_LIST_MAX_ROWS_FOR(76u) == 3u);
    CHECK(PW_LIST_MAX_ROWS_FOR(240u) > 3u);
    CHECK(PW_LIST_MAX_ROWS_FOR(20u) == 0u);

    CHECK(PW_CHOOSE_BODY_LINES == 4u);
    CHECK(PW_CHOOSE_BODY_MAX_LINES == 4u);
    CHECK(PW_CHOOSE_REQUIRED_HEIGHT(PW_CHOOSE_BODY_LINES) <= LCD_HEIGHT);
    CHECK(PW_CHOOSE_REQUIRED_HEIGHT(PW_CHOOSE_BODY_LINES) == 67u);
    CHECK(PW_CHOOSE_REQUIRED_HEIGHT(PW_CHOOSE_BODY_LINES + 1u) > LCD_HEIGHT);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password list layout tests passed\n");
    return 0;
}
