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

/* Minimal LVGL model for the shared menu Enter feedback overlay/timer. */
struct _lv_obj_t {
    bool in_use;
    lv_obj_t *parent;
    lv_obj_t *first_child;
    lv_obj_t *next_sibling;
    uint32_t flags;
    int32_t width;
    int32_t height;
    int32_t x;
    int32_t y;
    lv_color_t bg_color;
    lv_color_t border_color;
    lv_opa_t bg_opa;
    lv_opa_t border_opa;
    int32_t border_width;
    int32_t radius;
    int32_t pad_all;
};

struct _lv_timer_t {
    bool in_use;
    lv_timer_cb_t cb;
    uint32_t period;
    uint32_t last_run;
    bool paused;
    void *user_data;
};

static struct _lv_obj_t s_lv_pool[8];
static struct _lv_obj_t s_lv_layer_top;
static struct _lv_timer_t s_lv_timer;

lv_color_t lv_color_black(void)
{
    lv_color_t c = {0x000000u};
    return c;
}

lv_color_t lv_color_white(void)
{
    lv_color_t c = {0xFFFFFFu};
    return c;
}

lv_color_t lv_color_hex(uint32_t hex)
{
    lv_color_t c = {hex};
    return c;
}

uint32_t lv_tick_get(void)
{
    return (uint32_t)(s_now_us / 1000);
}

lv_obj_t *lv_layer_top(void)
{
    return &s_lv_layer_top;
}

lv_obj_t *lv_obj_create(lv_obj_t *parent)
{
    for (size_t i = 0; i < 8; i++) {
        if (!s_lv_pool[i].in_use) {
            memset(&s_lv_pool[i], 0, sizeof(s_lv_pool[i]));
            s_lv_pool[i].in_use = true;
            s_lv_pool[i].parent = parent;
            if (parent) {
                s_lv_pool[i].next_sibling = parent->first_child;
                parent->first_child = &s_lv_pool[i];
            }
            return &s_lv_pool[i];
        }
    }
    return NULL;
}

void lv_obj_delete(lv_obj_t *obj)
{
    if (!obj || !obj->in_use) {
        return;
    }
    while (obj->first_child) {
        lv_obj_delete(obj->first_child);
    }
    if (obj->parent) {
        lv_obj_t **link = &obj->parent->first_child;
        while (*link && *link != obj) {
            link = &(*link)->next_sibling;
        }
        if (*link == obj) {
            *link = obj->next_sibling;
        }
    }
    memset(obj, 0, sizeof(*obj));
}

void lv_obj_set_size(lv_obj_t *obj, int32_t w, int32_t h)
{
    if (obj) { obj->width = w; obj->height = h; }
}

void lv_obj_set_pos(lv_obj_t *obj, int32_t x, int32_t y)
{
    if (obj) { obj->x = x; obj->y = y; }
}

void lv_obj_set_style_bg_color(lv_obj_t *obj, lv_color_t color,
                               lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->bg_color = color; }
}

void lv_obj_set_style_bg_opa(lv_obj_t *obj, lv_opa_t opa,
                             lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->bg_opa = opa; }
}

void lv_obj_set_style_border_width(lv_obj_t *obj, int32_t width,
                                   lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->border_width = width; }
}

void lv_obj_set_style_border_color(lv_obj_t *obj, lv_color_t color,
                                   lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->border_color = color; }
}

void lv_obj_set_style_border_opa(lv_obj_t *obj, lv_opa_t opa,
                                 lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->border_opa = opa; }
}

void lv_obj_set_style_radius(lv_obj_t *obj, int32_t radius,
                             lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->radius = radius; }
}

void lv_obj_set_style_pad_all(lv_obj_t *obj, int32_t pad,
                              lv_style_selector_t selector)
{
    (void)selector;
    if (obj) { obj->pad_all = pad; }
}

void lv_obj_add_flag(lv_obj_t *obj, lv_obj_flag_t flag)
{
    if (obj) { obj->flags |= (uint32_t)flag; }
}

void lv_obj_remove_flag(lv_obj_t *obj, lv_obj_flag_t flag)
{
    if (obj) { obj->flags &= ~(uint32_t)flag; }
}

void lv_obj_clear_flag(lv_obj_t *obj, lv_obj_flag_t flag)
{
    lv_obj_remove_flag(obj, flag);
}

void lv_obj_invalidate(lv_obj_t *obj)
{
    (void)obj;
}

void lv_refr_now(lv_display_t *disp)
{
    (void)disp;
}

