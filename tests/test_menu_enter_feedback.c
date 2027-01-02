/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the shared menu Enter-confirm feedback helper and its
 * integration in the common menu Enter path.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "display_hardware_info.h"
#include "keyboard_gui_internal.h"
#include "keyboard_gui_widgets.h"
#include "lvgl.h"
#include "gui_refresh_scheduler.h"
#include "menu_enter_feedback.h"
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
static uint32_t s_tick_ms;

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

/* ------------------------------------------------------------------------- */
/* Minimal LVGL object + timer model used by menu_enter_feedback.c.          */
/* ------------------------------------------------------------------------- */

#define TEST_LV_MAX_OBJS 8
#define TEST_LV_MAX_TIMERS 4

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

static struct _lv_obj_t s_lv_pool[TEST_LV_MAX_OBJS];
static struct _lv_obj_t s_lv_screen;
static struct _lv_obj_t s_lv_layer_top;
static struct _lv_timer_t s_lv_timers[TEST_LV_MAX_TIMERS];
static size_t s_lv_live;
static size_t s_lv_total_allocations;
static size_t s_lv_total_deletions;
static size_t s_timer_total_creations;

/* Fake periodic GUI refresh timer driven through the production scheduler. */
static gui_refresh_scheduler_t s_gui_scheduler;
static uint32_t s_gui_now_ms;
static uint32_t s_gui_timer_period_ms;
static uint32_t s_gui_timer_next_ms;
static size_t s_gui_timer_apply_calls;
static size_t s_gui_update_ticks;
static uint32_t s_gui_fail_period_ms;
static size_t s_gui_fail_remaining;
static bool s_gui_fail_any_period;
static size_t s_refr_now_calls;

static void test_gui_inject_apply_failure(bool any_period, uint32_t period_ms,
                                          size_t times)
{
    s_gui_fail_any_period = any_period;
    s_gui_fail_period_ms = period_ms;
    s_gui_fail_remaining = times;
}

static esp_err_t test_gui_timer_apply(void *ctx, uint32_t period_ms)
{
    (void)ctx;
    s_gui_timer_apply_calls++;
    if (s_gui_fail_remaining > 0 &&
        (s_gui_fail_any_period || s_gui_fail_period_ms == period_ms)) {
        s_gui_fail_remaining--;
        /* Model esp_timer stop-then-start failure: hardware left stopped. */
        s_gui_timer_period_ms = 0;
        s_gui_timer_next_ms = 0;
        return ESP_ERR_INVALID_STATE;
    }
    s_gui_timer_period_ms = period_ms;
    s_gui_timer_next_ms = period_ms > 0 ? s_gui_now_ms + period_ms : 0;
    return ESP_OK;
}

esp_err_t keyboard_gui_begin_transient_refresh(void)
{
    return gui_refresh_scheduler_begin_fast(&s_gui_scheduler);
}

void keyboard_gui_end_transient_refresh(void)
{
    (void)gui_refresh_scheduler_end_fast(&s_gui_scheduler);
}

static void lv_test_reset(void)
{
    menu_enter_feedback_reset();
    memset(s_lv_pool, 0, sizeof(s_lv_pool));
    memset(s_lv_timers, 0, sizeof(s_lv_timers));
    memset(&s_lv_screen, 0, sizeof(s_lv_screen));
    memset(&s_lv_layer_top, 0, sizeof(s_lv_layer_top));
    s_lv_screen.in_use = true;
    s_lv_layer_top.in_use = true;
    s_lv_live = 0;
    s_lv_total_allocations = 0;
    s_lv_total_deletions = 0;
    s_timer_total_creations = 0;
    s_tick_ms = 0;
    s_now_us = 0;
    s_gui_now_ms = 0;
    s_gui_timer_period_ms = 0;
    s_gui_timer_next_ms = 0;
    s_gui_timer_apply_calls = 0;
    s_gui_update_ticks = 0;
    s_gui_fail_period_ms = 0;
    s_gui_fail_remaining = 0;
    s_gui_fail_any_period = false;
    s_refr_now_calls = 0;
    gui_refresh_scheduler_init(&s_gui_scheduler, test_gui_timer_apply, NULL,
                               250u, GUI_REFRESH_FAST_PERIOD_MS);
    (void)gui_refresh_scheduler_set_base(&s_gui_scheduler, 250u);
}

