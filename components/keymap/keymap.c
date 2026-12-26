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

#ifndef KEYMAP_C
#define KEYMAP_C

#include "key_definitions.h"
#include "keymap_const.h"
#include "keymap.h"
#include "macros.h"
#include "function_key.h"
#include "quantum.h"
#include "led_ctrl.h"
#include "idle_detection.h"

// A bit different from QMK, default returns you to the first layer, LOWER and raise increase/lower layer by order.
#define DEFAULT 0x100
#define LOWER 0x101
#define RAISE 0x102

// Keymaps are designed to be relatively interchangeable with QMK
enum custom_keycodes {
	QWERTY, NUM,
    PLUGINS,
};

// array to hold names of layouts for oled
char default_layout_names[LAYERS][MAX_LAYOUT_NAME_LENGTH] = {
    "Layer 0", "Layer 1", "Layer 2", "Mouse",
};

//NOTE: For this keymap due to wiring constraints the the two last rows on the left are wired unconventionally
// Each keymap is represented by an array, with an array that points to all the keymaps  by order
uint16_t _LAYERS[LAYERS][MATRIX_ROWS][MATRIX_COLS] = {
    {
        {KC_ESC,        KC_1,       KC_2,       KC_3,       KC_4,       KC_5,       KC_6,       KC_7,       KC_8,       KC_9,       KC_0,       KC_MINUS,     KC_EQUAL,    KC_BSPC},
        {KC_TAB,        KC_Q,       KC_W,       KC_E,       KC_R,       KC_T,       KC_Y,       KC_U,       KC_I,       KC_O,       KC_P,       KC_LBRC,      KC_RBRC,     KC_BSLASH},
        {KC_CAPS,       KC_A,       KC_S,       KC_D,       KC_F,       KC_G,       KC_H,       KC_J,       KC_K,       KC_L,       KC_SCOLON,  KC_QUOTE,     KC_ENTER,    XXXXXXX},
        {LSFT_T(KC_ESC),KC_Z,       KC_X,       KC_C,       KC_V,       KC_B,       KC_N,       KC_M,       KC_COMM,    KC_DOT,     KC_SLASH,   RSFT_T(KC_QUOTE),XXXXXXX,  XXXXXXX},
        {KC_LCTRL,      KC_LALT,    MO(1),      KC_SPC,     XXXXXXX,    XXXXXXX,    XXXXXXX,    XXXXXXX,    MO(2),      KC_RALT,    KC_LGUI,    KC_RCTRL,     XXXXXXX,     XXXXXXX}
    },
    {
        {KC_GRAVE,      KC_F1,      KC_F2,      KC_F3,      KC_F4,      KC_F5,      KC_F6,      KC_F7,      KC_F8,      KC_F9,      KC_F10,     KC_F11,     KC_F12,     KC_DELETE},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    KC_UP,      _______,    _______,    _______,    _______,    _______},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    KC_LEFT,    KC_DOWN,    KC_RIGHT,   _______,    _______,    _______,    XXXXXXX},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    XXXXXXX,    XXXXXXX},
        {_______,       _______,    _______,    _______,    XXXXXXX,    XXXXXXX,    XXXXXXX,    XXXXXXX,    _______,    KC_PGUP,    KC_PGDN,    _______,    XXXXXXX,    XXXXXXX}
    },
    {
        {FUNCTION_KEY_INTRO, FUNCTION_KEY_DEVICE_INFO, FUNCTION_KEY_HOTSPOT, TG(MOUSE_LAYER), FUNCTION_KEY_INPUT_PASSWORD, _______,    _______,    _______,    _______,    _______,    _______,   _______,    _______,    _______},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    XXXXXXX},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    XXXXXXX,    XXXXXXX},
        {_______,       _______,    _______,    _______,    XXXXXXX,    XXXXXXX,    XXXXXXX,    XXXXXXX,    _______,    _______,    _______,    _______,    XXXXXXX,    XXXXXXX}
    },
    {
        {TG(MOUSE_LAYER), _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    KC_MS_UP,   _______,    _______,    _______,    _______,    _______},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    KC_MS_LEFT, KC_MS_DOWN, KC_MS_RIGHT, KC_MS_BTN1, KC_MS_BTN2, _______,    XXXXXXX},
        {_______,       _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    _______,    XXXXXXX,    XXXXXXX},
        {_______,       _______,    _______,    _______,    XXXXXXX,    XXXXXXX,    XXXXXXX,    XXXXXXX,    _______,    _______,    _______,    _______,    XXXXXXX,    XXXXXXX}
    }
};

bool process_record_user(uint16_t keycode, keyrecord_t *record) {
    // Reset idle timer on any key press
    if (record->event.pressed) {
        idle_detection_reset();
    }

    if (keycode >= MACRO_CODE_MIN && keycode <= MACRO_CODE_MAX && record->event.pressed) {
        process_macro_code(keycode);
        return false; // Prevent further processing of this keycode
    } else if (keycode >= FUNCTION_KEY_MIN && keycode <= FUNCTION_KEY_MAX && record->event.pressed) {
        process_function_key(keycode);
        return false;  // Prevent further processing of this keycode
    }

    led_ctrl_keystroke(keycode, record->event.key.row, record->event.key.col, record->event.pressed);

    return true;
}

#endif