lv_timer_t *lv_timer_create(lv_timer_cb_t timer_xcb, uint32_t period,
                            void *user_data)
{
    if (s_lv_timer.in_use) {
        return NULL;
    }
    s_lv_timer.in_use = true;
    s_lv_timer.cb = timer_xcb;
    s_lv_timer.period = period;
    s_lv_timer.last_run = lv_tick_get();
    s_lv_timer.paused = false;
    s_lv_timer.user_data = user_data;
    return &s_lv_timer;
}

void lv_timer_delete(lv_timer_t *timer)
{
    if (timer) { memset(timer, 0, sizeof(*timer)); }
}

void lv_timer_pause(lv_timer_t *timer)
{
    if (timer) { timer->paused = true; }
}

void lv_timer_resume(lv_timer_t *timer)
{
    if (timer) { timer->paused = false; }
}

void lv_timer_reset(lv_timer_t *timer)
{
    if (timer) { timer->last_run = lv_tick_get(); }
}

void lv_timer_set_period(lv_timer_t *timer, uint32_t period)
{
    if (timer) { timer->period = period; }
}

void *lv_timer_get_user_data(lv_timer_t *timer)
{
    return timer ? timer->user_data : NULL;
}

esp_err_t keyboard_gui_begin_transient_refresh(void)
{
    return ESP_OK;
}

void keyboard_gui_end_transient_refresh(void)
{
}

static int s_picker_prepare_calls;
static int s_picker_post_calls;
static int s_picker_input_calls;
static int s_picker_action_calls;
static uint32_t s_prepare_delay_ms;

static void advance_ms(uint32_t ms)
{
    s_now_us += (int64_t)ms * 1000;
}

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
    if (s_prepare_delay_ms > 0) {
        advance_ms(s_prepare_delay_ms);
    }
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
    s_picker_action_calls++;
    return ESP_OK;
}

void keyboard_gui_passwords_on_menu_navigate(struct menu_item *from,
                                             struct menu_item *to)
{
    (void)from;
    (void)to;
}