static size_t test_live_objects(void)
{
    return s_lv_live;
}

static size_t test_overlay_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use) {
            count++;
        }
    }
    return count;
}

static size_t test_timer_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_TIMERS; i++) {
        if (s_lv_timers[i].in_use) {
            count++;
        }
    }
    return count;
}

static struct _lv_obj_t *test_overlay(void)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use) {
            return &s_lv_pool[i];
        }
    }
    return NULL;
}

static bool test_overlay_hidden(void)
{
    struct _lv_obj_t *overlay = test_overlay();
    return overlay && (overlay->flags & LV_OBJ_FLAG_HIDDEN) != 0u;
}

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
    return s_tick_ms;
}

lv_obj_t *lv_screen_active(void)
{
    return &s_lv_screen;
}

lv_obj_t *lv_layer_top(void)
{
    return &s_lv_layer_top;
}

lv_obj_t *lv_obj_create(lv_obj_t *parent)
{
    if (!parent) {
        parent = &s_lv_screen;
    }
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use) {
            memset(&s_lv_pool[i], 0, sizeof(s_lv_pool[i]));
            s_lv_pool[i].in_use = true;
            s_lv_pool[i].parent = parent;
            s_lv_pool[i].next_sibling = parent->first_child;
            parent->first_child = &s_lv_pool[i];
            s_lv_live++;
            s_lv_total_allocations++;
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
    s_lv_live--;
    s_lv_total_deletions++;
}

void lv_obj_set_size(lv_obj_t *obj, int32_t w, int32_t h)
{
    if (obj) {
        obj->width = w;
        obj->height = h;
    }
}

void lv_obj_set_pos(lv_obj_t *obj, int32_t x, int32_t y)
{
    if (obj) {
        obj->x = x;
        obj->y = y;
    }
}

void lv_obj_set_style_bg_color(lv_obj_t *obj, lv_color_t color,
                               lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->bg_color = color;
    }
}

void lv_obj_set_style_bg_opa(lv_obj_t *obj, lv_opa_t opa,
                             lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->bg_opa = opa;
    }
}

void lv_obj_set_style_border_width(lv_obj_t *obj, int32_t width,
                                   lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->border_width = width;
    }
}

void lv_obj_set_style_border_color(lv_obj_t *obj, lv_color_t color,
                                   lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->border_color = color;
    }
}

void lv_obj_set_style_border_opa(lv_obj_t *obj, lv_opa_t opa,
                                 lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->border_opa = opa;
    }
}

void lv_obj_set_style_opa(lv_obj_t *obj, lv_opa_t opa,
                          lv_style_selector_t selector)
{
    lv_obj_set_style_border_opa(obj, opa, selector);
}

void lv_obj_set_style_radius(lv_obj_t *obj, int32_t radius,
                             lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->radius = radius;
    }
}

void lv_obj_set_style_pad_all(lv_obj_t *obj, int32_t pad,
                              lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->pad_all = pad;
    }
}

void lv_obj_add_flag(lv_obj_t *obj, lv_obj_flag_t flag)
{
    if (obj) {
        obj->flags |= (uint32_t)flag;
    }
}

void lv_obj_remove_flag(lv_obj_t *obj, lv_obj_flag_t flag)
{
    if (obj) {
        obj->flags &= ~(uint32_t)flag;
    }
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
    s_refr_now_calls++;
}

lv_timer_t *lv_timer_create(lv_timer_cb_t timer_xcb, uint32_t period,
                            void *user_data)
{
    for (size_t i = 0; i < TEST_LV_MAX_TIMERS; i++) {
        if (!s_lv_timers[i].in_use) {
            s_lv_timers[i].in_use = true;
            s_lv_timers[i].cb = timer_xcb;
            s_lv_timers[i].period = period;
            s_lv_timers[i].last_run = lv_tick_get();
            s_lv_timers[i].paused = false;
            s_lv_timers[i].user_data = user_data;
            s_timer_total_creations++;
            return &s_lv_timers[i];
        }
    }
    return NULL;
}

void lv_timer_delete(lv_timer_t *timer)
{
    if (timer) {
        memset(timer, 0, sizeof(*timer));
    }
}

