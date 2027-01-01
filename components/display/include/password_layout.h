/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure pixel-budget helpers for the graphical password screens.
 *
 * Font metrics (managed_components/lvgl__lvgl/src/font):
 *   lv_font_montserrat_8.line_height  = 10 px
 *   lv_font_montserrat_10.line_height = 11 px
 *   lv_font_montserrat_12.line_height = 15 px (not used by Password UI)
 *   lv_font_montserrat_14.line_height = 16 px (not used by Password UI)
 *
 * Typography per control (all text has vertical padding; no font line height
 * equals or exceeds its control height):
 *   header title       Montserrat 10, 11 px line in 15 px bar  -> 2 px pad
 *   header status/page Montserrat 8,  10 px line in 15 px bar  -> 2 px pad
 *   list label/cue     Montserrat 10, 11 px line in 16 px inner -> 2.5 px pad
 *   field label/value  Montserrat 10, 11 px line in 24 px row (22 px input)
 *   name/confirm/msg   Montserrat 10, 11 px line in cards (16/28 px inner)
 *   add form name      Montserrat 8,  10 px line in 16 px row (14 px input)
 *   add form mode      Montserrat 8,  10 px line in 14 px segment -> 2 px
 *                      unfocused; 1 px inside the 1 px focused border
 *   add form checkbox  Montserrat 8,  10 px line/marker in 13 px row -> 1+ px
 *   form Length value  Montserrat 10, 11 px line in 27 px compact box
 *   inline error       Montserrat 8,  10 px line in 14 px line -> 2 px pad
 *
 * The 284x76 panel has no footer: 1 px outer padding on each side, a compact
 * 15 px header (title left, contextual status/page right) and 59 px content:
 *   2 * 1 + 15 + 59 = 76 px.
 *
 * Content layouts (all <= 59 px):
 *   - list: 3 * 18 px row cards + 2 * 2 px gaps = 58 px
 *   - setup: 2 * 24 px field rows + 5 px gap = 53 px
 *   - single auth field: 24 px; with inline error 24 + 5 + 14 = 43 px
 *   - input local: 18 px name card + 1 + 24 px field + 1 + 14 px inline
 *     error = 58 px
 *   - add form: 16 px name + 1 + 14 px mode + 1 + 27 px options (2 * 13 px
 *     checkbox rows + 1 px gap) = 59 px
 *   - confirm / message cards: 30 px, centered
 */

#pragma once

#include "display_hardware_info.h"

#define PW_SCREEN_PAD_PX              1u
#define PW_HEADER_HEIGHT_PX           15u
#define PW_CONTENT_HEIGHT_PX \
    (LCD_HEIGHT - 2u * PW_SCREEN_PAD_PX - PW_HEADER_HEIGHT_PX)
#define PW_CONTENT_WIDTH_PX           (LCD_WIDTH - 2u * PW_SCREEN_PAD_PX)

/* Bundled LVGL Montserrat line heights (px). */
#define PW_FONT_8_LINE_HEIGHT_PX      10u
#define PW_FONT_10_LINE_HEIGHT_PX     11u

/* Minimum target vertical text padding inside a control (each side). */
#define PW_TEXT_TARGET_PAD_Y_PX       2u

/* Header: title left, contextual status/page cue right. */
#define PW_HEADER_PAD_X_PX            4u
#define PW_HEADER_GAP_PX              4u
#define PW_HEADER_TITLE_WIDTH_PX      120u
#define PW_HEADER_STATUS_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - 2u * PW_HEADER_PAD_X_PX - PW_HEADER_GAP_PX - \
     PW_HEADER_TITLE_WIDTH_PX)
#define PW_HEADER_TITLE_LINE_HEIGHT_PX PW_FONT_10_LINE_HEIGHT_PX
#define PW_HEADER_STATUS_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX

/* List/select row cards: full-width rounded cards with leading accent bar,
 * name label and right-side affordance. */
#define PW_LIST_VISIBLE_ITEMS         3u
#define PW_LIST_ROW_HEIGHT_PX         18u
#define PW_LIST_ROW_GAP_PX            2u
#define PW_LIST_PANEL_HEIGHT_PX \
    (PW_LIST_VISIBLE_ITEMS * PW_LIST_ROW_HEIGHT_PX + \
     (PW_LIST_VISIBLE_ITEMS - 1u) * PW_LIST_ROW_GAP_PX)
#define PW_LIST_ROW_PAD_X_PX          6u
#define PW_LIST_ROW_BORDER_PX         1u
#define PW_LIST_ROW_RADIUS_PX         4u
#define PW_LIST_ROW_INNER_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - 2u * PW_LIST_ROW_PAD_X_PX)
#define PW_LIST_ROW_INNER_HEIGHT_PX \
    (PW_LIST_ROW_HEIGHT_PX - 2u * PW_LIST_ROW_BORDER_PX)