bool keyboard_gui_passwords_handle_escape(void *user_ctx)
{
    (void)user_ctx;
    return false;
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


bool fido_ui_prompt_is_active(void)
{
    return false;
}

bool fido_ui_prompt_handle_input(input_event_e event, char ch)
{
    (void)event;
    (void)ch;
    return false;
}

void fido_ui_prompt_dismiss_feedback(void)
{
}

bool fido_ui_prompt_dismiss_feedback_pending(void)
{
    return false;
}

bool fido_ui_pin_settings_available(void)
{
    return false;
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

STUB_PREPARE(keyboard_gui_fido_prepare_status)
STUB_PREPARE(keyboard_gui_fido_post_status)
STUB_PREPARE(keyboard_gui_fido_prepare_toggle)
STUB_PREPARE(keyboard_gui_fido_post_toggle)
STUB_ACTION(keyboard_gui_fido_toggle_action)
STUB_PREPARE(keyboard_gui_fido_prepare_reset)
STUB_PREPARE(keyboard_gui_fido_post_reset)
STUB_ACTION(keyboard_gui_fido_reset_action)
STUB_PREPARE(keyboard_gui_fido_prepare_pin)
STUB_PREPARE(keyboard_gui_fido_post_pin)
STUB_PREPARE(keyboard_gui_prepare_passwords_add)
STUB_PREPARE(keyboard_gui_prepare_passwords_delete)

esp_err_t keyboard_gui_prepare_passwords_input(struct menu_item *self)
{
    (void)self;
    if (s_prepare_delay_ms > 0) {
        advance_ms(s_prepare_delay_ms);
    }
    return ESP_OK;
}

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
STUB_ICON(keyboard_lock_icon)
STUB_ICON(keyboard_meter_reset_icon)
STUB_ICON(password_icon)
STUB_ICON(password_add_icon)
STUB_ICON(password_input_icon)
STUB_ICON(password_delete_icon)

static bool current_menu_is(const char *text)
{
    struct menu_item *current = menu_state_get_current_menu();
    return current && current->text && strcmp(current->text, text) == 0;
}

static int s_custom_prepare_calls;
static int s_custom_post_calls;
static int s_custom_input_calls;
static int s_custom_action_calls;
static uint32_t s_custom_prepare_delay_ms;
static uint32_t s_custom_action_delay_ms;

static esp_err_t custom_prepare(struct menu_item *self)
{
    (void)self;
    s_custom_prepare_calls++;
    if (s_custom_prepare_delay_ms > 0) {
        advance_ms(s_custom_prepare_delay_ms);
    }
    return ESP_OK;
}

static esp_err_t custom_post(struct menu_item *self)
{
    (void)self;
    s_custom_post_calls++;
    return ESP_OK;
}

static bool custom_input(void *user_ctx, input_event_e input_event, char key_code)
{
    (void)user_ctx;
    (void)input_event;
    (void)key_code;
    s_custom_input_calls++;
    return true;
}

static esp_err_t custom_action(void *user_ctx)
{
    (void)user_ctx;
    s_custom_action_calls++;
    if (s_custom_action_delay_ms > 0) {
        advance_ms(s_custom_action_delay_ms);
    }
    return ESP_OK;
}

static void reset_custom_counters(void)
{
    s_custom_prepare_calls = 0;
    s_custom_post_calls = 0;
    s_custom_input_calls = 0;
    s_custom_action_calls = 0;
    s_custom_prepare_delay_ms = 0;
    s_custom_action_delay_ms = 0;
}

/* Builds "Test Parent" with one leaf child "Test Leaf" and navigates to the
 * leaf. Both carry local input/action handlers. */
static struct menu_item *setup_custom_leaf(void)
{
    reset_custom_counters();
    menu_state_init();
    menu_return_to_keyboard_mode();
    struct menu_item *parent = menu_item_create("Test Parent", NULL,
                                                custom_prepare, custom_post,
                                                custom_input, custom_action);
    struct menu_item *leaf = menu_item_create("Test Leaf", NULL,
                                              custom_prepare, custom_post,
                                              custom_input, custom_action);
    CHECK(parent != NULL);
    CHECK(leaf != NULL);
    CHECK(menu_item_add_child(parent, leaf));
    menu_navigate_to(leaf);
    CHECK(current_menu_is("Test Leaf"));
    reset_custom_counters();
    return parent;
}

static void check_timeout_after(uint32_t event_ms, const char *expected_menu)
{
    set_now_ms(event_ms + 5000);
    menu_state_update_timeout();
    CHECK(current_menu_is(expected_menu));
    CHECK(menu_state_accept_keys());

    set_now_ms(event_ms + 5001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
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

static void test_every_input_event_resets_activity(void)
{
    struct event_case {
        input_event_e event;
        unsigned char ch;
        bool on_parent;
        bool input_called;
        bool action_called;
    };
    static const struct event_case cases[] = {
        { INPUT_EVENT_ENCODER_CW,  0,   false, true,  false },
        { INPUT_EVENT_ENCODER_CCW, 0,   false, true,  false },
        { INPUT_EVENT_LEFT_ARROW,  0,   false, true,  false },
        { INPUT_EVENT_RIGHT_ARROW, 0,   false, true,  false },
        { INPUT_EVENT_UP_ARROW,    0,   false, true,  false },
        { INPUT_EVENT_DOWN_ARROW,  0,   false, true,  false },
        { INPUT_EVENT_TAB,         0,   false, true,  false },
        { INPUT_EVENT_BACKSPACE,   0,   false, true,  false },
        { INPUT_EVENT_KEYCODE,     'a', false, true,  false },
        { INPUT_EVENT_ENTER,       0,   false, false, true  },
        { INPUT_EVENT_ESC,         0,   true,  false, false },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint32_t base_ms = 10000u + (uint32_t)i * 10000u;
        set_now_ms(base_ms);
        struct menu_item *parent = setup_custom_leaf();

        set_now_ms(base_ms + 1000u);
        CHECK(menu_state_process_event(cases[i].event, cases[i].ch));
        CHECK(s_custom_input_calls == (cases[i].input_called ? 1 : 0));
        CHECK(s_custom_action_calls == (cases[i].action_called ? 1 : 0));

        const char *expected = cases[i].on_parent ? "Test Parent" : "Test Leaf";
        CHECK(current_menu_is(expected));
        check_timeout_after(base_ms + 1000u, expected);
        menu_item_destroy(parent);
    }
}

static void test_default_event_resets_activity(void)
{
    set_now_ms(200000);
    struct menu_item *parent = setup_custom_leaf();

    set_now_ms(201000);
    CHECK(!menu_state_process_event((input_event_e)99, 0));
    CHECK(s_custom_input_calls == 0);
    CHECK(s_custom_action_calls == 0);
    CHECK(current_menu_is("Test Leaf"));
    check_timeout_after(201000, "Test Leaf");
    menu_item_destroy(parent);
}

static void test_slow_action_completion_refreshes_activity(void)
{
    set_now_ms(300000);
    struct menu_item *parent = setup_custom_leaf();

    s_custom_action_delay_ms = 4900;
    set_now_ms(301000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(s_now_us / 1000 == 305900);
    check_timeout_after(305900, "Test Leaf");
    menu_item_destroy(parent);
}

static void test_focus_navigation_refreshes_after_prepare(void)
{
    static const input_event_e events[] = {
        INPUT_EVENT_ENCODER_CW,
        INPUT_EVENT_ENCODER_CCW,
        INPUT_EVENT_RIGHT_ARROW,
        INPUT_EVENT_LEFT_ARROW,
    };

    for (size_t i = 0; i < sizeof(events) / sizeof(events[0]); i++) {
        uint32_t base_ms = 400000u + (uint32_t)i * 10000u;
        reset_custom_counters();
        menu_state_init();
        menu_return_to_keyboard_mode();

        struct menu_item *parent = menu_item_create("Test Parent", NULL,
                                                    custom_prepare, custom_post,
                                                    NULL, NULL);
        struct menu_item *first = menu_item_create("First Child", NULL,
                                                   custom_prepare, custom_post,
                                                   NULL, NULL);
        struct menu_item *second = menu_item_create("Second Child", NULL,
                                                    custom_prepare, custom_post,
                                                    NULL, NULL);
        CHECK(parent && first && second);
        CHECK(menu_item_add_child(parent, first));
        CHECK(menu_item_add_child(parent, second));
        menu_navigate_to(parent);
        CHECK(current_menu_is("Test Parent"));
        reset_custom_counters();

        s_custom_prepare_delay_ms = 4900;
        set_now_ms(base_ms);
        CHECK(menu_state_process_event(events[i], 0));
        CHECK(s_custom_prepare_calls == 1);
        CHECK(current_menu_is("Test Parent"));
        CHECK(s_now_us / 1000 == base_ms + 4900u);
        s_custom_prepare_delay_ms = 0;
        check_timeout_after(base_ms + 4900u, "Test Parent");
        menu_item_destroy(parent);
    }
}

static void test_direct_navigation_slow_prepare_refreshes_after_ready(void)
{
    reset_custom_counters();
    menu_state_init();
    menu_return_to_keyboard_mode();

    struct menu_item *parent = menu_item_create("Direct Parent", NULL,
                                                custom_prepare, custom_post,
                                                custom_input, custom_action);
    struct menu_item *leaf = menu_item_create("Direct Leaf", NULL,
                                              custom_prepare, custom_post,
                                              custom_input, custom_action);
    CHECK(parent && leaf);
    CHECK(menu_item_add_child(parent, leaf));

    set_now_ms(450000);
    menu_navigate_to(parent);
    CHECK(current_menu_is("Direct Parent"));
    reset_custom_counters();

    /* Direct navigation bypasses menu_state_process_event entirely, so the
     * post-prepare touch inside menu_navigate_to is the only refresh point. */
    s_custom_prepare_delay_ms = 4900;
    set_now_ms(460000);
    menu_navigate_to(leaf);
    CHECK(s_custom_prepare_calls == 1);
    CHECK(current_menu_is("Direct Leaf"));
    CHECK(s_now_us / 1000 == 464900);
    s_custom_prepare_delay_ms = 0;

    check_timeout_after(464900, "Direct Leaf");
    menu_item_destroy(parent);
}

static void test_password_submenu_has_three_items_and_wraps(void)
{
    set_now_ms(480000);
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();

    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    struct menu_item *root = menu_state_get_current_menu();
    for (int i = 0; i < 8; i++) {
        if (root && root->focused_child &&
            strcmp(root->focused_child->text, "Passwords") == 0) {
            break;
        }
        set_now_ms(480100u + (uint32_t)i);
        CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
        root = menu_state_get_current_menu();
    }
    CHECK(root && root->focused_child &&
          strcmp(root->focused_child->text, "Passwords") == 0);

    set_now_ms(480200);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Passwords"));

    struct menu_item *pw_menu = menu_state_get_current_menu();
    static const char *const expected[] = {
        "Add Password", "Input Password", "Delete Password"
    };
    size_t count = 0;
    struct menu_item *child;
    LIST_FOREACH(child, &pw_menu->children, entry) {
        if (count < sizeof(expected) / sizeof(expected[0])) {
            CHECK(strcmp(child->text, expected[count]) == 0);
        }
        count++;
    }
    CHECK(count == 3);
    CHECK(pw_menu->focused_child &&
          strcmp(pw_menu->focused_child->text, "Add Password") == 0);

    set_now_ms(480300);
    CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    CHECK(strcmp(pw_menu->focused_child->text, "Input Password") == 0);
    set_now_ms(480400);
    CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    CHECK(strcmp(pw_menu->focused_child->text, "Delete Password") == 0);
    set_now_ms(480500);
    CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    CHECK(strcmp(pw_menu->focused_child->text, "Add Password") == 0);
    set_now_ms(480600);
    CHECK(menu_state_process_event(INPUT_EVENT_LEFT_ARROW, 0));
    CHECK(strcmp(pw_menu->focused_child->text, "Delete Password") == 0);
}

static void test_slow_navigation_prepare_refreshes_after_ready(void)
{
    menu_state_init();
    menu_return_to_keyboard_mode();

    set_now_ms(500000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    /* Focus the Passwords entry (5th after Keyboard Mode). */
    for (int i = 0; i < 5; i++) {
        set_now_ms(500100u + (uint32_t)i);
        CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    }
    struct menu_item *root = menu_state_get_current_menu();
    CHECK(root && root->focused_child &&
          strcmp(root->focused_child->text, "Passwords") == 0);

    set_now_ms(500200);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Passwords"));

    /* Add Password is followed by Input Password. */
    set_now_ms(500300);
    CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    struct menu_item *pw_menu = menu_state_get_current_menu();
    CHECK(pw_menu && pw_menu->focused_child &&
          strcmp(pw_menu->focused_child->text, "Input Password") == 0);

    s_picker_post_calls = 0;
    s_prepare_delay_ms = 4900;
    set_now_ms(510000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Input Password"));
    CHECK(s_now_us / 1000 == 514900);
    s_prepare_delay_ms = 0;

    check_timeout_after(514900, "Input Password");
    CHECK(s_picker_post_calls == 1);
}

static void test_picker_prepare_and_navigation_timeouts(void)
{
    s_picker_prepare_calls = 0;
    s_picker_post_calls = 0;
    s_picker_input_calls = 0;
    s_picker_action_calls = 0;
    s_prepare_delay_ms = 0;

    menu_state_init();
    menu_return_to_keyboard_mode();

    /* Opening the picker with a slow prepare starts the timeout after render. */
    s_prepare_delay_ms = 4900;
    set_now_ms(600000);
    keyboard_gui_passwords_open_picker();
    CHECK(s_picker_prepare_calls == 1);
    CHECK(current_menu_is("Input Password"));
    CHECK(s_now_us / 1000 == 604900);
    s_prepare_delay_ms = 0;
    check_timeout_after(604900, "Input Password");
    CHECK(s_picker_post_calls == 1);

    /* Re-open after a long idle period gives a fresh full window. */
    set_now_ms(700000);
    keyboard_gui_passwords_open_picker();
    CHECK(s_picker_prepare_calls == 2);
    CHECK(current_menu_is("Input Password"));
    set_now_ms(705000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Input Password"));
    CHECK(s_picker_post_calls == 1);
    set_now_ms(705001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    CHECK(s_picker_post_calls == 2);

    /* Esc still leaves through post_gui_func. */
    set_now_ms(800000);
    keyboard_gui_passwords_open_picker();
    CHECK(s_picker_prepare_calls == 3);
    set_now_ms(800001);
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    CHECK(s_picker_post_calls == 3);
}

static void test_picker_every_input_event_resets_activity(void)
{
    struct event_case {
        input_event_e event;
        unsigned char ch;
        bool input_called;
        bool action_called;
    };
    static const struct event_case cases[] = {
        { INPUT_EVENT_ENCODER_CW,  0,   true,  false },
        { INPUT_EVENT_ENCODER_CCW, 0,   true,  false },
        { INPUT_EVENT_LEFT_ARROW,  0,   true,  false },
        { INPUT_EVENT_RIGHT_ARROW, 0,   true,  false },
        { INPUT_EVENT_UP_ARROW,    0,   true,  false },
        { INPUT_EVENT_DOWN_ARROW,  0,   true,  false },
        { INPUT_EVENT_TAB,         0,   true,  false },
        { INPUT_EVENT_BACKSPACE,   0,   true,  false },
        { INPUT_EVENT_KEYCODE,     'x', true,  false },
        { INPUT_EVENT_ENTER,       0,   false, true  },
    };

    s_picker_prepare_calls = 0;
    s_picker_post_calls = 0;
    s_picker_input_calls = 0;
    s_picker_action_calls = 0;
    menu_state_init();
    menu_return_to_keyboard_mode();

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint32_t base_ms = 900000u + (uint32_t)i * 10000u;
        set_now_ms(base_ms);
        keyboard_gui_passwords_open_picker();
        CHECK(s_picker_prepare_calls == (int)i + 1);
        CHECK(current_menu_is("Input Password"));

        int input_before = s_picker_input_calls;
        int action_before = s_picker_action_calls;
        set_now_ms(base_ms + 1000u);
        CHECK(menu_state_process_event(cases[i].event, cases[i].ch));
        CHECK(s_picker_input_calls ==
              input_before + (cases[i].input_called ? 1 : 0));
        CHECK(s_picker_action_calls ==
              action_before + (cases[i].action_called ? 1 : 0));
        CHECK(current_menu_is("Input Password"));
        check_timeout_after(base_ms + 1000u, "Input Password");
        CHECK(s_picker_post_calls == (int)i + 1);
    }
}

static void test_timeout_suspend_and_resume(void)
{
    s_picker_prepare_calls = 0;
    s_picker_post_calls = 0;
    s_picker_input_calls = 0;
    s_picker_action_calls = 0;
    s_prepare_delay_ms = 0;

    menu_state_init();
    menu_return_to_keyboard_mode();

    set_now_ms(1000000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());

    menu_state_suspend_timeout();
    set_now_ms(1030000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());

    menu_state_resume_timeout();
    set_now_ms(1035000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    set_now_ms(1035001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());

    /* Suspending while a password screen is active pauses timeout and
     * resuming starts a fresh full window. */
    set_now_ms(1100000);
    keyboard_gui_passwords_open_picker();
    CHECK(s_picker_prepare_calls == 1);
    CHECK(current_menu_is("Input Password"));
    menu_state_suspend_timeout();
    set_now_ms(1120000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Input Password"));
    CHECK(s_picker_post_calls == 0);

    menu_state_resume_timeout();
    set_now_ms(1125000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Input Password"));
    set_now_ms(1125001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    CHECK(s_picker_post_calls == 1);
}

static void test_update_rate_changed_timeout_transitions(void)
{
    /* nonzero -> 0 suspends; 0 -> nonzero restarts a full fresh window. */
    menu_state_init();
    menu_return_to_keyboard_mode();
    set_now_ms(1000000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    set_now_ms(1004500);
    menu_state_update_rate_changed(250, 0);
    set_now_ms(1010000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());

    menu_state_update_rate_changed(0, 500);
    set_now_ms(1015000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());
    set_now_ms(1015001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());

    /* nonzero -> nonzero must not refresh the existing inactivity window. */
    menu_state_init();
    menu_return_to_keyboard_mode();
    set_now_ms(1100000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    set_now_ms(1104500);
    menu_state_update_rate_changed(250, 500);
    set_now_ms(1105000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());
    set_now_ms(1105001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());

    /* 0 -> 0 must neither suspend nor touch an active timeout window. */
    menu_state_init();
    menu_return_to_keyboard_mode();
    set_now_ms(1200000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    set_now_ms(1204500);
    menu_state_update_rate_changed(0, 0);
    set_now_ms(1205001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());

    /* 0 -> 0 while suspended must not resume; a later 0 -> nonzero resumes. */
    menu_state_init();
    menu_return_to_keyboard_mode();
    set_now_ms(1300000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    menu_state_update_rate_changed(250, 0);
    set_now_ms(1305000);
    menu_state_update_rate_changed(0, 0);
    set_now_ms(1315000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());

    menu_state_update_rate_changed(0, 250);
    set_now_ms(1320000);
    menu_state_update_timeout();
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_accept_keys());
    set_now_ms(1320001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
}

int main(void)
{
    test_direct_picker_refreshes_activity_and_timeout();
    test_every_input_event_resets_activity();
    test_default_event_resets_activity();
    test_slow_action_completion_refreshes_activity();
    test_focus_navigation_refreshes_after_prepare();
    test_direct_navigation_slow_prepare_refreshes_after_ready();
    test_password_submenu_has_three_items_and_wraps();
    test_slow_navigation_prepare_refreshes_after_ready();
    test_picker_prepare_and_navigation_timeouts();
    test_picker_every_input_event_resets_activity();
    test_timeout_suspend_and_resume();
    test_update_rate_changed_timeout_transitions();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All direct password picker menu timeout tests passed\n");
    return 0;
}