void lv_timer_pause(lv_timer_t *timer)
{
    if (timer) {
        timer->paused = true;
    }
}

void lv_timer_resume(lv_timer_t *timer)
{
    if (timer) {
        timer->paused = false;
    }
}

void lv_timer_reset(lv_timer_t *timer)
{
    if (timer) {
        timer->last_run = lv_tick_get();
    }
}

void lv_timer_set_period(lv_timer_t *timer, uint32_t period)
{
    if (timer) {
        timer->period = period;
    }
}

void *lv_timer_get_user_data(lv_timer_t *timer)
{
    return timer ? timer->user_data : NULL;
}

void lv_timer_handler(void)
{
    for (size_t i = 0; i < TEST_LV_MAX_TIMERS; i++) {
        if (!s_lv_timers[i].in_use || s_lv_timers[i].paused ||
            !s_lv_timers[i].cb) {
            continue;
        }
        uint32_t elapsed = s_tick_ms - s_lv_timers[i].last_run;
        if (elapsed >= s_lv_timers[i].period) {
            s_lv_timers[i].last_run = s_tick_ms;
            s_lv_timers[i].cb(&s_lv_timers[i]);
        }
    }
}

static void advance_and_run_timers(uint32_t ms)
{
    for (uint32_t elapsed = 0; elapsed < ms; elapsed += 10u) {
        s_tick_ms += 10u;
        lv_timer_handler();
    }
}

/* Model the real GUI loop: the fake periodic refresh timer fires a GUI update
 * (lv_timer_handler) at the scheduler-applied cadence. */
static void test_gui_run_until(uint32_t end_ms, size_t *fade_frames,
                               size_t *visible_updates)
{
    while (s_gui_now_ms < end_ms) {
        s_gui_now_ms++;
        if (s_gui_timer_period_ms == 0 ||
            s_gui_now_ms < s_gui_timer_next_ms) {
            continue;
        }
        uint32_t period = s_gui_timer_period_ms;
        s_gui_timer_next_ms = s_gui_now_ms + period;
        s_tick_ms = s_gui_now_ms;
        lv_timer_handler();
        s_gui_update_ticks++;
        struct _lv_obj_t *overlay = test_overlay();
        if (overlay && menu_enter_feedback_is_active() &&
            (overlay->flags & LV_OBJ_FLAG_HIDDEN) == 0u) {
            if (visible_updates) {
                (*visible_updates)++;
            }
            if (fade_frames && overlay->border_opa > 0 &&
                overlay->border_opa < LV_OPA_COVER) {
                (*fade_frames)++;
            }
        }
    }
}

static void test_gui_set_base_rate(uint32_t period_ms)
{
    CHECK(gui_refresh_scheduler_set_base(&s_gui_scheduler, period_ms) == ESP_OK);
    if (period_ms == 0) {
        menu_enter_feedback_cancel();
    }
}

/* ------------------------------------------------------------------------- */
/* Menu action/prepare/icon stubs.                                            */
/* ------------------------------------------------------------------------- */

static int s_password_action_calls;
static esp_err_t s_password_action_ret = ESP_OK;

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
/* BT passkey and Snake production actions are stubbed here. Host tests
 * exercise only the menu-level accepted/rejected return contract; production
 * return paths are guarded by source inspection in tests/check_static.py, not
 * by runtime host execution of those production modules. */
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
STUB_PREPARE(keyboard_gui_prepare_passwords_input)
STUB_PREPARE(keyboard_gui_prepare_passwords_delete)
STUB_PREPARE(keyboard_gui_post_passwords)
STUB_INPUT(keyboard_gui_passwords_handle_input)

