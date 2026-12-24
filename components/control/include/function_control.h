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

#ifndef __FUNCTION_CONTROL_H__
#define __FUNCTION_CONTROL_H__

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi.h"
#include "led_ctrl.h"
#include "esp_gap_ble_api.h"

typedef enum _target_conn_e {
    TARGET_USB,
    TARGET_BLE,
    TARGET_BROADCAST,
    TARGET_BUTT
} target_conn_e;

esp_err_t update_wifi_switch(bool flag);
esp_err_t update_wifi_mode(wifi_mode_t mode, const char* ssid, const char* passwd);
bool is_wifi_enabled(void);
wifi_mode_t get_wifi_mode(void);
const char* get_wifi_ssid(void);
const char* get_wifi_passwd(void);

const char* wifi_mode_to_str(wifi_mode_t mode);
wifi_mode_t str_to_wifi_mode(const char* str);

esp_err_t update_ble_state_async(bool enabled, const char* name);
bool is_ble_enabled(void);
const char* get_ble_name(void);

esp_err_t update_usb_state(bool enabled);
bool is_usb_enabled(void);

esp_err_t update_led_switch(bool flag);
esp_err_t update_led_pattern(led_pattern_type_e pattern, uint32_t param1, uint32_t param2);
bool is_led_enabled(void);
led_pattern_type_e get_led_pattern(void);

esp_err_t update_report_target(target_conn_e target, const uint8_t* irk, uint32_t irk_len);
esp_err_t update_ble_report_target_conn(uint16_t conn_id, const uint8_t* irk, uint32_t irk_len);
esp_err_t toggle_ble_broadcast_mode(bool* enabled);
target_conn_e get_report_target(void);
const char* get_ble_irk(void);

esp_err_t restore_saved_state(void);

#endif
