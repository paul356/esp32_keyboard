/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure pixel-budget helpers for the password list screen.
 *
 * Font metrics (managed_components/lvgl__lvgl/src/font):
 *   lv_font_montserrat_12.line_height = 15 px (title)
 *   lv_font_montserrat_10.line_height = 11 px (rows/footer)
 * Container padding is 4 px on every side and flex row gap is 0.
 * For the 284x76 panel with one footer line:
 *   outer padding 8 + title 15 + rows*11 + footer 11 <= 76
 *   -> rows <= (76 - 8 - 15 - 11) / 11 = 3.
 */

#pragma once

#include "display_hardware_info.h"

#define PW_LIST_TITLE_LINE_PX       15u
#define PW_LIST_ROW_LINE_PX         11u
#define PW_LIST_CONTAINER_PAD_PX    4u
#define PW_LIST_FOOTER_LINES        1u

#define PW_LIST_REQUIRED_HEIGHT(rows) \
    (2u * PW_LIST_CONTAINER_PAD_PX + PW_LIST_TITLE_LINE_PX + \
     ((rows) + PW_LIST_FOOTER_LINES) * PW_LIST_ROW_LINE_PX)

#define PW_LIST_MAX_ROWS_FOR(panel_height) \
    (((panel_height) > (2u * PW_LIST_CONTAINER_PAD_PX + PW_LIST_TITLE_LINE_PX + \
                        PW_LIST_FOOTER_LINES * PW_LIST_ROW_LINE_PX)) \
         ? (((panel_height) - (2u * PW_LIST_CONTAINER_PAD_PX + PW_LIST_TITLE_LINE_PX + \
                               PW_LIST_FOOTER_LINES * PW_LIST_ROW_LINE_PX)) / PW_LIST_ROW_LINE_PX) \
         : 0u)

#define PW_LIST_VISIBLE_ITEMS PW_LIST_MAX_ROWS_FOR(LCD_HEIGHT)

/* Add Password setup screen: title plus up to four body lines (2x2 charset
 * grid, action line and status/hint line) fit the 284x76 panel. */
#define PW_CHOOSE_BODY_LINES        4u
#define PW_CHOOSE_BODY_MAX_LINES \
    (((LCD_HEIGHT) > (2u * PW_LIST_CONTAINER_PAD_PX + PW_LIST_TITLE_LINE_PX)) \
         ? (((LCD_HEIGHT) - 2u * PW_LIST_CONTAINER_PAD_PX - PW_LIST_TITLE_LINE_PX) / \
            PW_LIST_ROW_LINE_PX) \
         : 0u)
#define PW_CHOOSE_REQUIRED_HEIGHT(lines) \
    (2u * PW_LIST_CONTAINER_PAD_PX + PW_LIST_TITLE_LINE_PX + \
     (lines) * PW_LIST_ROW_LINE_PX)
