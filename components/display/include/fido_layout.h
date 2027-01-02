/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Security-key LCD layout metrics for the 284x76 panel. Reuses the Password
 * screen 15 px header + 59 px content layout and Montserrat 8/10 line
 * heights; no permanent footer is used.
 */

#pragma once

#include "display_hardware_info.h"
#include "password_layout.h"
#include "fido_ui.h"

#define FIDO_SCREEN_PAD_PX PW_SCREEN_PAD_PX
#define FIDO_HEADER_HEIGHT_PX PW_HEADER_HEIGHT_PX
#define FIDO_CONTENT_HEIGHT_PX PW_CONTENT_HEIGHT_PX
#define FIDO_CONTENT_WIDTH_PX PW_CONTENT_WIDTH_PX
#define FIDO_FONT_8_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX
#define FIDO_FONT_10_LINE_HEIGHT_PX PW_FONT_10_LINE_HEIGHT_PX
#define FIDO_LINE_GAP_PX 1u

/* Status / Enable / PIN screens: at most 4 condensed 10 px lines. */
#define FIDO_SCREEN_LINE_COUNT 4u
#define FIDO_SCREEN_LINE_HEIGHT_PX FIDO_FONT_8_LINE_HEIGHT_PX
#define FIDO_SCREEN_LINES_HEIGHT_PX \
    (FIDO_SCREEN_LINE_COUNT * FIDO_SCREEN_LINE_HEIGHT_PX + \
     (FIDO_SCREEN_LINE_COUNT - 1u) * FIDO_LINE_GAP_PX)

/* Reset confirmation: 30 px card + warning line + key hint line. */
#define FIDO_RESET_CARD_WIDTH_PX (FIDO_CONTENT_WIDTH_PX - 2u * PW_CARD_PAD_X_PX)
#define FIDO_RESET_CARD_HEIGHT_PX PW_CONFIRM_CARD_HEIGHT_PX
#define FIDO_RESET_WARNING_HEIGHT_PX FIDO_FONT_8_LINE_HEIGHT_PX
#define FIDO_RESET_HINT_HEIGHT_PX FIDO_FONT_8_LINE_HEIGHT_PX
#define FIDO_RESET_CONTENT_HEIGHT_PX \
    (FIDO_RESET_CARD_HEIGHT_PX + 2u * FIDO_LINE_GAP_PX + \
     FIDO_RESET_WARNING_HEIGHT_PX + FIDO_RESET_HINT_HEIGHT_PX)

/* Prompt: full-screen overlay with a 2 px focus border and 1 px inner
 * padding, so the usable box is 278x70 inside the 284x76 panel. The header
 * and content children must fit that inner box exactly. */
#define FIDO_PROMPT_CARD_BORDER_PX 2u
#define FIDO_PROMPT_PAD_PX FIDO_SCREEN_PAD_PX
#define FIDO_PROMPT_WIDTH_PX \
    (LCD_WIDTH - 2u * (FIDO_PROMPT_CARD_BORDER_PX + FIDO_PROMPT_PAD_PX))
#define FIDO_PROMPT_HEIGHT_PX \
    (LCD_HEIGHT - 2u * (FIDO_PROMPT_CARD_BORDER_PX + FIDO_PROMPT_PAD_PX))
#define FIDO_PROMPT_HEADER_HEIGHT_PX FIDO_HEADER_HEIGHT_PX
#define FIDO_PROMPT_CONTENT_HEIGHT_PX \
    (FIDO_PROMPT_HEIGHT_PX - FIDO_PROMPT_HEADER_HEIGHT_PX)