esp_err_t keyboard_gui_passwords_action(void *user_ctx)
{
    (void)user_ctx;
    s_password_action_calls++;
    return s_password_action_ret;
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

/* ------------------------------------------------------------------------- */
/* Test helpers.                                                              */
/* ------------------------------------------------------------------------- */

static int s_custom_action_calls;
static esp_err_t s_custom_action_ret = ESP_OK;

static esp_err_t custom_prepare(struct menu_item *self)
{
    (void)self;
    return ESP_OK;
}

static esp_err_t custom_post(struct menu_item *self)
{
    (void)self;
    return ESP_OK;
}

static esp_err_t custom_action(void *user_ctx)
{
    (void)user_ctx;
    s_custom_action_calls++;
    return s_custom_action_ret;
}

static bool current_menu_is(const char *text)
{
    struct menu_item *current = menu_state_get_current_menu();
    return current && current->text && strcmp(current->text, text) == 0;
}

static struct menu_item *setup_custom_leaf(const lv_image_dsc_t *icon)
{
    lv_test_reset();
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    struct menu_item *parent = menu_item_create("Test Parent", icon,
                                                custom_prepare, custom_post,
                                                NULL, custom_action);
    struct menu_item *leaf = menu_item_create("Test Leaf", icon,
                                              custom_prepare, custom_post,
                                              NULL, custom_action);
    CHECK(parent && leaf);
    CHECK(menu_item_add_child(parent, leaf));
    menu_navigate_to(leaf);
    CHECK(current_menu_is("Test Leaf"));
    s_custom_action_calls = 0;
    s_custom_action_ret = ESP_OK;
    return parent;
}

static void check_overlay_geometry(void)
{
    struct _lv_obj_t *overlay = test_overlay();
    CHECK(overlay != NULL);
    if (!overlay) {
        return;
    }
    CHECK(overlay->parent == &s_lv_layer_top);
    CHECK(overlay->x == 0 && overlay->y == 0);
    CHECK(overlay->width == LCD_WIDTH);
    CHECK(overlay->height == LCD_HEIGHT);
    CHECK(overlay->bg_opa == LV_OPA_TRANSP);
    CHECK(overlay->border_width == 2);
    CHECK(overlay->border_color.value == 0x00AAFFu);
    CHECK(overlay->radius == 0);
    CHECK(overlay->pad_all == 0);
    CHECK((overlay->flags & LV_OBJ_FLAG_CLICKABLE) == 0u);
    CHECK((overlay->flags & LV_OBJ_FLAG_SCROLLABLE) == 0u);
    CHECK((overlay->flags & LV_OBJ_FLAG_HIDDEN) == 0u);
    CHECK(overlay->first_child == NULL);
}

static void test_accepted_leaf_action_triggers_once(void)
{
    static const lv_image_dsc_t a8_icon = {0};
    struct menu_item *leaf = NULL;
    struct menu_item *parent = setup_custom_leaf(&a8_icon);
    leaf = menu_state_get_current_menu();
    CHECK(leaf != NULL);
    if (leaf) {
        CHECK(leaf->icon == &a8_icon);
    }
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 0);
    CHECK(test_timer_count() == 0);

    set_now_ms(1000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 1);
    CHECK(test_timer_count() == 1);
    CHECK(test_live_objects() == 1);
    CHECK(s_lv_screen.first_child == NULL);
    check_overlay_geometry();
    if (leaf) {
        CHECK(leaf->icon == &a8_icon);
    }

    /* A second accepted press reuses the same object/timer, exactly once. */
    advance_and_run_timers(30);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 2);
    CHECK(test_overlay_count() == 1);
    CHECK(test_timer_count() == 1);
    CHECK(s_lv_total_allocations == 1);
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);

    menu_item_destroy(parent);
}

static void test_rejected_and_noop_enter_suppressed(void)
{
    struct menu_item *parent = setup_custom_leaf(NULL);
    s_custom_action_ret = ESP_FAIL;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 0);
    CHECK(test_timer_count() == 0);

    s_custom_action_ret = ESP_ERR_INVALID_STATE;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 2);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 0);

    menu_item_destroy(parent);

    /* Item without children and without user_action: Enter is consumed but
     * produces no feedback. */
    lv_test_reset();
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    struct menu_item *empty = menu_item_create("Empty Screen", NULL,
                                               custom_prepare, custom_post,
                                               NULL, NULL);
    CHECK(empty != NULL);
    menu_navigate_to(empty);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 0);
    CHECK(test_timer_count() == 0);
    menu_item_destroy(empty);
}