#define PW_LIST_ROW_LINE_HEIGHT_PX    PW_FONT_10_LINE_HEIGHT_PX
#define PW_LIST_ROW_ACCENT_WIDTH_PX   3u
#define PW_LIST_ROW_ACCENT_HEIGHT_PX  11u
#define PW_LIST_ROW_CUE_WIDTH_PX      12u
#define PW_LIST_ROW_INNER_GAP_PX      4u
#define PW_LIST_LABEL_WIDTH_PX \
    (PW_LIST_ROW_INNER_WIDTH_PX - PW_LIST_ROW_ACCENT_WIDTH_PX - \
     PW_LIST_ROW_CUE_WIDTH_PX - 2u * PW_LIST_ROW_INNER_GAP_PX)

/* Field rows: transparent outer row with a muted label cell and a separate
 * inset input box (visible gap between them). */
#define PW_FIELD_ROW_HEIGHT_PX        24u
#define PW_FIELD_ROW_GAP_PX           5u
#define PW_INLINE_ERROR_HEIGHT_PX     14u
#define PW_INLINE_ERROR_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX
#define PW_INLINE_ERROR_PAD_Y_PX      PW_TEXT_TARGET_PAD_Y_PX
#define PW_SETUP_FIELDS_HEIGHT_PX \
    (2u * PW_FIELD_ROW_HEIGHT_PX + PW_FIELD_ROW_GAP_PX)
#define PW_FIELD_LINE_HEIGHT_PX       PW_FONT_10_LINE_HEIGHT_PX
#define PW_FIELD_LABEL_PAD_PX         4u
#define PW_FIELD_LABEL_GAP_PX         6u
#define PW_FIELD_BORDER_PX            1u
#define PW_FIELD_INPUT_PAD_PX         4u
#define PW_FIELD_LABEL_WIDTH_PX       108u
#define PW_FIELD_INPUT_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FIELD_LABEL_WIDTH_PX - PW_FIELD_LABEL_GAP_PX)
#define PW_FIELD_VALUE_WIDTH_PX \
    (PW_FIELD_INPUT_WIDTH_PX - 2u * (PW_FIELD_INPUT_PAD_PX + PW_FIELD_BORDER_PX))

/* Centered cards for selected name, delete confirmation and messages. */
#define PW_CARD_PAD_X_PX              6u
#define PW_CARD_BORDER_PX             1u
#define PW_CARD_INNER_GAP_PX          4u
#define PW_CARD_ACCENT_WIDTH_PX       3u
#define PW_CARD_ACCENT_HEIGHT_PX      11u
#define PW_CARD_LINE_HEIGHT_PX        PW_FONT_10_LINE_HEIGHT_PX
#define PW_NAME_CARD_WIDTH_PX         PW_CONTENT_WIDTH_PX
#define PW_NAME_CARD_HEIGHT_PX        18u
#define PW_CONFIRM_CARD_WIDTH_PX      (PW_CONTENT_WIDTH_PX - 2u * PW_CARD_PAD_X_PX)
#define PW_CONFIRM_CARD_HEIGHT_PX     30u
#define PW_MESSAGE_CARD_WIDTH_PX      (PW_CONTENT_WIDTH_PX - 2u * PW_CARD_PAD_X_PX)
#define PW_MESSAGE_CARD_HEIGHT_PX     30u
#define PW_CONFIRM_HEIGHT_PX          PW_CONFIRM_CARD_HEIGHT_PX
#define PW_MESSAGE_ROW_HEIGHT_PX      PW_MESSAGE_CARD_HEIGHT_PX
#define PW_CARD_LABEL_WIDTH_PX(width) \
    ((width) - 2u * PW_CARD_PAD_X_PX - PW_CARD_ACCENT_WIDTH_PX - \
     PW_CARD_INNER_GAP_PX)
#define PW_INPUT_LOCAL_GAP_PX         1u
#define PW_INPUT_LOCAL_HEIGHT_PX \
    (PW_NAME_CARD_HEIGHT_PX + PW_INPUT_LOCAL_GAP_PX + \
     PW_FIELD_ROW_HEIGHT_PX + PW_INPUT_LOCAL_GAP_PX + \
     PW_INLINE_ERROR_HEIGHT_PX)

/* Add form: name row, balanced Generate/Manual segmented control and a 2x2
 * checkbox grid (or the single manual-password field). No action row. */
#define PW_FORM_ROW_GAP_PX            1u
#define PW_FORM_NAME_ROW_HEIGHT_PX    16u
#define PW_FORM_NAME_LINE_HEIGHT_PX   PW_FONT_8_LINE_HEIGHT_PX
#define PW_FORM_NAME_LABEL_WIDTH_PX   68u
#define PW_FORM_NAME_LABEL_GAP_PX     6u
#define PW_FORM_NAME_INPUT_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FORM_NAME_LABEL_WIDTH_PX - \
     PW_FORM_NAME_LABEL_GAP_PX)
