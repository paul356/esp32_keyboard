/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for menu activity/timeout handling of the direct password picker.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "keyboard_gui_internal.h"
#include "keyboard_gui_widgets.h"
#include "menu_icons.h"
#include "menu_state_machine.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static int64_t s_now_us;

int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

static void set_now_ms(uint32_t ms)
{
    s_now_us = (int64_t)ms * 1000;
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    return malloc(size);
}

void *heap_caps_calloc(size_t count, size_t size, uint32_t caps)
{
    (void)caps;
    return calloc(count, size);
}

void heap_caps_free(void *ptr)
{
    free(ptr);
}

static int s_picker_prepare_calls;
static int s_picker_post_calls;
static int s_picker_input_calls;

void ble_gap_set_passkey_callback(ble_passkey_callback callback, void *arg)
{
    (void)callback;
    (void)arg;
}

esp_err_t keyboard_gui_post_prompt_for_passkey_event(struct menu_item *bt_pair_pc,
                                                     enum passkey_event_e event,
                                                     esp_bd_addr_t bd_addr)
{
    (void)bt_pair_pc;
    (void)event;
    (void)bd_addr;
    return ESP_OK;
}

esp_err_t keyboard_gui_passwords_prepare_picker(struct menu_item *self)
{
    (void)self;
    s_picker_prepare_calls++;
    return ESP_OK;
}

esp_err_t keyboard_gui_post_passwords(struct menu_item *self)
{
    (void)self;
    s_picker_post_calls++;
    return ESP_OK;
}

bool keyboard_gui_passwords_handle_input(void *user_ctx, input_event_e input_event,
                                         char key_code)
{
    (void)user_ctx;
    (void)input_event;
    (void)key_code;
    s_picker_input_calls++;
    return true;
}

esp_err_t keyboard_gui_passwords_action(void *user_ctx)
{
    (void)user_ctx;
    return ESP_OK;
}

#define STUB_PREPARE(name)                                                    \
    esp_err_t name(struct menu_item *self)                                    \
    {                                                                         \
        (void)self;                                                           \
        return ESP_OK;                                                        \
    }

#define STUB_ACTION(name)                                                     \
    esp_err_t name(void *user_ctx)                                            \
    {                                                                         \
        (void)user_ctx;                                                       \
        return ESP_OK;                                                        \
    }

#define STUB_INPUT(name)                                                      \
    bool name(void *user_ctx, input_event_e input_event, char key_code)       \
    {                                                                         \
        (void)user_ctx;                                                       \
        (void)input_event;                                                    \
        (void)key_code;                                                       \
        return true;                                                          \
    }

STUB_PREPARE(keyboard_gui_prepare_keyboard_info)
STUB_PREPARE(keyboard_gui_post_keyboard_info)
STUB_PREPARE(keyboard_gui_prepare_nonleaf_item)
STUB_PREPARE(keyboard_gui_post_nonleaf_item)
STUB_PREPARE(keyboard_gui_prepare_reset_meter)
STUB_PREPARE(keyboard_gui_post_reset_meter)
STUB_ACTION(keyboard_gui_reset_meter_action)
STUB_PREPARE(keyboard_gui_prepare_bt_toggle)
STUB_PREPARE(keyboard_gui_post_bt_toggle)
STUB_ACTION(keyboard_gui_bt_toggle_action)
STUB_PREPARE(keyboard_gui_prepare_wifi_toggle)
STUB_PREPARE(keyboard_gui_post_wifi_toggle)
STUB_ACTION(keyboard_gui_wifi_toggle_action)
STUB_PREPARE(keyboard_gui_prepare_led_toggle)
STUB_PREPARE(keyboard_gui_post_led_toggle)
STUB_ACTION(keyboard_gui_led_toggle_action)
STUB_PREPARE(keyboard_gui_prepare_led_pattern_settings)
STUB_PREPARE(keyboard_gui_post_led_pattern_settings)
STUB_INPUT(keyboard_gui_led_pattern_settings_handle_input)
STUB_ACTION(keyboard_gui_led_pattern_settings_action)
STUB_PREPARE(keyboard_gui_prepare_bt_pair_kb)
STUB_PREPARE(keyboard_gui_post_bt_pair_kb)
STUB_INPUT(keyboard_gui_bt_pair_kb_handle_input)
STUB_ACTION(keyboard_gui_bt_pair_kb_action)
STUB_PREPARE(keyboard_gui_prepare_report_target)
STUB_PREPARE(keyboard_gui_post_report_target)
STUB_INPUT(keyboard_gui_report_target_handle_input)
STUB_ACTION(keyboard_gui_report_target_action)
STUB_PREPARE(keyboard_gui_prepare_wifi_settings)
STUB_PREPARE(keyboard_gui_post_wifi_settings)
STUB_INPUT(keyboard_gui_wifi_settings_handle_input)
STUB_ACTION(keyboard_gui_wifi_settings_action)
STUB_PREPARE(keyboard_gui_prepare_snake)
STUB_PREPARE(keyboard_gui_post_snake)
STUB_INPUT(keyboard_gui_snake_handle_input)
STUB_ACTION(keyboard_gui_snake_action)
STUB_PREPARE(keyboard_gui_prepare_about)
STUB_PREPARE(keyboard_gui_post_about)
STUB_PREPARE(keyboard_gui_prepare_passwords_add)
STUB_PREPARE(keyboard_gui_prepare_passwords_list)
STUB_PREPARE(keyboard_gui_prepare_passwords_input)
STUB_PREPARE(keyboard_gui_prepare_passwords_delete)