/* Prompt: app identity line + action hint line + outcome feedback line. */
#define FIDO_PROMPT_APP_HEIGHT_PX FIDO_FONT_10_LINE_HEIGHT_PX
#define FIDO_PROMPT_HINT_HEIGHT_PX FIDO_FONT_8_LINE_HEIGHT_PX
#define FIDO_PROMPT_FEEDBACK_HEIGHT_PX FIDO_FONT_8_LINE_HEIGHT_PX
#define FIDO_PROMPT_LINES_HEIGHT_PX \
    (FIDO_PROMPT_APP_HEIGHT_PX + 2u * FIDO_LINE_GAP_PX + \
     FIDO_PROMPT_HINT_HEIGHT_PX + 2u * FIDO_LINE_GAP_PX + \
     FIDO_PROMPT_FEEDBACK_HEIGHT_PX)

_Static_assert(2u * FIDO_SCREEN_PAD_PX + FIDO_HEADER_HEIGHT_PX +
                   FIDO_CONTENT_HEIGHT_PX == LCD_HEIGHT,
               "FIDO header/content must fill the 76 px LCD height without a footer");
_Static_assert(FIDO_CONTENT_HEIGHT_PX == 59u,
               "FIDO content height must match the Password layout budget");
_Static_assert(FIDO_HEADER_HEIGHT_PX >=
                   FIDO_FONT_10_LINE_HEIGHT_PX +
                       2u * PW_TEXT_TARGET_PAD_Y_PX,
               "FIDO header title must fit with vertical padding");
_Static_assert(FIDO_SCREEN_LINES_HEIGHT_PX <= FIDO_CONTENT_HEIGHT_PX,
               "FIDO status/toggle/PIN lines must fit the content area");
_Static_assert(FIDO_RESET_CONTENT_HEIGHT_PX <= FIDO_CONTENT_HEIGHT_PX,
               "Reset confirmation card, warning and hint must fit the content area");
_Static_assert(FIDO_PROMPT_WIDTH_PX ==
                   LCD_WIDTH - 2u * (FIDO_PROMPT_CARD_BORDER_PX +
                                     FIDO_PROMPT_PAD_PX),
               "Prompt inner width must reserve its border and padding");
_Static_assert(FIDO_PROMPT_HEIGHT_PX ==
                   LCD_HEIGHT - 2u * (FIDO_PROMPT_CARD_BORDER_PX +
                                      FIDO_PROMPT_PAD_PX),
               "Prompt inner height must reserve its border and padding");
_Static_assert(FIDO_PROMPT_HEADER_HEIGHT_PX +
                   FIDO_PROMPT_CONTENT_HEIGHT_PX == FIDO_PROMPT_HEIGHT_PX,
               "Prompt header and content must fit inside the bordered inner box");
_Static_assert(PW_HEADER_TITLE_WIDTH_PX + PW_HEADER_PAD_X_PX +
                   PW_HEADER_STATUS_WIDTH_PX <= FIDO_PROMPT_WIDTH_PX,
               "Prompt header title and status must fit inside the bordered inner box");
_Static_assert(FIDO_PROMPT_LINES_HEIGHT_PX <= FIDO_PROMPT_CONTENT_HEIGHT_PX,
               "Prompt app line, action hint and feedback must fit the content area");
_Static_assert(FIDO_PROMPT_LINES_HEIGHT_PX <= FIDO_CONTENT_HEIGHT_PX,
               "Prompt app line, action hint and feedback must fit the panel content area");
_Static_assert(FIDO_PROMPT_APP_HEIGHT_PX >=
                   FIDO_FONT_10_LINE_HEIGHT_PX,
               "Prompt app identity line height must fit Montserrat 10");
_Static_assert(FIDO_PROMPT_HINT_HEIGHT_PX >=
                   FIDO_FONT_8_LINE_HEIGHT_PX,
               "Prompt action hint line height must fit Montserrat 8");
_Static_assert(FIDO_PROMPT_FEEDBACK_HEIGHT_PX >=
                   FIDO_FONT_8_LINE_HEIGHT_PX,
               "Prompt outcome feedback line height must fit Montserrat 8");
_Static_assert(FIDO_UI_APP_LINE_MAX_LEN <=
                   (FIDO_PROMPT_WIDTH_PX / 6u),
               "Prompt app identity line must fit horizontally in the bordered inner box");
