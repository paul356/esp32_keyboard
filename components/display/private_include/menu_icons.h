/*
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef MENU_ICONS_H
#define MENU_ICONS_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// External declarations for all menu icons
// Note: The actual icon variables will be declared with underscores instead of hyphens
extern const lv_image_dsc_t keyboard_icon;
extern const lv_image_dsc_t bluetooth_icon;
extern const lv_image_dsc_t wifi_icon;
extern const lv_image_dsc_t led_icon;
extern const lv_image_dsc_t advanced_icon;
extern const lv_image_dsc_t info_icon;

// Games menu icon
extern const lv_image_dsc_t games_icon;
extern const lv_image_dsc_t snake_icon;

// New submenu icons
extern const lv_image_dsc_t switch_icon;
extern const lv_image_dsc_t bluetooth_pc_pair;
extern const lv_image_dsc_t bluetooth_target;
extern const lv_image_dsc_t keyboard_lock_icon;
extern const lv_image_dsc_t keyboard_logging_icon;
extern const lv_image_dsc_t led_pattern_icon;
extern const lv_image_dsc_t wifi_setting_icon;
extern const lv_image_dsc_t keyboard_meter_icon;
extern const lv_image_dsc_t keyboard_meter_reset_icon;
extern const lv_image_dsc_t keyboard_reset_meter_banner;

// Status icons for keyboard info GUI
extern const lv_image_dsc_t wifi_on;
extern const lv_image_dsc_t wifi_off;
extern const lv_image_dsc_t bluetooth_on;
extern const lv_image_dsc_t bluetooth_off;
extern const lv_image_dsc_t plug_on;
extern const lv_image_dsc_t battery_charge;
extern const lv_image_dsc_t battery_normal;
extern const lv_image_dsc_t upper_case_letter;
extern const lv_image_dsc_t lower_case_letter;

// Password menu icons (custom matte palette-block tile pictograms, see icons/ICON_STORAGE.md)
extern const lv_image_dsc_t password_icon;
extern const lv_image_dsc_t password_add_icon;
extern const lv_image_dsc_t password_list_icon;
extern const lv_image_dsc_t password_input_icon;
extern const lv_image_dsc_t password_delete_icon;

#ifdef __cplusplus
}
#endif

#endif // MENU_ICONS_H