#define STUB_ICON(name) const lv_image_dsc_t name = {0};

STUB_ICON(keyboard_icon)
STUB_ICON(bluetooth_icon)
STUB_ICON(wifi_icon)
STUB_ICON(led_icon)
STUB_ICON(info_icon)
STUB_ICON(games_icon)
STUB_ICON(snake_icon)
STUB_ICON(switch_icon)
STUB_ICON(bluetooth_pc_pair)
STUB_ICON(bluetooth_target)
STUB_ICON(led_pattern_icon)
STUB_ICON(wifi_setting_icon)
STUB_ICON(keyboard_meter_icon)
STUB_ICON(keyboard_meter_reset_icon)

static bool current_menu_is(const char *text)
{
    struct menu_item *current = menu_state_get_current_menu();
    return current && current->text && strcmp(current->text, text) == 0;
}

static void test_direct_picker_refreshes_activity_and_timeout(void)
{
    s_picker_prepare_calls = 0;
    s_picker_post_calls = 0;
    s_picker_input_calls = 0;

    set_now_ms(10000);
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());

    /* Normal typing for longer than the 5 s menu timeout. */
    set_now_ms(16000);
    keyboard_gui_passwords_open_picker();
    CHECK(s_picker_prepare_calls == 1);
    CHECK(current_menu_is("Input Password"));
    CHECK(menu_state_accept_keys());

    /* Opening the picker must give it a fresh inactivity window. */
    menu_state_update_timeout();
    CHECK(current_menu_is("Input Password"));
    CHECK(menu_state_accept_keys());
    CHECK(s_picker_post_calls == 0);

    /* Picker key input refreshes the window as well. */
    set_now_ms(20000);
    CHECK(menu_state_process_event(INPUT_EVENT_DOWN_ARROW, 0));
    CHECK(s_picker_input_calls == 1);

    set_now_ms(25000); /* Exactly at 5000 ms since the key event. */
    menu_state_update_timeout();
    CHECK(current_menu_is("Input Password"));
    CHECK(s_picker_post_calls == 0);

    set_now_ms(25001); /* One ms past the inactivity timeout. */
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    CHECK(s_picker_post_calls == 1);

    /* Reopening and pressing Esc still leaves via the post/wipe path. */
    set_now_ms(30000);
    keyboard_gui_passwords_open_picker();
    CHECK(s_picker_prepare_calls == 2);
    CHECK(current_menu_is("Input Password"));
    set_now_ms(30001);
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    CHECK(s_picker_post_calls == 2);

    /* Existing menu-entry navigation still uses the normal menu timeout. */
    set_now_ms(40000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());
    set_now_ms(45001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
}

int main(void)
{
    test_direct_picker_refreshes_activity_and_timeout();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All direct password picker menu timeout tests passed\n");
    return 0;
}
