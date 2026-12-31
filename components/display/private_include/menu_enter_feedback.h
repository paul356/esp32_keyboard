/*
 *  This program is a keyboard firmware for ESP family boards inspired by
 *  MK32 and qmk_firmware.
 *
 *  Copyright (C) 2024 panhao356@gmail.com
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <stdbool.h>

/* Full-screen Enter-confirm border pulse timing and style. */
#define MENU_ENTER_FEEDBACK_BORDER_WIDTH_PX 2
#define MENU_ENTER_FEEDBACK_COLOR_HEX 0x00AAFFu
#define MENU_ENTER_FEEDBACK_HOLD_MS 40u
#define MENU_ENTER_FEEDBACK_FADE_MS 110u
#define MENU_ENTER_FEEDBACK_DURATION_MS \
    (MENU_ENTER_FEEDBACK_HOLD_MS + MENU_ENTER_FEEDBACK_FADE_MS)
#define MENU_ENTER_FEEDBACK_TIMER_PERIOD_MS 10u

/**
 * @brief Start (or restart) the shared Enter-confirm perimeter pulse.
 *
 * Called only from the common menu Enter path after an accepted action or
 * navigation. Reuses one static overlay object and one static LVGL timer.
 */
void menu_enter_feedback_trigger(void);

/**
 * @brief Cancel an active pulse and hide the overlay (navigation/timeout).
 */
void menu_enter_feedback_cancel(void);

/**
 * @brief True while the pulse/fade animation is active.
 */
bool menu_enter_feedback_is_active(void);

/**
 * @brief Delete the static overlay/timer and clear state.
 *
 * Used by menu_state_init() and host tests when the display object model is
 * reset; normal menu operation only cancels/hides the overlay for reuse.
 */
void menu_enter_feedback_reset(void);