static void test_navigation_feedback_and_keyboard_info_cancel(void)
{
    lv_test_reset();
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    struct menu_item *parent = menu_item_create("Nav Parent", NULL,
                                                custom_prepare, custom_post,
                                                NULL, NULL);
    struct menu_item *child = menu_item_create("Nav Child", NULL,
                                               custom_prepare, custom_post,
                                               NULL, NULL);
    CHECK(parent && child);
    CHECK(menu_item_add_child(parent, child));
    menu_navigate_to(parent);
    CHECK(!menu_enter_feedback_is_active());

    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Nav Child"));
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 1);
    CHECK(test_timer_count() == 1);
    check_overlay_geometry();

    /* Navigating cancels an active pulse. */
    menu_navigate_to(parent);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    menu_item_destroy(parent);

    /* Built-in Keyboard Mode -> Keyboard Meter (keyboard-info) navigation
     * must cancel and must not trigger feedback. */
    lv_test_reset();
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Keyboard Mode"));
    CHECK(menu_enter_feedback_is_active());
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
}

static void test_timeout_and_escape_cancel_active_pulse(void)
{
    struct menu_item *parent = setup_custom_leaf(NULL);
    set_now_ms(5000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    advance_and_run_timers(50);
    CHECK(menu_enter_feedback_is_active());

    /* Inactivity timeout returns to keyboard mode and cancels the pulse. */
    set_now_ms(5000 + 5001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    advance_and_run_timers(200);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    menu_item_destroy(parent);

    /* Escape navigation also cancels. */
    parent = setup_custom_leaf(NULL);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Test Parent"));
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    menu_item_destroy(parent);
}

static void test_fade_progression_and_cleanup(void)
{
    struct menu_item *parent = setup_custom_leaf(NULL);
    s_tick_ms = 100;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);

    advance_and_run_timers(40);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);

    advance_and_run_timers(10);
    lv_opa_t at_50 = test_overlay()->border_opa;
    CHECK(menu_enter_feedback_is_active());
    CHECK(at_50 > 0 && at_50 < LV_OPA_COVER);

    advance_and_run_timers(50);
    lv_opa_t at_100 = test_overlay()->border_opa;
    CHECK(menu_enter_feedback_is_active());
    CHECK(at_100 > 0 && at_100 < at_50);

    advance_and_run_timers(40);
    lv_opa_t at_140 = test_overlay()->border_opa;
    CHECK(menu_enter_feedback_is_active());
    CHECK(at_140 > 0 && at_140 < at_100);

    advance_and_run_timers(10);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(test_overlay_count() == 1);
    CHECK(test_timer_count() == 1);

    /* After the fade completes, further timer ticks keep it hidden. */
    advance_and_run_timers(100);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    menu_item_destroy(parent);

    /* menu_state_init deletes the static overlay/timer cleanly. */
    lv_test_reset();
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    struct menu_item *leaf = menu_item_create("Reset Leaf", NULL,
                                              custom_prepare, custom_post,
                                              NULL, custom_action);
    CHECK(leaf != NULL);
    menu_navigate_to(leaf);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(test_live_objects() == 1);
    CHECK(test_timer_count() == 1);
    CHECK(menu_state_init());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_live_objects() == 0);
    CHECK(test_timer_count() == 0);
    menu_item_destroy(leaf);
}

static void test_rapid_repeat_restarts_without_accumulation(void)
{
    struct menu_item *parent = setup_custom_leaf(NULL);
    s_tick_ms = 200;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    size_t allocations_after_first = s_lv_total_allocations;
    CHECK(test_overlay_count() == 1);
    CHECK(test_timer_count() == 1);
    CHECK(s_timer_total_creations == 1);

    advance_and_run_timers(60);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa < LV_OPA_COVER);

    for (int i = 0; i < 5; i++) {
        CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
        CHECK(menu_enter_feedback_is_active());
        CHECK(test_overlay()->border_opa == LV_OPA_COVER);
        CHECK(test_overlay_count() == 1);
        CHECK(test_timer_count() == 1);
        CHECK(s_lv_total_allocations == allocations_after_first);
        CHECK(s_timer_total_creations == 1);
        advance_and_run_timers(20);
    }
    CHECK(s_custom_action_calls == 6);
    CHECK(menu_enter_feedback_is_active());
    advance_and_run_timers(30);
    CHECK(test_overlay()->border_opa < LV_OPA_COVER);

    /* Final pulse still expires after the configured duration from its last
     * restart (50 ms already elapsed since the last trigger). */
    advance_and_run_timers(100);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(test_live_objects() == 1);
    CHECK(s_lv_total_allocations == allocations_after_first);
    menu_item_destroy(parent);
}

