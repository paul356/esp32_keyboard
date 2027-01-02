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

#include <string.h>
#include <esp_log.h>
#include "function_key.h"
#include "quantum.h"
#include "wifi_intf.h"
#include "hid_desc.h"
#include "function_control.h"
#include "ble_events.h"

#define TAG "FunctionKey"

static char ip_str[20];
static function_key_password_picker_fn s_password_picker_fn = NULL;
static function_key_suppression_fn s_suppression_fn = NULL;

void function_key_set_password_picker_callback(function_key_password_picker_fn fn)
{
    s_password_picker_fn = fn;
}

void function_key_set_suppression_callback(function_key_suppression_fn fn)
{
    s_suppression_fn = fn;
}

const int title_length = 20;
const int value_length = 20;
static void print_hori_line(void)
{
    SEND_STRING("+");
    for (int i = 0; i < title_length; i++) {
        SEND_STRING("-");
    }
    SEND_STRING("+");
    for (int i = 0; i < value_length; i++) {
        SEND_STRING("-");
    }
    SEND_STRING("+\n");
}

static void print_title(const char* title)
{
    int len = strlen(title);
    SEND_STRING("| ");
    SEND_STRING(title);
    for (int i = 0; i < title_length - len - 1; i++) {
        SEND_STRING(" ");
    }
}

static void print_value(const char* value)
{
    int len = strlen(value);
    SEND_STRING("| ");
    SEND_STRING(value);
    for (int i = 0; i < title_length - len - 1; i++) {
        SEND_STRING(" ");
    }
    SEND_STRING("|\n");
}

static void print_line(const char* title, const char* value)
{
    print_title(title);
    print_value(value);
}

static esp_err_t print_device_info()
{
    esp_err_t err = get_ip_addr(ip_str, sizeof(ip_str));
    if (err != ESP_OK) {
        return err;
    }

    print_hori_line();
    print_line("WiFi Mode:", wifi_mode_to_str(get_wifi_mode()));
    print_hori_line();
    print_line("WiFi SSID:", get_wifi_ssid());
    print_hori_line();
    print_line("IP Address:", ip_str);
    print_hori_line();
    print_line("BLE Name:", get_ble_name());
    print_hori_line();
    
    return ESP_OK;
}

static esp_err_t print_help_info()
{
    esp_err_t err = ESP_OK;

    SEND_STRING("Dear User,\n  Hope you enjoy using this smart keyboard. You can visit http://");

    err = get_ip_addr(ip_str, sizeof(ip_str));
    if (err != ESP_OK) {
        return err;
    }

    SEND_STRING(ip_str);
    SEND_STRING("/ to explore the features. You can\n");
    SEND_STRING("  1. Customize the keyboard layout.\n");
    SEND_STRING("  2. Define your own key combination as macros.\n");
    SEND_STRING("  3. Set up WiFi configuration.\n");
    SEND_STRING("  4. Upgrade your keyboard by uploading a new firmware.\n");
    SEND_STRING("  By default this keyboard is in HotSpot mode. You can also connect your keyboard to your home AP by switching the WiFi mode and providing ssid and password on the Status tab.\n");
    return ESP_OK;
}

static esp_err_t turn_on_hotspot(void)
{
    esp_err_t ret = update_wifi_mode(WIFI_MODE_AP, "esp32_keyboard", "1234567890");
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set wifi mode: %s", esp_err_to_name(ret));
        return ret;
    }

    return ESP_OK;
}

esp_err_t process_function_key(uint16_t keycode)
{
    /* Modal UI (e.g. FIDO confirmation prompt) suppresses all function-key
     * side effects at the keymap boundary, including password picker posting,
     * device-info typing, WiFi/hotspot changes, NKRO and BLE actions. */
    if (s_suppression_fn && s_suppression_fn()) {
        return ESP_OK;
    }

    switch (keycode) {
    case FUNCTION_KEY_DEVICE_INFO:
        print_device_info();
        break;
    case FUNCTION_KEY_INTRO:
        print_help_info();
        break;
    case FUNCTION_KEY_HOTSPOT:
        turn_on_hotspot();
        break;
    case FUNCTION_KEY_TOGGLE_NKRO:
        if (get_nkro_flag()) {
            set_nkro_flag(false);
            ESP_LOGI(TAG, "NKRO Disabled!");
        } else {
            set_nkro_flag(true);
            ESP_LOGI(TAG, "NKRO Enabled!");
        }
        break;
    case FUNCTION_KEY_CLEAR_BLE_BONDS:
        ESP_LOGI(TAG, "Clearing all BLE bonds");
        ble_post_clear_bonds_event();
        break;
    case FUNCTION_KEY_TOGGLE_BROADCAST_MODE: {
        bool new_mode = false;
        esp_err_t err = toggle_ble_broadcast_mode(&new_mode);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "BLE HID Broadcast Mode %s", new_mode ? "Enabled" : "Disabled");
        }
        break;
    }
    case FUNCTION_KEY_INPUT_PASSWORD:
        if (s_password_picker_fn) {
            s_password_picker_fn();
        } else {
            ESP_LOGW(TAG, "Password picker is not available");
        }
        break;
    default:
        SEND_STRING("Unkonwn function key!");
    }

    return ESP_OK;
}
