/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure pixel-budget helpers for the graphical password screens.
 *
 * Font metrics (managed_components/lvgl__lvgl/src/font):
 *   lv_font_montserrat_12.line_height = 15 px (header)
 *   lv_font_montserrat_10.line_height = 11 px (rows/footer)
 *
 * For the 284x76 panel with 1 px outer padding and no flex row gap:
 *   padding 2 + header 15 + content 48 + footer 11 = 76 px.
 *
 * Content rows:
 *   - list: 3 rows * 15 px + 2 * 1 px gaps = 47 px <= 48 px
 *   - setup: two 20 px masked field cards + 2 px gap = 42 px <= 48 px
 *   - add form: name 12 px + mode 14 px + options 22 px (2 x 11 px
 *     checkbox rows with zero indicator padding) = 48 px
 *   - confirm: prompt 16 px + gap 2 px + buttons 18 px = 36 px <= 48 px
 */

#pragma once

#include "display_hardware_info.h"

#define PW_SCREEN_PAD_PX              1u
#define PW_HEADER_HEIGHT_PX           15u
#define PW_FOOTER_HEIGHT_PX           11u
#define PW_CONTENT_HEIGHT_PX \
    (LCD_HEIGHT - 2u * PW_SCREEN_PAD_PX - PW_HEADER_HEIGHT_PX - PW_FOOTER_HEIGHT_PX)
#define PW_CONTENT_WIDTH_PX           (LCD_WIDTH - 2u * PW_SCREEN_PAD_PX)

#define PW_LIST_VISIBLE_ITEMS         3u
#define PW_LIST_ROW_HEIGHT_PX         15u
#define PW_LIST_ROW_GAP_PX            1u
#define PW_LIST_PANEL_HEIGHT_PX \
    (PW_LIST_VISIBLE_ITEMS * PW_LIST_ROW_HEIGHT_PX + \
     (PW_LIST_VISIBLE_ITEMS - 1u) * PW_LIST_ROW_GAP_PX)
#define PW_LIST_ROW_PAD_PX            1u
#define PW_LIST_ROW_BORDER_PX         1u
#define PW_LIST_LABEL_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - 2u * (PW_LIST_ROW_PAD_PX + PW_LIST_ROW_BORDER_PX))

#define PW_FIELD_ROW_HEIGHT_PX        20u
#define PW_FIELD_ROW_GAP_PX           2u
#define PW_SETUP_FIELDS_HEIGHT_PX \
    (2u * PW_FIELD_ROW_HEIGHT_PX + PW_FIELD_ROW_GAP_PX)
#define PW_FIELD_ROW_PAD_PX           2u
#define PW_FIELD_ROW_BORDER_PX        1u
#define PW_FIELD_INNER_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - 2u * (PW_FIELD_ROW_PAD_PX + PW_FIELD_ROW_BORDER_PX))
#define PW_FIELD_LABEL_WIDTH_PX       105u
#define PW_FIELD_VALUE_WIDTH_PX \
    (PW_FIELD_INNER_WIDTH_PX - PW_FIELD_LABEL_WIDTH_PX)

#define PW_NAME_CARD_HEIGHT_PX        16u
#define PW_MESSAGE_ROW_HEIGHT_PX      20u
#define PW_CONFIRM_PROMPT_HEIGHT_PX   16u
#define PW_CONFIRM_BUTTON_HEIGHT_PX   18u
#define PW_CONFIRM_HEIGHT_PX \
    (PW_CONFIRM_PROMPT_HEIGHT_PX + PW_FIELD_ROW_GAP_PX + PW_CONFIRM_BUTTON_HEIGHT_PX)
#define PW_INPUT_LOCAL_HEIGHT_PX \
    (PW_NAME_CARD_HEIGHT_PX + PW_FIELD_ROW_GAP_PX + PW_FIELD_ROW_HEIGHT_PX)

#define PW_FORM_NAME_ROW_HEIGHT_PX    12u
#define PW_FORM_NAME_LABEL_WIDTH_PX   34u
#define PW_FORM_NAME_VALUE_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FORM_NAME_LABEL_WIDTH_PX)
#define PW_FORM_MODE_ROW_HEIGHT_PX    14u
#define PW_FORM_CHECKBOX_HEIGHT_PX    11u
#define PW_FORM_OPTIONS_HEIGHT_PX     (2u * PW_FORM_CHECKBOX_HEIGHT_PX)
#define PW_FORM_HEIGHT_PX \
    (PW_FORM_NAME_ROW_HEIGHT_PX + PW_FORM_MODE_ROW_HEIGHT_PX + \
     PW_FORM_OPTIONS_HEIGHT_PX)
#define PW_FORM_CHARSET_WIDTH_PX      150u
#define PW_FORM_OPTIONS_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FORM_CHARSET_WIDTH_PX)
#define PW_FORM_CHECKBOX_WIDTH_PX     (PW_FORM_CHARSET_WIDTH_PX / 2u)
#define PW_FORM_MANUAL_LABEL_WIDTH_PX 70u
#define PW_FORM_MANUAL_VALUE_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FORM_MANUAL_LABEL_WIDTH_PX)
#define PW_AUTH_HEIGHT_PX \
    (PW_FIELD_ROW_HEIGHT_PX + PW_FIELD_ROW_GAP_PX + PW_CONFIRM_BUTTON_HEIGHT_PX)
