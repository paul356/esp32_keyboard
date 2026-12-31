/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the graphical password screen pixel budgets on the 284x76
 * panel without a permanent footer hint.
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
    CHECK(PW_HEADER_HEIGHT_PX == 15u);
    CHECK(PW_CONTENT_HEIGHT_PX == 59u);
    CHECK(2u * PW_SCREEN_PAD_PX + PW_HEADER_HEIGHT_PX +
              PW_CONTENT_HEIGHT_PX == LCD_HEIGHT);
    CHECK(PW_HEADER_TITLE_WIDTH_PX + PW_HEADER_STATUS_WIDTH_PX +
              2u * PW_HEADER_PAD_X_PX + PW_HEADER_GAP_PX == PW_CONTENT_WIDTH_PX);

    CHECK(PW_LIST_VISIBLE_ITEMS == 3u);
    CHECK(PW_LIST_ROW_HEIGHT_PX == 18u);
    CHECK(PW_LIST_ROW_GAP_PX == 2u);
    CHECK(PW_LIST_PANEL_HEIGHT_PX == 58u);
    CHECK(PW_LIST_PANEL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_LIST_ROW_PAD_X_PX >= 6u);
    CHECK(PW_LIST_ROW_RADIUS_PX >= 3u);
    CHECK(PW_LIST_ROW_ACCENT_WIDTH_PX > 0u);
    CHECK(PW_LIST_ROW_CUE_WIDTH_PX > 0u);
    CHECK(PW_LIST_LABEL_WIDTH_PX > 0u);
    CHECK(PW_LIST_LABEL_WIDTH_PX ==
          PW_LIST_ROW_INNER_WIDTH_PX - PW_LIST_ROW_ACCENT_WIDTH_PX -
              PW_LIST_ROW_CUE_WIDTH_PX - 2u * PW_LIST_ROW_INNER_GAP_PX);

    CHECK(PW_FIELD_ROW_HEIGHT_PX == 24u);
    CHECK(PW_FIELD_ROW_GAP_PX == 5u);
    CHECK(PW_SETUP_FIELDS_HEIGHT_PX == 53u);
    CHECK(PW_SETUP_FIELDS_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_FIELD_LABEL_GAP_PX >= 4u);
    CHECK(PW_FIELD_LABEL_WIDTH_PX + PW_FIELD_INPUT_WIDTH_PX +
              PW_FIELD_LABEL_GAP_PX == PW_CONTENT_WIDTH_PX);
    CHECK(PW_FIELD_VALUE_WIDTH_PX > 0u);
    CHECK(PW_FIELD_VALUE_WIDTH_PX < PW_FIELD_INPUT_WIDTH_PX);

    CHECK(PW_FORM_HEIGHT_PX == 57u);
    CHECK(PW_FORM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_FORM_CHECKBOX_HEIGHT_PX == 11u);
    CHECK(PW_FORM_OPTIONS_HEIGHT_PX ==
          2u * PW_FORM_CHECKBOX_HEIGHT_PX + PW_FORM_CHECKBOX_ROW_GAP_PX);
    CHECK(PW_FORM_OPTIONS_HEIGHT_PX == 23u);
    CHECK(PW_FORM_HEIGHT_PX == PW_FORM_NAME_ROW_HEIGHT_PX +
                               PW_FORM_ROW_GAP_PX +
                               PW_FORM_MODE_ROW_HEIGHT_PX +
                               PW_FORM_ROW_GAP_PX +
                               PW_FORM_OPTIONS_HEIGHT_PX);
    CHECK(PW_FORM_CHARSET_WIDTH_PX + PW_FORM_OPTIONS_WIDTH_PX == PW_CONTENT_WIDTH_PX);
    CHECK(PW_FORM_CHARSET_WIDTH_PX % 2u == 0u);
    CHECK(PW_FORM_CHECKBOX_WIDTH_PX * 2u == PW_FORM_CHARSET_WIDTH_PX);
    CHECK(PW_FORM_NAME_LABEL_WIDTH_PX + PW_FORM_NAME_INPUT_WIDTH_PX +
              PW_FORM_NAME_LABEL_GAP_PX == PW_CONTENT_WIDTH_PX);
    CHECK(PW_FORM_NAME_VALUE_WIDTH_PX > 0u);
    CHECK(PW_FORM_MANUAL_LABEL_WIDTH_PX + PW_FORM_MANUAL_INPUT_WIDTH_PX +
              PW_FORM_MANUAL_LABEL_GAP_PX == PW_CONTENT_WIDTH_PX);
    CHECK(PW_FORM_MANUAL_VALUE_WIDTH_PX > 0u);
    CHECK(PW_FORM_MODE_GAP_PX > 0u);
    CHECK(PW_FORM_MODE_SEG_WIDTH_PX * 2u + PW_FORM_MODE_GAP_PX == PW_CONTENT_WIDTH_PX);
    CHECK(PW_FORM_MODE_SEG_WIDTH_PX < PW_CONTENT_WIDTH_PX);

    CHECK(PW_INLINE_ERROR_HEIGHT_PX == 11u);
    CHECK(PW_AUTH_HEIGHT_PX == PW_FIELD_ROW_HEIGHT_PX);
    CHECK(PW_AUTH_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_AUTH_WITH_ERROR_HEIGHT_PX == 40u);
    CHECK(PW_AUTH_WITH_ERROR_HEIGHT_PX ==
          PW_FIELD_ROW_HEIGHT_PX + PW_FIELD_ROW_GAP_PX +
              PW_INLINE_ERROR_HEIGHT_PX);
    CHECK(PW_AUTH_WITH_ERROR_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_INPUT_LOCAL_GAP_PX == 2u);
    CHECK(PW_INPUT_LOCAL_HEIGHT_PX == 57u);
    CHECK(PW_INPUT_LOCAL_HEIGHT_PX ==
          PW_NAME_CARD_HEIGHT_PX + PW_INPUT_LOCAL_GAP_PX +
              PW_FIELD_ROW_HEIGHT_PX + PW_INPUT_LOCAL_GAP_PX +
              PW_INLINE_ERROR_HEIGHT_PX);
    CHECK(PW_INPUT_LOCAL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_CONFIRM_HEIGHT_PX == 30u);
    CHECK(PW_CONFIRM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_CONFIRM_CARD_WIDTH_PX < PW_CONTENT_WIDTH_PX);
    CHECK(PW_MESSAGE_ROW_HEIGHT_PX == 30u);
    CHECK(PW_MESSAGE_ROW_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);
    CHECK(PW_MESSAGE_CARD_WIDTH_PX < PW_CONTENT_WIDTH_PX);
    CHECK(PW_NAME_CARD_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password layout tests passed\n");
    return 0;
}