static void test_password_action_result_controls_feedback(void)
{
    lv_test_reset();
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    for (int i = 0; i < 8; i++) {
        struct menu_item *root = menu_state_get_current_menu();
        if (root && root->focused_child &&
            strcmp(root->focused_child->text, "Passwords") == 0) {
            break;
        }
        CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    }
    struct menu_item *root = menu_state_get_current_menu();
    CHECK(root && root->focused_child &&
          strcmp(root->focused_child->text, "Passwords") == 0);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Passwords"));
    CHECK(menu_enter_feedback_is_active());
    menu_enter_feedback_cancel();
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Add Password"));
    CHECK(menu_enter_feedback_is_active());
    menu_enter_feedback_cancel();

    s_password_action_calls = 0;
    s_password_action_ret = ESP_ERR_INVALID_STATE;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_password_action_calls == 1);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());

    s_password_action_ret = ESP_OK;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_password_action_calls == 2);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);
}

static void test_gui_cadence_renders_fade_frames_and_restores_base(void)
{
    struct menu_item *parent = setup_custom_leaf(NULL);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_period_ms == 250u);

    s_gui_now_ms = 0;
    s_tick_ms = 0;
    s_custom_action_calls = 0;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);
    CHECK(gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) ==
          GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(s_gui_timer_next_ms == GUI_REFRESH_FAST_PERIOD_MS);
    /* Trigger only invalidates; no blocking lv_refr_now flush. The first
     * full-opacity border is rendered by the first 25 ms GUI refresh. */
    CHECK(s_refr_now_calls == 0u);

    size_t fade_frames = 0;
    size_t visible_updates = 0;
    test_gui_run_until(25u, &fade_frames, &visible_updates);
    CHECK(visible_updates == 1u);
    CHECK(fade_frames == 0u);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);
    CHECK(s_refr_now_calls == 0u);
    test_gui_run_until(200u, &fade_frames, &visible_updates);
    CHECK(fade_frames >= 3u);
    CHECK(visible_updates >= 4u);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_period_ms == 250u);
    /* Base cadence restored from the pulse end at 150 ms. */
    CHECK(s_gui_timer_next_ms == 150u + 250u);
    CHECK(test_overlay_count() == 1u);
    CHECK(test_timer_count() == 1u);

    size_t updates_before = s_gui_update_ticks;
    test_gui_run_until(390u, &fade_frames, &visible_updates);
    CHECK(s_gui_update_ticks == updates_before);
    test_gui_run_until(410u, &fade_frames, &visible_updates);
    CHECK(s_gui_update_ticks == updates_before + 1u);
    menu_item_destroy(parent);
}

