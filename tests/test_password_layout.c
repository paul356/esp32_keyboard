/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the graphical password screen pixel budgets on the 284x76
 * panel.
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

    CHECK(PW_CONTENT_WIDTH_PX == 282u);
    CHECK(PW_CONTENT_HEIGHT_PX == 48u);
    CHECK(2u * PW_SCREEN_PAD_PX + PW_HEADER_HEIGHT_PX +
              PW_CONTENT_HEIGHT_PX + PW_FOOTER_HEIGHT_PX == LCD_HEIGHT);

    CHECK(PW_LIST_VISIBLE_ITEMS == 3u);
    CHECK(PW_LIST_PANEL_HEIGHT_PX == 47u);
    CHECK(PW_LIST_PANEL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_LIST_LABEL_WIDTH_PX > 0u);

    CHECK(PW_SETUP_FIELDS_HEIGHT_PX == 42u);
    CHECK(PW_SETUP_FIELDS_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_FIELD_VALUE_WIDTH_PX > 0u);

    CHECK(PW_FORM_HEIGHT_PX == 48u);
    CHECK(PW_FORM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_FORM_CHECKBOX_HEIGHT_PX == 11u);
    CHECK(PW_FORM_OPTIONS_HEIGHT_PX == 2u * PW_FORM_CHECKBOX_HEIGHT_PX);
    CHECK(PW_FORM_OPTIONS_HEIGHT_PX == 22u);
    CHECK(PW_FORM_HEIGHT_PX == PW_FORM_NAME_ROW_HEIGHT_PX +
                               PW_FORM_MODE_ROW_HEIGHT_PX +
                               PW_FORM_OPTIONS_HEIGHT_PX);
    CHECK(PW_FORM_CHARSET_WIDTH_PX + PW_FORM_OPTIONS_WIDTH_PX == PW_CONTENT_WIDTH_PX);
    CHECK(PW_FORM_CHARSET_WIDTH_PX % 2u == 0u);
    CHECK(PW_FORM_CHECKBOX_WIDTH_PX * 2u == PW_FORM_CHARSET_WIDTH_PX);
    CHECK(PW_FORM_NAME_LABEL_WIDTH_PX + PW_FORM_NAME_VALUE_WIDTH_PX ==
          PW_CONTENT_WIDTH_PX);
    CHECK(PW_FORM_MANUAL_VALUE_WIDTH_PX > 0u);
    CHECK(PW_AUTH_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_AUTH_HEIGHT_PX == 40u);

    CHECK(PW_INPUT_LOCAL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_CONFIRM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_NAME_CARD_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_MESSAGE_ROW_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password layout tests passed\n");
    return 0;
}
