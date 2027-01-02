/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the input_password function key dispatch and default
 * Layer 2 row 0 column 4 binding without producing HID/send_string output.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "action.h"
#include "config.h"
#include "esp_err.h"
#include "esp_wifi.h"
#include "function_key.h"
#include "idle_detection.h"
#include "keycode.h"
#include "keymap_const.h"
#include "led_ctrl.h"
#include "quantum_keycodes.h"
#include "report_target_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

extern const uint16_t _LAYERS[LAYERS][MATRIX_ROWS][MATRIX_COLS];
extern char default_layout_names[LAYERS][MAX_LAYOUT_NAME_LENGTH];
bool process_record_user(uint16_t keycode, keyrecord_t *record);

/* Capture dispatch side effects without touching hardware/HID. */
static int picker_calls;
static int send_string_calls;
static int led_keystroke_calls;
static int nkro_enabled;
static int wifi_updates;
static int ble_clear_calls;
static int broadcast_toggle_calls;
static int suppression_active;

static void picker_callback(void)
{
    picker_calls++;
}

static bool suppression_callback(void)
{
    return suppression_active != 0;
}

void idle_detection_reset(void) {}
esp_err_t process_macro_code(uint16_t keycode)
{
    (void)keycode;
    return ESP_OK;
}
esp_err_t led_ctrl_keystroke(uint16_t keycode, uint8_t row, uint8_t col, bool pressed)
{
    (void)keycode;
    (void)row;
    (void)col;
    (void)pressed;
    led_keystroke_calls++;
    return ESP_OK;
}

void send_string_P(const char *str)
{
    (void)str;
    send_string_calls++;
}

esp_err_t get_ip_addr(char *buf, int buf_size)
{
    if (buf && buf_size > 0) {
        snprintf(buf, (size_t)buf_size, "192.168.4.1");
    }
    return ESP_OK;
}
wifi_mode_t get_wifi_mode(void) { return WIFI_MODE_AP; }
const char *wifi_mode_to_str(wifi_mode_t mode) { (void)mode; return "AP"; }
const char *get_wifi_ssid(void) { return "esp32_keyboard"; }
const char *get_ble_name(void) { return "esp32_keyboard"; }
esp_err_t update_wifi_mode(wifi_mode_t mode, const char *ssid, const char *passwd)
{
    (void)mode;
    (void)ssid;
    (void)passwd;
    wifi_updates++;
    return ESP_OK;
}
bool get_nkro_flag(void) { return nkro_enabled != 0; }
void set_nkro_flag(bool nkro) { nkro_enabled = nkro ? 1 : 0; }
esp_err_t ble_post_clear_bonds_event(void)
{
    ble_clear_calls++;
    return ESP_OK;
}
esp_err_t toggle_ble_broadcast_mode(bool *enabled)
{
    if (enabled) {
        *enabled = !broadcast_toggle_calls;
    }
    broadcast_toggle_calls++;
    return ESP_OK;
}

static void test_default_layer2_binding(void)
{
    CHECK(LAYERS == 3);
    CHECK(strcmp(default_layout_names[0], "Layer 0") == 0);
    CHECK(strcmp(default_layout_names[1], "Layer 1") == 0);
    CHECK(strcmp(default_layout_names[2], "Layer 2") == 0);

    CHECK(_LAYERS[2][0][0] == FUNCTION_KEY_INTRO);
    CHECK(_LAYERS[2][0][1] == FUNCTION_KEY_DEVICE_INFO);
    CHECK(_LAYERS[2][0][2] == FUNCTION_KEY_HOTSPOT);
    CHECK(_LAYERS[2][0][3] == KC_TRNS);
    CHECK(_LAYERS[2][0][4] == FUNCTION_KEY_INPUT_PASSWORD);
    CHECK(_LAYERS[2][0][5] == KC_TRNS);

    for (uint8_t layer = 0; layer < LAYERS; layer++) {
        for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
            for (uint8_t col = 0; col < MATRIX_COLS; col++) {
                uint16_t keycode = _LAYERS[layer][row][col];
                CHECK(keycode < KC_MS_UP || keycode > KC_MS_ACCEL2);
            }
        }
    }
}