static void test_gui_cadence_cancel_suspend_and_rate_change(void)
{
    /* Cancel restores base cadence immediately and stops fast updates. */
    struct menu_item *parent = setup_custom_leaf(NULL);
    s_gui_now_ms = 0;
    s_tick_ms = 0;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    size_t fade_frames = 0;
    size_t visible_updates = 0;
    test_gui_run_until(60u, &fade_frames, &visible_updates);
    CHECK(menu_enter_feedback_is_active());
    CHECK(fade_frames >= 1u);
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Test Parent"));
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(s_gui_timer_next_ms == 60u + 250u);
    size_t updates_before = s_gui_update_ticks;
    test_gui_run_until(300u, &fade_frames, &visible_updates);
    CHECK(s_gui_update_ticks == updates_before);
    test_gui_run_until(320u, &fade_frames, &visible_updates);
    CHECK(s_gui_update_ticks == updates_before + 1u);
    menu_item_destroy(parent);

    /* Base rate 0 (suspended): accepted Enter still runs the action but
     * aborts feedback without waking the display or starting a timer. */
    parent = setup_custom_leaf(NULL);
    test_gui_set_base_rate(0);
    CHECK(s_gui_timer_period_ms == 0u);
    s_custom_action_calls = 0;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 0u);
    CHECK(s_gui_timer_period_ms == 0u);
    CHECK(test_overlay_count() == 0u);
    updates_before = s_gui_update_ticks;
    test_gui_run_until(400u, &fade_frames, &visible_updates);
    CHECK(s_gui_update_ticks == updates_before);
    test_gui_set_base_rate(250);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    menu_enter_feedback_cancel();
    CHECK(!menu_enter_feedback_is_active());
    CHECK(s_gui_timer_period_ms == 250u);
    menu_item_destroy(parent);

    /* Base-rate change during an active pulse stays layered: fast cadence
     * while active, exact new base restored after completion. */
    parent = setup_custom_leaf(NULL);
    s_gui_now_ms = 0;
    s_tick_ms = 0;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    test_gui_run_until(50u, &fade_frames, &visible_updates);
    CHECK(menu_enter_feedback_is_active());
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    test_gui_set_base_rate(100);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 100u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) ==
          GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(menu_enter_feedback_is_active());
    test_gui_run_until(200u, &fade_frames, &visible_updates);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 100u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 100u);
    CHECK(s_gui_timer_period_ms == 100u);

    /* Suspending updates (base 0) during an active pulse cancels it and
     * leaves the timer stopped. */
    s_tick_ms = s_gui_now_ms;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    test_gui_run_until(250u, &fade_frames, &visible_updates);
    CHECK(menu_enter_feedback_is_active());
    test_gui_set_base_rate(0);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 0u);
    CHECK(s_gui_timer_period_ms == 0u);
    updates_before = s_gui_update_ticks;
    test_gui_run_until(600u, &fade_frames, &visible_updates);
    CHECK(s_gui_update_ticks == updates_before);

    /* A base period shorter than the fast period is never slowed down. */
    test_gui_set_base_rate(10);
    CHECK(s_gui_timer_period_ms == 10u);
    s_tick_ms = s_gui_now_ms;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 10u);
    CHECK(s_gui_timer_period_ms == 10u);
    test_gui_run_until(800u, &fade_frames, &visible_updates);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 10u);
    CHECK(s_gui_timer_period_ms == 10u);
    menu_item_destroy(parent);
}

