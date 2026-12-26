#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "keycode.h"
#include "key_definitions.h"
#include "macros.h"
#include "function_key.h"
#include "quantum_keycodes.h"
#include "keymap_const.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/* Link-time stubs for macro/function key helpers not exercised here. */
esp_err_t get_macro_name(uint16_t keycode, char* buf, int buf_len)
{
    (void)keycode;
    if (buf_len < 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    snprintf(buf, (size_t)buf_len, "MACRO0");
    return ESP_OK;
}

esp_err_t parse_macro_name(const char* macro_name, uint16_t* keycode)
{
    (void)macro_name;
    (void)keycode;
    return ESP_FAIL;
}

static void test_mouse_key_names(void)
{
    static const struct {
        uint16_t code;
        const char* name;
    } cases[] = {
        {KC_MS_UP, "MS_UP"},
        {KC_MS_DOWN, "MS_DOWN"},
        {KC_MS_LEFT, "MS_LEFT"},
        {KC_MS_RIGHT, "MS_RIGHT"},
        {KC_MS_BTN1, "MS_BTN1"},
        {KC_MS_BTN2, "MS_BTN2"},
        {KC_MS_BTN3, "MS_BTN3"},
        {KC_MS_BTN4, "MS_BTN4"},
        {KC_MS_BTN5, "MS_BTN5"},
        {KC_MS_WH_UP, "MS_WH_UP"},
        {KC_MS_WH_DOWN, "MS_WH_DOWN"},
        {KC_MS_WH_LEFT, "MS_WH_LEFT"},
        {KC_MS_WH_RIGHT, "MS_WH_RIGHT"},
        {KC_MS_ACCEL0, "MS_ACCEL0"},
        {KC_MS_ACCEL1, "MS_ACCEL1"},
        {KC_MS_ACCEL2, "MS_ACCEL2"},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char* basic = get_basic_key_name(cases[i].code);
        CHECK(basic != NULL && strcmp(basic, cases[i].name) == 0);

        char expected[32];
        char full[64];
        snprintf(expected, sizeof(expected), "BS %s", cases[i].name);
        CHECK(get_full_key_name(cases[i].code, full, sizeof(full)) == ESP_OK);
        CHECK(strcmp(full, expected) == 0);

        uint16_t parsed = 0;
        CHECK(parse_full_key_name(full, &parsed) == ESP_OK);
        CHECK(parsed == cases[i].code);
    }

    uint16_t bad = 0;
    CHECK(parse_full_key_name("BS MS_UNKNOWN", &bad) != ESP_OK);
}

static void test_existing_and_layer_names(void)
{
    uint16_t parsed = 0;
    CHECK(parse_full_key_name("BS a", &parsed) == ESP_OK);
    CHECK(parsed == KC_A);

    char full[32];
    CHECK(get_full_key_name(TG(MOUSE_LAYER), full, sizeof(full)) == ESP_OK);
    CHECK(strcmp(full, "TG 3") == 0);
    CHECK(parse_full_key_name(full, &parsed) == ESP_OK);
    CHECK(parsed == (uint16_t)TG(3));
    CHECK(get_max_basic_key_code() == 256);
}

static void test_function_key_names(void)
{
    static const struct {
        uint16_t code;
        const char* token;
    } cases[] = {
        {FUNCTION_KEY_DEVICE_INFO, "info"},
        {FUNCTION_KEY_INTRO, "intro"},
        {FUNCTION_KEY_HOTSPOT, "hotspot"},
        {FUNCTION_KEY_TOGGLE_NKRO, "toggle_nkro"},
        {FUNCTION_KEY_CLEAR_BLE_BONDS, "clear_bonds"},
        {FUNCTION_KEY_TOGGLE_BROADCAST_MODE, "toggle_broadcast"},
        {FUNCTION_KEY_INPUT_PASSWORD, "input_password"},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char* token = get_function_key_str(cases[i].code);
        CHECK(token != NULL && strcmp(token, cases[i].token) == 0);

        char expected[40];
        char full[40];
        snprintf(expected, sizeof(expected), "FT %s", cases[i].token);
        CHECK(get_full_key_name(cases[i].code, full, sizeof(full)) == ESP_OK);
        CHECK(strcmp(full, expected) == 0);

        uint16_t parsed = 0;
        CHECK(parse_full_key_name(full, &parsed) == ESP_OK);
        CHECK(parsed == cases[i].code);

        uint16_t token_code = 0;
        CHECK(parse_function_key_str(cases[i].token, &token_code) == ESP_OK);
        CHECK(token_code == cases[i].code);
    }

    CHECK(get_function_key_str(FUNCTION_KEY_BUTT) == NULL);
    uint16_t bad = 0;
    CHECK(parse_function_key_str("not_a_function", &bad) == ESP_FAIL);
    CHECK(parse_function_key_str(NULL, &bad) == ESP_FAIL);
    CHECK(parse_full_key_name("FT not_a_function", &bad) == ESP_FAIL);
}

int main(void)
{
    test_mouse_key_names();
    test_existing_and_layer_names();
    test_function_key_names();
    if (failures) {
        fprintf(stderr, "key definition tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS key definition mouse keycode serialization tests\n");
    return 0;
}
