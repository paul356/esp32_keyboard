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
#include "function_key.h"

// need a string for each function key code
// string should be strictly less than MAX_TOKEN_LEN
const char* function_key_strs[FUNCTION_KEY_NUM] = {
    "info",
    "intro",
    "hotspot",
    "toggle_nkro",
    "clear_bonds",
    "toggle_broadcast",
    "input_password"
};

const char *get_function_key_str(uint16_t keycode)
{
    if (keycode >= FUNCTION_KEY_MIN && keycode <= FUNCTION_KEY_MAX) {
        return function_key_strs[keycode - FUNCTION_KEY_MIN];
    } else {
        return NULL;
    }
}

esp_err_t parse_function_key_str(const char* str, uint16_t *keycode)
{
    if (!str || !keycode) {
        return ESP_FAIL;
    }
    size_t count = sizeof(function_key_strs) / sizeof(function_key_strs[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(str, function_key_strs[i]) == 0) {
            *keycode = FUNCTION_KEY_MIN + (uint16_t)i;
            return ESP_OK;
        }
    }
    return ESP_FAIL;
}