static void test_gui_cadence_rapid_retrigger(void)
{
    struct menu_item *parent = setup_custom_leaf(NULL);
    s_gui_now_ms = 0;
    s_tick_ms = 0;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    size_t fade_frames = 0;
    size_t visible_updates = 0;
    test_gui_run_until(50u, &fade_frames, &visible_updates);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa < LV_OPA_COVER);
    size_t allocations_before = s_lv_total_allocations;
    size_t timer_creations_before = s_timer_total_creations;

    s_tick_ms = s_gui_now_ms;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 2);
    CHECK(menu_enter_feedback_is_active());
    CHECK(test_overlay()->border_opa == LV_OPA_COVER);
    CHECK(gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(s_gui_timer_next_ms == 50u + GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(test_overlay_count() == 1u);
    CHECK(test_timer_count() == 1u);
    CHECK(s_lv_total_allocations == allocations_before);
    CHECK(s_timer_total_creations == timer_creations_before);

    fade_frames = 0;
    visible_updates = 0;
    test_gui_run_until(230u, &fade_frames, &visible_updates);
    CHECK(fade_frames >= 3u);
    CHECK(visible_updates >= 4u);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(s_gui_timer_next_ms == 200u + 250u);
    CHECK(test_overlay_count() == 1u);
    CHECK(test_timer_count() == 1u);
    CHECK(s_lv_total_allocations == allocations_before);
    CHECK(s_timer_total_creations == timer_creations_before);
    menu_item_destroy(parent);
}

static void test_gui_cadence_apply_failures_rollback(void)
{
    /* Fast-start failure: rollback restores hardware and scheduler to base. */
    lv_test_reset();
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_period_ms == 250u);
    test_gui_inject_apply_failure(false, GUI_REFRESH_FAST_PERIOD_MS, 1);
    CHECK(gui_refresh_scheduler_begin_fast(&s_gui_scheduler) != ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    CHECK(s_gui_timer_next_ms == 250u);

    /* Menu Enter with a failed fast-start runs the action but shows no pulse
     * and leaves the base timer intact. */
    struct menu_item *parent = setup_custom_leaf(NULL);
    s_custom_action_calls = 0;
    test_gui_inject_apply_failure(false, GUI_REFRESH_FAST_PERIOD_MS, 1);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_count() == 0u);
    CHECK(test_timer_count() == 0u);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    menu_item_destroy(parent);

    /* Base-restore failure on pulse end rolls back to the working fast
     * period and reports the error; a later retry restores base. */
    parent = setup_custom_leaf(NULL);
    CHECK(gui_refresh_scheduler_begin_fast(&s_gui_scheduler) == ESP_OK);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) ==
          GUI_REFRESH_FAST_PERIOD_MS);
    test_gui_inject_apply_failure(false, 250u, 1);
    CHECK(gui_refresh_scheduler_end_fast(&s_gui_scheduler) != ESP_OK);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) ==
          GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_end_fast(&s_gui_scheduler) == ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    menu_item_destroy(parent);

    /* Cancel path with base-restore failure keeps scheduler/hardware on fast
     * cadence and hides the overlay; a later end_fast retry recovers base. */
    parent = setup_custom_leaf(NULL);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    test_gui_inject_apply_failure(false, 250u, 1);
    menu_enter_feedback_cancel();
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) ==
          GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_end_fast(&s_gui_scheduler) == ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);
    menu_item_destroy(parent);

    /* A rejected rapid retrigger restores the previous fast cadence via
     * rollback and then ends it back to base because the new pulse aborts. */
    parent = setup_custom_leaf(NULL);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(menu_enter_feedback_is_active());
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    test_gui_inject_apply_failure(false, GUI_REFRESH_FAST_PERIOD_MS, 1);
    s_custom_action_calls = 0;
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(s_custom_action_calls == 1);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_overlay_hidden());
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    menu_item_destroy(parent);

    /* Base-rate change failure restores old base and hardware period. */
    parent = setup_custom_leaf(NULL);
    test_gui_inject_apply_failure(false, 100u, 1);
    CHECK(gui_refresh_scheduler_set_base(&s_gui_scheduler, 100u) != ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);

    /* Base-rate change failure during an active pulse restores old base and
     * leaves fast cadence running at its previously applied period. */
    CHECK(gui_refresh_scheduler_begin_fast(&s_gui_scheduler) == ESP_OK);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    test_gui_inject_apply_failure(false, GUI_REFRESH_FAST_PERIOD_MS, 1);
    CHECK(gui_refresh_scheduler_set_base(&s_gui_scheduler, 100u) != ESP_OK);
    CHECK(s_gui_timer_period_ms == GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) ==
          GUI_REFRESH_FAST_PERIOD_MS);
    CHECK(gui_refresh_scheduler_end_fast(&s_gui_scheduler) == ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);

    /* Suspend failure restores the previous running base period. */
    test_gui_inject_apply_failure(false, 0u, 1);
    CHECK(gui_refresh_scheduler_set_base(&s_gui_scheduler, 0u) != ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
    menu_item_destroy(parent);

    /* If rollback itself fails, do not claim any applied period or active
     * fast state while hardware is stopped. */
    lv_test_reset();
    test_gui_inject_apply_failure(true, 0u, 2);
    CHECK(gui_refresh_scheduler_begin_fast(&s_gui_scheduler) != ESP_OK);
    CHECK(s_gui_timer_period_ms == 0u);
    CHECK(!gui_refresh_scheduler_fast_active(&s_gui_scheduler));
    CHECK(gui_refresh_scheduler_base_period(&s_gui_scheduler) == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 0u);
    CHECK(gui_refresh_scheduler_set_base(&s_gui_scheduler, 250u) == ESP_OK);
    CHECK(s_gui_timer_period_ms == 250u);
    CHECK(gui_refresh_scheduler_applied_period(&s_gui_scheduler) == 250u);
}

int main(void)
{
    test_accepted_leaf_action_triggers_once();
    test_rejected_and_noop_enter_suppressed();
    test_navigation_feedback_and_keyboard_info_cancel();
    test_timeout_and_escape_cancel_active_pulse();
    test_fade_progression_and_cleanup();
    test_rapid_repeat_restarts_without_accumulation();
    test_password_action_result_controls_feedback();
    test_gui_cadence_renders_fade_frames_and_restores_base();
    test_gui_cadence_cancel_suspend_and_rate_change();
    test_gui_cadence_rapid_retrigger();
    test_gui_cadence_apply_failures_rollback();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All menu Enter feedback tests passed\n");
    return 0;
}
