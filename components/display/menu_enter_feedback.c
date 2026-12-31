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

#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "display_hardware_info.h"
#include "keyboard_gui_internal.h"
#include "menu_enter_feedback.h"

static lv_obj_t *s_overlay;
static lv_timer_t *s_timer;
static uint32_t s_start_tick;
static bool s_active;

static lv_opa_t menu_enter_feedback_opacity(uint32_t elapsed_ms)
{
    if (elapsed_ms <= MENU_ENTER_FEEDBACK_HOLD_MS) {
        return LV_OPA_COVER;
    }
    uint32_t fade_ms = elapsed_ms - MENU_ENTER_FEEDBACK_HOLD_MS;
    if (fade_ms >= MENU_ENTER_FEEDBACK_FADE_MS) {
        return LV_OPA_TRANSP;
    }
    uint32_t remaining = MENU_ENTER_FEEDBACK_FADE_MS - fade_ms;
    return (lv_opa_t)(((uint32_t)LV_OPA_COVER * remaining) /
                      MENU_ENTER_FEEDBACK_FADE_MS);
}

static void menu_enter_feedback_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_active || !s_overlay) {
        if (s_timer) {
            lv_timer_pause(s_timer);
        }
        return;
    }

    uint32_t elapsed_ms = (uint32_t)(lv_tick_get() - s_start_tick);
    if (elapsed_ms >= MENU_ENTER_FEEDBACK_DURATION_MS) {
        menu_enter_feedback_cancel();
        return;
    }

    lv_obj_set_style_border_opa(s_overlay,
                                menu_enter_feedback_opacity(elapsed_ms), 0);
}

static void menu_enter_feedback_ensure_objects(void)
{
    if (!s_overlay) {
        lv_obj_t *top = lv_layer_top();
        if (top) {
            lv_obj_t *overlay = lv_obj_create(top);
            if (overlay) {
                lv_obj_set_pos(overlay, 0, 0);
                lv_obj_set_size(overlay, LCD_WIDTH, LCD_HEIGHT);
                lv_obj_set_style_bg_opa(overlay, LV_OPA_TRANSP, 0);
                lv_obj_set_style_border_width(
                    overlay, MENU_ENTER_FEEDBACK_BORDER_WIDTH_PX, 0);
                lv_obj_set_style_border_color(
                    overlay, lv_color_hex(MENU_ENTER_FEEDBACK_COLOR_HEX), 0);
                lv_obj_set_style_border_opa(overlay, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(overlay, 0, 0);
                lv_obj_set_style_pad_all(overlay, 0, 0);
                lv_obj_remove_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_remove_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
                s_overlay = overlay;
            }
        }
    }

    if (!s_timer) {
        s_timer = lv_timer_create(menu_enter_feedback_timer_cb,
                                  MENU_ENTER_FEEDBACK_TIMER_PERIOD_MS, NULL);
        if (s_timer) {
            lv_timer_pause(s_timer);
        }
    }
}

void menu_enter_feedback_trigger(void)
{
    if (keyboard_gui_begin_transient_refresh() != ESP_OK) {
        s_active = false;
        if (s_timer) {
            lv_timer_pause(s_timer);
        }
        if (s_overlay) {
            lv_obj_set_style_border_opa(s_overlay, LV_OPA_COVER, 0);
            lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        }
        /* If a previous pulse's fast cadence was restored by rollback, end
         * it now so a rejected retrigger does not leave fast refresh running. */
        keyboard_gui_end_transient_refresh();
        return;
    }

    menu_enter_feedback_ensure_objects();
    if (!s_overlay || !s_timer) {
        keyboard_gui_end_transient_refresh();
        return;
    }

    s_active = true;
    s_start_tick = lv_tick_get();
    lv_obj_set_style_border_opa(s_overlay, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_timer_reset(s_timer);
    lv_timer_resume(s_timer);
    lv_obj_invalidate(s_overlay);
}

void menu_enter_feedback_cancel(void)
{
    s_active = false;
    if (s_timer) {
        lv_timer_pause(s_timer);
    }
    if (s_overlay) {
        lv_obj_set_style_border_opa(s_overlay, LV_OPA_COVER, 0);
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    keyboard_gui_end_transient_refresh();
}

bool menu_enter_feedback_is_active(void)
{
    return s_active;
}

void menu_enter_feedback_reset(void)
{
    menu_enter_feedback_cancel();
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_overlay) {
        lv_obj_delete(s_overlay);
        s_overlay = NULL;
    }
    s_start_tick = 0;
}