static keyrecord_t make_record(bool pressed)
{
    keyrecord_t record;
    memset(&record, 0, sizeof(record));
    record.event = (keyevent_t){
        .key = (keypos_t){.row = 0, .col = 4},
        .pressed = pressed,
        .time = 1,
    };
    return record;
}

static void test_input_password_press_consumes_without_hid(void)
{
    function_key_set_password_picker_callback(picker_callback);
    picker_calls = 0;
    send_string_calls = 0;
    led_keystroke_calls = 0;

    keyrecord_t press = make_record(true);
    CHECK(!process_record_user(FUNCTION_KEY_INPUT_PASSWORD, &press));
    CHECK(picker_calls == 1);
    CHECK(send_string_calls == 0);
    CHECK(led_keystroke_calls == 0);

    /* Release has no picker action and never sends a string. */
    keyrecord_t release = make_record(false);
    CHECK(process_record_user(FUNCTION_KEY_INPUT_PASSWORD, &release));
    CHECK(picker_calls == 1);
    CHECK(send_string_calls == 0);
}

static void test_function_key_suppression_gate(void)
{
    function_key_set_password_picker_callback(picker_callback);
    function_key_set_suppression_callback(suppression_callback);
    suppression_active = 1;
    picker_calls = 0;
    send_string_calls = 0;
    nkro_enabled = 0;
    wifi_updates = 0;
    ble_clear_calls = 0;
    broadcast_toggle_calls = 0;

    for (int key = FUNCTION_KEY_MIN; key <= FUNCTION_KEY_MAX; key++) {
        CHECK(process_function_key((uint16_t)key) == ESP_OK);
        keyrecord_t press = make_record(true);
        CHECK(!process_record_user((uint16_t)key, &press));
    }
    CHECK(picker_calls == 0);
    CHECK(send_string_calls == 0);
    CHECK(wifi_updates == 0);
    CHECK(nkro_enabled == 0);
    CHECK(ble_clear_calls == 0);
    CHECK(broadcast_toggle_calls == 0);

    suppression_active = 0;
    CHECK(process_function_key(FUNCTION_KEY_INPUT_PASSWORD) == ESP_OK);
    CHECK(picker_calls == 1);
    function_key_set_suppression_callback(NULL);
    function_key_set_password_picker_callback(NULL);
}

static void test_existing_function_keys_unchanged(void)
{
    static const uint16_t existing[] = {
        FUNCTION_KEY_DEVICE_INFO,
        FUNCTION_KEY_INTRO,
        FUNCTION_KEY_HOTSPOT,
        FUNCTION_KEY_TOGGLE_NKRO,
        FUNCTION_KEY_CLEAR_BLE_BONDS,
        FUNCTION_KEY_TOGGLE_BROADCAST_MODE,
    };

    function_key_set_password_picker_callback(picker_callback);
    picker_calls = 0;
    send_string_calls = 0;
    led_keystroke_calls = 0;
    nkro_enabled = 0;
    wifi_updates = 0;
    ble_clear_calls = 0;
    broadcast_toggle_calls = 0;

    for (size_t i = 0; i < sizeof(existing) / sizeof(existing[0]); i++) {
        CHECK(process_function_key(existing[i]) == ESP_OK);
        CHECK(picker_calls == 0);
        CHECK(led_keystroke_calls == 0);
    }
    CHECK(send_string_calls > 0);
    CHECK(wifi_updates == 1);
    CHECK(nkro_enabled == 1);
    CHECK(ble_clear_calls == 1);
    CHECK(broadcast_toggle_calls == 1);
}

int main(void)
{
    function_key_set_password_picker_callback(NULL);
    function_key_set_suppression_callback(NULL);
    test_default_layer2_binding();
    test_input_password_press_consumes_without_hid();
    test_existing_function_keys_unchanged();
    test_function_key_suppression_gate();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All function key dispatch and default binding tests passed\n");
    return 0;
}
