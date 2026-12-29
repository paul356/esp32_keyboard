/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for password GUI internal transitions refreshing the menu
 * inactivity timeout after the new prompt is rendered.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "keyboard_gui_internal.h"
#include "keyboard_gui_widgets.h"
#include "lvgl.h"
#include "menu_icons.h"
#include "menu_state_machine.h"
#include "password_manager.h"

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

static void advance_ms(uint32_t ms)
{
    s_now_us += (int64_t)ms * 1000;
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

/* Minimal LVGL model: labels keep their last text and the last two label
 * assignments are remembered so tests can inspect rendered title/body. */
struct _lv_obj_t {
    char text[512];
};

static struct _lv_obj_t s_screen;
static char s_prev_label_text[512];
static char s_last_label_text[512];

const lv_font_t lv_font_montserrat_10 = {0};
const lv_font_t lv_font_montserrat_12 = {0};

lv_color_t lv_color_black(void)
{
    lv_color_t color = {0};
    return color;
}

lv_color_t lv_color_white(void)
{
    lv_color_t color = {1};
    return color;
}

lv_obj_t *lv_screen_active(void)
{
    return &s_screen;
}

lv_obj_t *lv_obj_create(lv_obj_t *parent)
{
    (void)parent;
    return calloc(1, sizeof(lv_obj_t));
}

lv_obj_t *lv_label_create(lv_obj_t *parent)
{
    (void)parent;
    return calloc(1, sizeof(lv_obj_t));
}

void lv_obj_set_size(lv_obj_t *obj, int w, int h)
{
    (void)obj;
    (void)w;
    (void)h;
}

void lv_obj_set_pos(lv_obj_t *obj, int x, int y)
{
    (void)obj;
    (void)x;
    (void)y;
}

void lv_obj_set_width(lv_obj_t *obj, int w)
{
    (void)obj;
    (void)w;
}

void lv_obj_set_style_bg_color(lv_obj_t *obj, lv_color_t color, int selector)
{
    (void)obj;
    (void)color;
    (void)selector;
}

void lv_obj_set_style_border_width(lv_obj_t *obj, int width, int selector)
{
    (void)obj;
    (void)width;
    (void)selector;
}

void lv_obj_set_style_pad_all(lv_obj_t *obj, int pad, int selector)
{
    (void)obj;
    (void)pad;
    (void)selector;
}

void lv_obj_set_style_pad_row(lv_obj_t *obj, int pad, int selector)
{
    (void)obj;
    (void)pad;
    (void)selector;
}

void lv_obj_set_style_pad_column(lv_obj_t *obj, int pad, int selector)
{
    (void)obj;
    (void)pad;
    (void)selector;
}

void lv_obj_set_style_text_color(lv_obj_t *obj, lv_color_t color, int selector)
{
    (void)obj;
    (void)color;
    (void)selector;
}

void lv_obj_set_style_text_font(lv_obj_t *obj, const lv_font_t *font, int selector)
{
    (void)obj;
    (void)font;
    (void)selector;
}

void lv_obj_set_style_text_line_space(lv_obj_t *obj, int space, int selector)
{
    (void)obj;
    (void)space;
    (void)selector;
}

void lv_obj_add_flag(lv_obj_t *obj, uint32_t flag)
{
    (void)obj;
    (void)flag;
}

void lv_obj_remove_flag(lv_obj_t *obj, uint32_t flag)
{
    (void)obj;
    (void)flag;
}

void lv_obj_clear_flag(lv_obj_t *obj, uint32_t flag)
{
    (void)obj;
    (void)flag;
}

void lv_obj_set_flex_flow(lv_obj_t *obj, int flow)
{
    (void)obj;
    (void)flow;
}

void lv_obj_set_flex_align(lv_obj_t *obj, int main_place, int cross_place,
                           int track_cross_place)
{
    (void)obj;
    (void)main_place;
    (void)cross_place;
    (void)track_cross_place;
}

void lv_label_set_long_mode(lv_obj_t *obj, int mode)
{
    (void)obj;
    (void)mode;
}

void lv_label_set_text(lv_obj_t *obj, const char *text)
{
    if (!obj) {
        return;
    }
    snprintf(obj->text, sizeof(obj->text), "%s", text ? text : "");
    snprintf(s_prev_label_text, sizeof(s_prev_label_text), "%s", s_last_label_text);
    snprintf(s_last_label_text, sizeof(s_last_label_text), "%s", obj->text);
}

/* Password manager facade stubs for host tests. */
static bool s_vault_initialized = true;
static uint32_t s_unlock_delay_ms;
static uint32_t s_unlock_calls;
static uint32_t s_lock_calls;
static size_t s_list_count;
static pm_entry_t s_list_entries[4];
static const char *s_stored_password = "secret12";
static pm_output_state_t s_output_state = PM_OUTPUT_IDLE;

static void reset_pm_stubs(void)
{
    s_vault_initialized = true;
    s_unlock_delay_ms = 0;
    s_unlock_calls = 0;
    s_lock_calls = 0;
    s_list_count = 0;
    memset(s_list_entries, 0, sizeof(s_list_entries));
    s_stored_password = "secret12";
    s_output_state = PM_OUTPUT_IDLE;
}

void password_manager_init(void)
{
}

void password_manager_set_output_callback(password_manager_output_fn fn, void *ctx)
{
    (void)fn;
    (void)ctx;
}

void password_manager_set_output_ready_callback(password_manager_output_ready_fn fn, void *ctx)
{
    (void)fn;
    (void)ctx;
}

bool password_manager_has_output_callback(void)
{
    return true;
}

pm_status_t password_manager_vault_probe(bool *initialized)
{
    if (initialized) {
        *initialized = s_vault_initialized;
    }
    return PM_OK;
}

pm_status_t password_manager_setup_local(const char *local_password, size_t local_len)
{
    (void)local_password;
    (void)local_len;
    return PM_OK;
}

pm_status_t password_manager_unlock(const char *local_password, size_t local_len)
{
    (void)local_password;
    (void)local_len;
    s_unlock_calls++;
    if (s_unlock_delay_ms > 0) {
        advance_ms(s_unlock_delay_ms);
    }
    return PM_OK;
}

void password_manager_lock(void)
{
    s_lock_calls++;
}

bool password_manager_is_unlocked(void)
{
    return false;
}

uint32_t password_manager_lockout_remaining_s(void)
{
    return 0;
}

pm_status_t password_manager_exists(const char *name, size_t name_len, bool *exists)
{
    (void)name;
    (void)name_len;
    if (exists) {
        *exists = false;
    }
    return PM_OK;
}

pm_status_t password_manager_add(const char *name, size_t name_len,
                                 const char *password, size_t password_len)
{
    (void)name;
    (void)name_len;
    (void)password;
    (void)password_len;
    return PM_OK;
}

pm_status_t password_manager_list(pm_entry_t *entries, size_t max_entries, size_t *count_out)
{
    if (max_entries < s_list_count) {
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    for (size_t i = 0; i < s_list_count; i++) {
        entries[i] = s_list_entries[i];
    }
    if (count_out) {
        *count_out = s_list_count;
    }
    return PM_OK;
}

pm_status_t password_manager_count(size_t *count_out)
{
    if (count_out) {
        *count_out = s_list_count;
    }
    return PM_OK;
}

pm_status_t password_manager_get_password(const char *name, size_t name_len,
                                          char *out, size_t out_cap, size_t *out_len)
{
    (void)name;
    (void)name_len;
    size_t len = strlen(s_stored_password);
    if (len + 1u > out_cap) {
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(out, s_stored_password, len + 1u);
    if (out_len) {
        *out_len = len;
    }
    return PM_OK;
}

pm_status_t password_manager_delete(const char *name, size_t name_len)
{
    (void)name;
    (void)name_len;
    return PM_OK;
}

pm_status_t password_manager_backup_select(pm_backup_session_t *session,
                                           uint8_t kind, uint16_t offset,
                                           const char *name, size_t name_len)
{
    (void)session;
    (void)kind;
    (void)offset;
    (void)name;
    (void)name_len;
    return PM_ERR_NOT_INITIALIZED;
}

pm_status_t password_manager_backup_read_chunk(const pm_backup_session_t *session,
                                               size_t max_chunk,
                                               uint8_t *out, size_t out_cap,
                                               size_t *out_len)
{
    (void)session;
    (void)max_chunk;
    (void)out;
    (void)out_cap;
    (void)out_len;
    return PM_ERR_NOT_INITIALIZED;
}

void password_manager_admin_command(const uint8_t *frame, size_t frame_len,
                                    uint8_t result[PM_ADMIN_RESULT_LEN])
{
    (void)frame;
    (void)frame_len;
    if (result) {
        memset(result, 0, PM_ADMIN_RESULT_LEN);
    }
}

void password_manager_admin_result(uint8_t result[PM_ADMIN_RESULT_LEN])
{
    if (result) {
        memset(result, 0, PM_ADMIN_RESULT_LEN);
    }
}

bool password_manager_generate_password(char *out, size_t out_size, size_t length,
                                        uint8_t enabled_mask)
{
    (void)enabled_mask;
    if (!out || length + 1u > out_size) {
        return false;
    }
    memset(out, 'a', length);
    out[length] = '\0';
    return true;
}

pm_status_t password_manager_type_password_async(const char *password, size_t password_len)
{
    (void)password;
    (void)password_len;
    return PM_OK;
}

pm_output_state_t password_manager_output_state(pm_status_t *result_out)
{
    if (result_out) {
        *result_out = PM_OK;
    }
    return s_output_state;
}

bool password_manager_output_is_typing(void)
{
    return s_output_state == PM_OUTPUT_TYPING;
}

/* Menu tree stubs for non-password screens. */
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

static void goto_password_screen(const char *child_text)
{
    set_now_ms(1000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    for (int i = 0; i < 5; i++) {
        set_now_ms(1100u + (uint32_t)i);
        CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    }
    struct menu_item *root = menu_state_get_current_menu();
    CHECK(root && root->focused_child &&
          strcmp(root->focused_child->text, "Passwords") == 0);

    set_now_ms(1200);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Passwords"));

    const char *children[] = {
        "Add Password", "List Passwords", "Input Password", "Delete Password"
    };
    int target_index = -1;
    for (int i = 0; i < 4; i++) {
        if (strcmp(children[i], child_text) == 0) {
            target_index = i;
            break;
        }
    }
    CHECK(target_index >= 0);
    for (int i = 0; i < target_index; i++) {
        set_now_ms(1300u + (uint32_t)i);
        CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    }
    struct menu_item *pw_menu = menu_state_get_current_menu();
    CHECK(pw_menu && pw_menu->focused_child);
    if (pw_menu && pw_menu->focused_child) {
        CHECK(strcmp(pw_menu->focused_child->text, child_text) == 0);
    }

    set_now_ms(1400);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is(child_text));
}

static void check_timeout_after(uint32_t event_ms, const char *expected_menu)
{
    set_now_ms(event_ms + 5000u);
    menu_state_update_timeout();
    CHECK(current_menu_is(expected_menu));
    CHECK(menu_state_accept_keys());

    set_now_ms(event_ms + 5001u);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
}

static void test_add_unlock_render_refreshes_after_slow_action(void)
{
    reset_pm_stubs();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");
    CHECK(strstr(s_last_label_text, "Enter local password") != NULL);

    struct menu_item *item = menu_state_get_current_menu();
    CHECK(item && item->user_ctx);

    for (int i = 0; i < 8; i++) {
        CHECK(keyboard_gui_passwords_handle_input(item->user_ctx,
                                                  INPUT_EVENT_KEYCODE, 'a'));
    }
    CHECK(strstr(s_last_label_text, "> ********") != NULL);

    /* Invoke the action directly (no event completion touch) with a slow
     * PBKDF2-like unlock to prove the render completion refreshes activity. */
    set_now_ms(100000);
    s_unlock_delay_ms = 4900;
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(s_unlock_calls == 1);
    CHECK(s_now_us / 1000 == 104900);
    CHECK(strstr(s_last_label_text, "Name (1-15 printable)") != NULL);
    check_timeout_after(104900, "Add Password");
    CHECK(s_lock_calls >= 1);
}

static void test_input_select_to_local_render_refresh(void)
{
    reset_pm_stubs();
    s_list_count = 1;
    snprintf(s_list_entries[0].name, sizeof(s_list_entries[0].name), "beta");
    s_list_entries[0].name_len = strlen("beta");

    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    CHECK(strstr(s_last_label_text, "beta") != NULL);

    struct menu_item *item = menu_state_get_current_menu();
    CHECK(item && item->user_ctx);

    set_now_ms(200000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(strstr(s_last_label_text, "beta local password") != NULL);
    check_timeout_after(200000, "Input Password");
}

static void test_delete_select_to_confirm_render_refresh(void)
{
    reset_pm_stubs();
    s_list_count = 1;
    snprintf(s_list_entries[0].name, sizeof(s_list_entries[0].name), "alpha");
    s_list_entries[0].name_len = strlen("alpha");

    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    CHECK(strstr(s_last_label_text, "Enter local password") != NULL);

    struct menu_item *item = menu_state_get_current_menu();
    CHECK(item && item->user_ctx);

    for (int i = 0; i < 8; i++) {
        CHECK(keyboard_gui_passwords_handle_input(item->user_ctx,
                                                  INPUT_EVENT_KEYCODE, 'a'));
    }
    set_now_ms(300000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(strstr(s_last_label_text, "alpha") != NULL);

    set_now_ms(400000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(strstr(s_last_label_text, "Delete alpha?") != NULL);
    check_timeout_after(400000, "Delete Password");
}

static void test_typing_pause_and_poll_completion_refresh(void)
{
    reset_pm_stubs();
    s_list_count = 1;
    snprintf(s_list_entries[0].name, sizeof(s_list_entries[0].name), "beta");
    s_list_entries[0].name_len = strlen("beta");

    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");

    struct menu_item *item = menu_state_get_current_menu();
    CHECK(item && item->user_ctx);

    /* Select entry -> local password prompt. */
    set_now_ms(500000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    for (int i = 0; i < 8; i++) {
        CHECK(keyboard_gui_passwords_handle_input(item->user_ctx,
                                                  INPUT_EVENT_KEYCODE, 'a'));
    }

    /* Enter -> unlock/get/queue typing job. */
    set_now_ms(510000);
    s_output_state = PM_OUTPUT_TYPING;
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(keyboard_gui_passwords_is_typing());
    CHECK(strstr(s_last_label_text, "Typing beta to host...") != NULL);

    /* While typing, no completion poll yet. */
    set_now_ms(520000);
    keyboard_gui_passwords_poll();
    CHECK(keyboard_gui_passwords_is_typing());

    /* Completion poll refreshes timeout from when the result screen renders. */
    s_output_state = PM_OUTPUT_SUCCESS;
    set_now_ms(530000);
    keyboard_gui_passwords_poll();
    CHECK(!keyboard_gui_passwords_is_typing());
    CHECK(strstr(s_last_label_text, "Typed beta to host") != NULL);
    check_timeout_after(530000, "Input Password");
}

int main(void)
{
    test_add_unlock_render_refreshes_after_slow_action();
    test_input_select_to_local_render_refresh();
    test_delete_select_to_confirm_render_refresh();
    test_typing_pause_and_poll_completion_refresh();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password GUI timeout refresh tests passed\n");
    return 0;
}