#define PW_FORM_NAME_VALUE_WIDTH_PX \
    (PW_FORM_NAME_INPUT_WIDTH_PX - 2u * (PW_FIELD_INPUT_PAD_PX + PW_FIELD_BORDER_PX))
#define PW_FORM_MODE_ROW_HEIGHT_PX    14u
#define PW_FORM_MODE_LINE_HEIGHT_PX   PW_FONT_8_LINE_HEIGHT_PX
#define PW_FORM_MODE_GAP_PX           4u
#define PW_FORM_MODE_SEG_WIDTH_PX \
    ((PW_CONTENT_WIDTH_PX - PW_FORM_MODE_GAP_PX) / 2u)
#define PW_FORM_MODE_SEG_HEIGHT_PX    PW_FORM_MODE_ROW_HEIGHT_PX
#define PW_FORM_MODE_FOCUS_BORDER_PX  1u
#define PW_FORM_MODE_FOCUS_CONTENT_HEIGHT_PX \
    (PW_FORM_MODE_SEG_HEIGHT_PX - 2u * PW_FORM_MODE_FOCUS_BORDER_PX)
#define PW_FORM_MODE_FOCUS_PAD_Y_PX \
    ((PW_FORM_MODE_FOCUS_CONTENT_HEIGHT_PX - \
      PW_FORM_MODE_LINE_HEIGHT_PX) / 2u)
#define PW_FORM_CHECKBOX_HEIGHT_PX    13u
#define PW_FORM_CHECKBOX_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX
#define PW_FORM_CHECKBOX_PAD_ALL_PX   1u
#define PW_FORM_CHECKBOX_INDICATOR_SIZE_PX PW_FORM_CHECKBOX_LINE_HEIGHT_PX
#define PW_FORM_CHECKBOX_ROW_GAP_PX   1u
#define PW_FORM_OPTIONS_HEIGHT_PX \
    (2u * PW_FORM_CHECKBOX_HEIGHT_PX + PW_FORM_CHECKBOX_ROW_GAP_PX)
#define PW_FORM_HEIGHT_PX \
    (PW_FORM_NAME_ROW_HEIGHT_PX + PW_FORM_ROW_GAP_PX + \
     PW_FORM_MODE_ROW_HEIGHT_PX + PW_FORM_ROW_GAP_PX + \
     PW_FORM_OPTIONS_HEIGHT_PX)
#define PW_FORM_CHARSET_WIDTH_PX      150u
#define PW_FORM_OPTIONS_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FORM_CHARSET_WIDTH_PX)
#define PW_FORM_CHECKBOX_WIDTH_PX     (PW_FORM_CHARSET_WIDTH_PX / 2u)
#define PW_FORM_LENGTH_LINE_HEIGHT_PX PW_FONT_10_LINE_HEIGHT_PX
#define PW_FORM_MANUAL_LABEL_WIDTH_PX 80u
#define PW_FORM_MANUAL_LABEL_GAP_PX   6u
#define PW_FORM_MANUAL_ROW_HEIGHT_PX  PW_FORM_OPTIONS_HEIGHT_PX
#define PW_FORM_MANUAL_INPUT_WIDTH_PX \
    (PW_CONTENT_WIDTH_PX - PW_FORM_MANUAL_LABEL_WIDTH_PX - \
     PW_FORM_MANUAL_LABEL_GAP_PX)
#define PW_FORM_MANUAL_VALUE_WIDTH_PX \
    (PW_FORM_MANUAL_INPUT_WIDTH_PX - 2u * (PW_FIELD_INPUT_PAD_PX + PW_FIELD_BORDER_PX))
#define PW_AUTH_HEIGHT_PX             PW_FIELD_ROW_HEIGHT_PX
#define PW_AUTH_WITH_ERROR_HEIGHT_PX \
    (PW_FIELD_ROW_HEIGHT_PX + PW_FIELD_ROW_GAP_PX + PW_INLINE_ERROR_HEIGHT_PX)

_Static_assert(2u * PW_SCREEN_PAD_PX + PW_HEADER_HEIGHT_PX +
                   PW_CONTENT_HEIGHT_PX == LCD_HEIGHT,
               "Password header/content must fill the LCD height without a footer");
_Static_assert(PW_CONTENT_HEIGHT_PX == 59u,
               "Password content height must use the reclaimed footer space");
