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

#include "esp_log.h"
#include "keyboard_gui_widgets.h"

#define TAG "gui_passwords"

static struct menu_item *s_picker_menu = NULL;

void keyboard_gui_passwords_open_picker(void)
{
    if (!s_picker_menu) {
        s_picker_menu = menu_item_create("Input Password", NULL,
                                         keyboard_gui_passwords_prepare_picker,
                                         keyboard_gui_post_passwords,
                                         keyboard_gui_passwords_handle_input,
                                         keyboard_gui_passwords_action);
        if (!s_picker_menu) {
            ESP_LOGE(TAG, "Failed to create password picker menu item");
            return;
        }
    }
    menu_navigate_to(s_picker_menu);
    menu_state_touch_activity();
}