_Static_assert(PW_HEADER_HEIGHT_PX >=
                   PW_HEADER_TITLE_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Header title must have vertical padding inside the header");
_Static_assert(PW_HEADER_HEIGHT_PX >=
                   PW_HEADER_STATUS_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Header status/page cue must have vertical padding inside the header");
_Static_assert(PW_LIST_ROW_INNER_HEIGHT_PX >=
                   PW_LIST_ROW_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "List row name/cue must have vertical padding inside the row border");
_Static_assert(PW_FIELD_ROW_HEIGHT_PX >=
                   PW_FIELD_LINE_HEIGHT_PX + 2u * PW_FIELD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Field input text must have vertical padding inside its border");
_Static_assert(PW_FIELD_ROW_HEIGHT_PX >=
                   PW_FIELD_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Field label cell text must have vertical padding inside the row");
_Static_assert(PW_NAME_CARD_HEIGHT_PX >=
                   PW_CARD_LINE_HEIGHT_PX + 2u * PW_CARD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Name card text must have vertical padding inside the card border");
_Static_assert(PW_CONFIRM_CARD_HEIGHT_PX >=
                   PW_CARD_LINE_HEIGHT_PX + 2u * PW_CARD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Confirmation card text must have vertical padding inside the card border");
_Static_assert(PW_MESSAGE_CARD_HEIGHT_PX >=
                   PW_CARD_LINE_HEIGHT_PX + 2u * PW_CARD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Message card text must have vertical padding inside the card border");
_Static_assert(PW_INLINE_ERROR_HEIGHT_PX >=
                   PW_INLINE_ERROR_LINE_HEIGHT_PX +
                       2u * PW_INLINE_ERROR_PAD_Y_PX,
               "Inline error line must have vertical padding for its font");
_Static_assert(PW_FORM_NAME_ROW_HEIGHT_PX >=
                   PW_FORM_NAME_LINE_HEIGHT_PX + 2u * PW_FIELD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Add form name input text must have vertical padding inside its border");
_Static_assert(PW_FORM_NAME_ROW_HEIGHT_PX >=
                   PW_FORM_NAME_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Add form name label cell must have vertical padding");
_Static_assert(PW_FORM_MODE_ROW_HEIGHT_PX >=
                   PW_FORM_MODE_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Mode segment labels must have vertical padding inside the segment");
_Static_assert(PW_FORM_MODE_SEG_HEIGHT_PX -
                       2u * PW_FORM_MODE_FOCUS_BORDER_PX >=
                   PW_FONT_8_LINE_HEIGHT_PX + 2u,
               "Mode segment focused border must leave padding inside the segment");
_Static_assert(PW_FORM_MODE_FOCUS_PAD_Y_PX >= 1u,
               "Mode segment focused content must keep at least 1 px each side");
_Static_assert(PW_FORM_CHECKBOX_HEIGHT_PX >=
                   PW_FORM_CHECKBOX_LINE_HEIGHT_PX +
                       2u * PW_FORM_CHECKBOX_PAD_ALL_PX + 1u,
               "Checkbox row label and indicator must fit with vertical breathing room");
_Static_assert(PW_FORM_CHECKBOX_HEIGHT_PX >=
                   PW_FORM_CHECKBOX_INDICATOR_SIZE_PX +
                       2u * PW_FORM_CHECKBOX_PAD_ALL_PX + 1u,
               "Checkbox indicator must not exceed the row height");
_Static_assert(PW_FORM_OPTIONS_HEIGHT_PX >=
                   PW_FORM_LENGTH_LINE_HEIGHT_PX + 2u * PW_FIELD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Length control text must have vertical padding inside its box");
_Static_assert(PW_FORM_MANUAL_ROW_HEIGHT_PX >=
                   PW_FIELD_LINE_HEIGHT_PX + 2u * PW_FIELD_BORDER_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "Manual password field text must have vertical padding inside its box");
_Static_assert(PW_LIST_PANEL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Password list row cards must fit the content area");
_Static_assert(PW_SETUP_FIELDS_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Both local-password field rows must fit on one content screen");
_Static_assert(PW_FORM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Combined Add Password form must fit the content area");
_Static_assert(PW_INPUT_LOCAL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Selected name card, local password field and inline error must fit");
_Static_assert(PW_CONFIRM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Delete confirmation card must fit");
_Static_assert(PW_AUTH_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Unlock field must fit without action buttons");
_Static_assert(PW_AUTH_WITH_ERROR_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Unlock field plus inline error must fit without action buttons");
_Static_assert(PW_MESSAGE_ROW_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Message card must fit the content area");
_Static_assert(PW_FORM_CHARSET_WIDTH_PX + PW_FORM_OPTIONS_WIDTH_PX ==
                   PW_CONTENT_WIDTH_PX,
               "Add Password columns must fill the content width");
_Static_assert(PW_FIELD_LABEL_GAP_PX >= 4u,
               "Label and input must be visibly separated");
