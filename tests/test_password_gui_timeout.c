/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the graphical password GUI: timeout refresh on rendered
 * screens, one-screen local password setup, combined Add form, continuous
 * delete, list states and password-input polling.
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
#include "menu_enter_feedback.h"
#include "menu_icons.h"
#include "menu_state_machine.h"
#include "password_manager.h"
#include "password_policy.h"
#include "password_layout.h"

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

/* Minimal LVGL object model. Labels keep their text, objects keep enough
 * style state to check focus/highlight colors, and visibility walks parent
 * containers. Objects are recursively deleted through lv_obj_delete() and
 * the model tracks live/allocation/deletion counts for lifecycle tests. */
#define TEST_LV_MAX_OBJS 256
#define TEST_LV_TEXT_LEN 128

struct _lv_obj_t {
    bool in_use;
    bool is_label;
    bool is_textarea;
    bool is_checkbox;
    bool is_button;
    bool password_mode;
    lv_state_t state;
    char text[TEST_LV_TEXT_LEN];
    struct _lv_obj_t *parent;
    struct _lv_obj_t *first_child;
    struct _lv_obj_t *next_sibling;
    uint32_t flags;
    lv_color_t bg_color;
    lv_color_t border_color;
    lv_color_t text_color;
    lv_opa_t bg_opa;
    lv_opa_t border_opa;
    int32_t border_width;
    int32_t radius;
    int32_t pad_all;
    int32_t pad_all_indicator;
    int32_t pad_top;
    int32_t pad_bottom;
    int32_t pad_row;
    int32_t pad_column;
    int32_t width;
    int32_t height;
    int32_t x;
    int32_t y;
    const lv_font_t *font;
    lv_flex_flow_t flex_flow;
    lv_flex_align_t flex_align_main;
    lv_flex_align_t flex_align_cross;
    lv_text_align_t text_align;
    lv_label_long_mode_t long_mode;
};

static struct _lv_obj_t s_lv_pool[TEST_LV_MAX_OBJS];
static struct _lv_obj_t s_screen;
static struct _lv_obj_t s_layer_top;

#define TEST_LV_MAX_TIMERS 4
struct _lv_timer_t {
    bool in_use;
    lv_timer_cb_t cb;
    uint32_t period;
    uint32_t last_run;
    bool paused;
    void *user_data;
};
static struct _lv_timer_t s_lv_timers[TEST_LV_MAX_TIMERS];
static size_t s_lv_live;
static size_t s_lv_total_allocations;
static size_t s_lv_total_deletions;
static size_t s_lv_alloc_attempts;
static size_t s_lv_fail_at;

const lv_font_t lv_font_montserrat_8 = {0};
const lv_font_t lv_font_montserrat_10 = {0};
const lv_font_t lv_font_montserrat_12 = {0};

static size_t lv_test_live_count(void)
{
    return s_lv_live;
}

static size_t lv_test_total_allocations(void)
{
    return s_lv_total_allocations;
}

static size_t lv_test_total_deletions(void)
{
    return s_lv_total_deletions;
}

static void lv_test_fail_allocation_at(size_t nth)
{
    s_lv_alloc_attempts = 0;
    s_lv_fail_at = nth;
}

static void lv_test_clear_allocation_failure(void)
{
    s_lv_fail_at = 0;
    s_lv_alloc_attempts = 0;
}

static struct _lv_obj_t *lv_test_alloc(lv_obj_t *parent, bool is_label)
{
    s_lv_alloc_attempts++;
    if (s_lv_fail_at != 0 && s_lv_alloc_attempts == s_lv_fail_at) {
        return NULL;
    }
    if (!parent) {
        parent = &s_screen;
    }
    struct _lv_obj_t *obj = NULL;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use) {
            obj = &s_lv_pool[i];
            break;
        }
    }
    if (!obj) {
        fprintf(stderr, "FAIL test LVGL object pool exhausted\n");
        abort();
    }
    memset(obj, 0, sizeof(*obj));
    obj->in_use = true;
    obj->is_label = is_label;
    obj->pad_all_indicator = -1;
    /* LVGL's base object constructor starts with scrolling enabled. */
    obj->flags = LV_OBJ_FLAG_SCROLLABLE;
    obj->parent = parent;
    obj->next_sibling = parent->first_child;
    parent->first_child = obj;
    s_lv_live++;
    s_lv_total_allocations++;
    return obj;
}

static void lv_test_reset(void)
{
    struct menu_item *current = menu_state_get_current_menu();
    if (current && current->user_ctx &&
        current->post_gui_func == keyboard_gui_post_passwords) {
        current->post_gui_func(current);
    }
    menu_enter_feedback_reset();
    memset(s_lv_pool, 0, sizeof(s_lv_pool));
    memset(s_lv_timers, 0, sizeof(s_lv_timers));
    memset(&s_screen, 0, sizeof(s_screen));
    memset(&s_layer_top, 0, sizeof(s_layer_top));
    s_screen.in_use = true;
    s_layer_top.in_use = true;
    s_lv_live = 0;
    s_lv_total_allocations = 0;
    s_lv_total_deletions = 0;
    s_lv_alloc_attempts = 0;
    s_lv_fail_at = 0;
}

static bool lv_obj_is_visible(const struct _lv_obj_t *obj)
{
    while (obj) {
        if ((obj->flags & LV_OBJ_FLAG_HIDDEN) != 0u) {
            return false;
        }
        obj = obj->parent;
    }
    return true;
}

static size_t test_count_objects_with_flag(lv_obj_flag_t flag)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && (s_lv_pool[i].flags & (uint32_t)flag) != 0u) {
            count++;
        }
    }
    return count;
}

/* LVGL base objects are created scrollable (lv_obj_constructor sets
 * obj->scrollable = 1), and labels inherit that default. The password GUI
 * must lock scrolling on every container/box it creates. */
static size_t test_count_live_containers(void)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && !s_lv_pool[i].is_label) {
            count++;
        }
    }
    return count;
}

static size_t test_count_scrollable_containers(void)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && !s_lv_pool[i].is_label &&
            (s_lv_pool[i].flags & LV_OBJ_FLAG_SCROLLABLE) != 0u) {
            count++;
        }
    }
    return count;
}

static bool test_visible_text_contains(const char *needle)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].text[0] != '\0' &&
            lv_obj_is_visible(&s_lv_pool[i]) &&
            strstr(s_lv_pool[i].text, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static bool test_visible_text_exact(const char *text)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i])) {
            return true;
        }
    }
    return false;
}

static bool test_any_text_contains(const char *needle)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].text[0] != '\0' &&
            strstr(s_lv_pool[i].text, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static bool test_visible_text_parent_bg(const char *text, uint32_t expected)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i]) && s_lv_pool[i].parent) {
            const struct _lv_obj_t *row = s_lv_pool[i].parent;
            if (row->bg_opa == LV_OPA_COVER &&
                row->bg_color.value == expected) {
                return true;
            }
        }
    }
    return false;
}

static bool test_visible_text_parent_border(const char *text, uint32_t expected)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i]) && s_lv_pool[i].parent) {
            const struct _lv_obj_t *row = s_lv_pool[i].parent;
            if (row->border_width > 0 &&
                row->border_color.value == expected) {
                return true;
            }
        }
    }
    return false;
}

static bool test_visible_text_parent_border_width(const char *text,
                                                  int32_t expected)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i]) && s_lv_pool[i].parent &&
            s_lv_pool[i].parent->border_width == expected) {
            return true;
        }
    }
    return false;
}

lv_color_t lv_color_black(void)
{
    lv_color_t color = {0x000000u};
    return color;
}

lv_color_t lv_color_white(void)
{
    lv_color_t color = {0xFFFFFFu};
    return color;
}

lv_color_t lv_color_hex(uint32_t hex)
{
    lv_color_t color = {hex};
    return color;
}

lv_obj_t *lv_screen_active(void)
{
    return &s_screen;
}

lv_obj_t *lv_layer_top(void)
{
    return &s_layer_top;
}

uint32_t lv_tick_get(void)
{
    return (uint32_t)(s_now_us / 1000);
}

lv_obj_t *lv_obj_create(lv_obj_t *parent)
{
    return lv_test_alloc(parent, false);
}

lv_obj_t *lv_label_create(lv_obj_t *parent)
{
    return lv_test_alloc(parent, true);
}

lv_obj_t *lv_button_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_test_alloc(parent, false);
    if (obj) {
        obj->is_button = true;
    }
    return obj;
}

lv_obj_t *lv_textarea_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_test_alloc(parent, false);
    if (obj) {
        obj->is_textarea = true;
    }
    return obj;
}

lv_obj_t *lv_checkbox_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_test_alloc(parent, false);
    if (obj) {
        obj->is_checkbox = true;
    }
    return obj;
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
        struct _lv_obj_t **link = &obj->parent->first_child;
        while (*link && *link != obj) {
            link = &(*link)->next_sibling;
        }
        if (*link == obj) {
            *link = obj->next_sibling;
        }
    }
    obj->in_use = false;
    obj->parent = NULL;
    obj->first_child = NULL;
    obj->next_sibling = NULL;
    obj->text[0] = '\0';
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

void lv_obj_set_width(lv_obj_t *obj, int32_t w)
{
    if (obj) {
        obj->width = w;
    }
}

void lv_obj_set_height(lv_obj_t *obj, int32_t h)
{
    if (obj) {
        obj->height = h;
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
    if (obj) {
        if ((selector & LV_PART_INDICATOR) != 0u) {
            obj->pad_all_indicator = pad;
        } else {
            obj->pad_all = pad;
        }
    }
}

void lv_obj_set_style_pad_top(lv_obj_t *obj, int32_t pad,
                              lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->pad_top = pad;
    }
}

void lv_obj_set_style_pad_bottom(lv_obj_t *obj, int32_t pad,
                                 lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->pad_bottom = pad;
    }
}

void lv_obj_set_style_pad_row(lv_obj_t *obj, int32_t pad,
                              lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->pad_row = pad;
    }
}

void lv_obj_set_style_pad_column(lv_obj_t *obj, int32_t pad,
                                 lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->pad_column = pad;
    }
}

void lv_obj_set_style_text_color(lv_obj_t *obj, lv_color_t color,
                                 lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->text_color = color;
    }
}

void lv_obj_set_style_text_font(lv_obj_t *obj, const lv_font_t *font,
                                lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->font = font;
    }
}

void lv_obj_set_style_text_line_space(lv_obj_t *obj, int32_t space,
                                      lv_style_selector_t selector)
{
    (void)obj;
    (void)space;
    (void)selector;
}

void lv_obj_set_style_text_align(lv_obj_t *obj, lv_text_align_t align,
                                 lv_style_selector_t selector)
{
    (void)selector;
    if (obj) {
        obj->text_align = align;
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

void lv_obj_set_flex_flow(lv_obj_t *obj, lv_flex_flow_t flow)
{
    if (obj) {
        obj->flex_flow = flow;
    }
}

void lv_obj_set_flex_align(lv_obj_t *obj, lv_flex_align_t main_place,
                           lv_flex_align_t cross_place,
                           lv_flex_align_t track_cross_place)
{
    (void)track_cross_place;
    if (obj) {
        obj->flex_align_main = main_place;
        obj->flex_align_cross = cross_place;
    }
}

void lv_label_set_long_mode(lv_obj_t *obj, lv_label_long_mode_t mode)
{
    if (obj) {
        obj->long_mode = mode;
    }
}

void lv_label_set_text(lv_obj_t *obj, const char *text)
{
    if (!obj) {
        return;
    }
    snprintf(obj->text, sizeof(obj->text), "%s", text ? text : "");
}

void lv_textarea_set_one_line(lv_obj_t *obj, bool en)
{
    (void)obj;
    (void)en;
}

void lv_textarea_set_password_mode(lv_obj_t *obj, bool en)
{
    if (obj) {
        obj->password_mode = en;
    }
}

void lv_textarea_set_placeholder_text(lv_obj_t *obj, const char *txt)
{
    (void)obj;
    (void)txt;
}

void lv_textarea_set_text(lv_obj_t *obj, const char *txt)
{
    if (!obj) {
        return;
    }
    snprintf(obj->text, sizeof(obj->text), "%s", txt ? txt : "");
}

void lv_checkbox_set_text(lv_obj_t *obj, const char *txt)
{
    if (!obj) {
        return;
    }
    snprintf(obj->text, sizeof(obj->text), "%s", txt ? txt : "");
}

void lv_obj_add_state(lv_obj_t *obj, lv_state_t state)
{
    if (obj) {
        obj->state |= state;
    }
}

void lv_obj_remove_state(lv_obj_t *obj, lv_state_t state)
{
    if (obj) {
        obj->state &= ~state;
    }
}

bool lv_obj_has_state(const lv_obj_t *obj, lv_state_t state)
{
    return obj && (obj->state & state) == state;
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
    for (size_t i = 0; i < TEST_LV_MAX_TIMERS; i++) {
        if (!s_lv_timers[i].in_use) {
            s_lv_timers[i].in_use = true;
            s_lv_timers[i].cb = timer_xcb;
            s_lv_timers[i].period = period;
            s_lv_timers[i].last_run = lv_tick_get();
            s_lv_timers[i].paused = false;
            s_lv_timers[i].user_data = user_data;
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

esp_err_t keyboard_gui_begin_transient_refresh(void)
{
    return ESP_OK;
}

void keyboard_gui_end_transient_refresh(void)
{
}

/* Password manager facade stubs for host tests. */
#define TEST_MAX_ENTRIES 16

static bool s_vault_initialized = true;
static pm_status_t s_probe_status = PM_OK;
static uint32_t s_unlock_delay_ms;
static uint32_t s_unlock_calls;
static uint32_t s_lock_calls;
static uint32_t s_setup_calls;
static uint32_t s_add_calls;
static uint32_t s_delete_calls;
static uint32_t s_type_calls;
static pm_status_t s_unlock_status = PM_OK;
static pm_status_t s_setup_status = PM_OK;
static pm_status_t s_add_status = PM_OK;
static pm_status_t s_delete_status = PM_OK;
static pm_status_t s_exists_status = PM_OK;
static pm_status_t s_count_status = PM_OK;
static pm_status_t s_list_status = PM_OK;
static pm_status_t s_type_status = PM_OK;
static uint32_t s_lockout_remaining;
static bool s_unlocked;
static pm_entry_t s_list_entries[TEST_MAX_ENTRIES];
static size_t s_list_count;
static char s_last_setup_local[PM_LOCAL_MAX_LEN + 1];
static size_t s_last_setup_local_len;
static char s_last_add_name[PM_NAME_MAX_LEN + 1];
static char s_last_add_password[PM_PASSWORD_MAX_LEN + 1];
static size_t s_last_add_password_len;
static size_t s_last_gen_length;
static uint8_t s_last_gen_mask;
static const char *s_stored_password = "secret12";
static pm_output_state_t s_output_state = PM_OUTPUT_IDLE;

static void reset_pm_stubs(void)
{
    s_vault_initialized = true;
    s_probe_status = PM_OK;
    s_unlock_delay_ms = 0;
    s_unlock_calls = 0;
    s_lock_calls = 0;
    s_setup_calls = 0;
    s_add_calls = 0;
    s_delete_calls = 0;
    s_type_calls = 0;
    s_unlock_status = PM_OK;
    s_setup_status = PM_OK;
    s_add_status = PM_OK;
    s_delete_status = PM_OK;
    s_exists_status = PM_OK;
    s_count_status = PM_OK;
    s_list_status = PM_OK;
    s_type_status = PM_OK;
    s_lockout_remaining = 0;
    s_unlocked = false;
    memset(s_list_entries, 0, sizeof(s_list_entries));
    s_list_count = 0;
    memset(s_last_setup_local, 0, sizeof(s_last_setup_local));
    s_last_setup_local_len = 0;
    memset(s_last_add_name, 0, sizeof(s_last_add_name));
    memset(s_last_add_password, 0, sizeof(s_last_add_password));
    s_last_add_password_len = 0;
    s_last_gen_length = 0;
    s_last_gen_mask = 0;
    s_stored_password = "secret12";
    s_output_state = PM_OUTPUT_IDLE;
}

static void set_list_entries(const char *const *names, size_t count)
{
    memset(s_list_entries, 0, sizeof(s_list_entries));
    s_list_count = count <= TEST_MAX_ENTRIES ? count : TEST_MAX_ENTRIES;
    for (size_t i = 0; i < s_list_count; i++) {
        snprintf(s_list_entries[i].name, sizeof(s_list_entries[i].name),
                 "%s", names[i]);
        s_list_entries[i].name_len = strlen(s_list_entries[i].name);
    }
}

static pm_status_t stub_exists(const char *name, size_t name_len, bool *exists)
{
    if (s_exists_status != PM_OK) {
        return s_exists_status;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_trim_name(name, name_len, &trimmed, &trimmed_len);
    *exists = false;
    for (size_t i = 0; i < s_list_count; i++) {
        if (pm_name_canonical_equal(s_list_entries[i].name,
                                    s_list_entries[i].name_len,
                                    trimmed, trimmed_len)) {
            *exists = true;
            break;
        }
    }
    return PM_OK;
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
    if (s_probe_status != PM_OK) {
        return s_probe_status;
    }
    if (initialized) {
        *initialized = s_vault_initialized;
    }
    return PM_OK;
}

pm_status_t password_manager_setup_local(const char *local_password, size_t local_len)
{
    s_setup_calls++;
    memset(s_last_setup_local, 0, sizeof(s_last_setup_local));
    size_t copy_len = local_len < PM_LOCAL_MAX_LEN ? local_len : PM_LOCAL_MAX_LEN;
    memcpy(s_last_setup_local, local_password, copy_len);
    s_last_setup_local[copy_len] = '\0';
    s_last_setup_local_len = local_len;
    if (s_setup_status == PM_OK) {
        s_vault_initialized = true;
        s_unlocked = true;
    }
    return s_setup_status;
}

pm_status_t password_manager_unlock(const char *local_password, size_t local_len)
{
    (void)local_password;
    (void)local_len;
    s_unlock_calls++;
    if (s_unlock_delay_ms > 0) {
        advance_ms(s_unlock_delay_ms);
    }
    if (s_unlock_status == PM_OK) {
        s_unlocked = true;
    }
    return s_unlock_status;
}

void password_manager_lock(void)
{
    s_lock_calls++;
    s_unlocked = false;
}

bool password_manager_is_unlocked(void)
{
    return s_unlocked;
}

uint32_t password_manager_lockout_remaining_s(void)
{
    return s_lockout_remaining;
}

pm_status_t password_manager_exists(const char *name, size_t name_len, bool *exists)
{
    /* Matches password_manager_exists()/pm_vault_exists(): metadata lookup
     * does not require an initialized vault; an uninitialized vault simply
     * has no matching record (PM_OK with *exists=false). */
    if (!exists) {
        return PM_ERR_INVALID_ARG;
    }
    return stub_exists(name, name_len, exists);
}

pm_status_t password_manager_add(const char *name, size_t name_len,
                                 const char *password, size_t password_len)
{
    s_add_calls++;
    memset(s_last_add_name, 0, sizeof(s_last_add_name));
    memset(s_last_add_password, 0, sizeof(s_last_add_password));
    size_t name_copy = name_len < PM_NAME_MAX_LEN ? name_len : PM_NAME_MAX_LEN;
    memcpy(s_last_add_name, name, name_copy);
    s_last_add_name[name_copy] = '\0';
    size_t pass_copy = password_len < PM_PASSWORD_MAX_LEN
                           ? password_len
                           : PM_PASSWORD_MAX_LEN;
    memcpy(s_last_add_password, password, pass_copy);
    s_last_add_password[pass_copy] = '\0';
    s_last_add_password_len = password_len;

    if (s_add_status != PM_OK) {
        return s_add_status;
    }
    if (pm_validate_name(name, name_len) != PM_OK) {
        return PM_ERR_NAME;
    }
    if (pm_name_is_reserved(name, name_len)) {
        return PM_ERR_RESERVED_NAME;
    }
    bool exists = false;
    pm_status_t st = stub_exists(name, name_len, &exists);
    if (st != PM_OK) {
        return st;
    }
    if (exists) {
        return PM_ERR_DUPLICATE_NAME;
    }
    if (pm_validate_password(password, password_len) != PM_OK) {
        return PM_ERR_PASSWORD;
    }
    if (s_list_count >= TEST_MAX_ENTRIES) {
        return PM_ERR_FULL;
    }
    pm_entry_t *entry = &s_list_entries[s_list_count++];
    memset(entry, 0, sizeof(*entry));
    size_t stored_len = name_len <= PM_NAME_MAX_LEN ? name_len : PM_NAME_MAX_LEN;
    memcpy(entry->name, name, stored_len);
    entry->name[stored_len] = '\0';
    entry->name_len = stored_len;
    return PM_OK;
}

pm_status_t password_manager_list(pm_entry_t *entries, size_t max_entries, size_t *count_out)
{
    if (s_list_status != PM_OK) {
        return s_list_status;
    }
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
    if (s_count_status != PM_OK) {
        return s_count_status;
    }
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
    if (!s_unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }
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
    s_delete_calls++;
    if (s_delete_status != PM_OK) {
        return s_delete_status;
    }
    if (!s_unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }
    for (size_t i = 0; i < s_list_count; i++) {
        if (s_list_entries[i].name_len == name_len &&
            memcmp(s_list_entries[i].name, name, name_len) == 0) {
            for (size_t j = i; j + 1u < s_list_count; j++) {
                s_list_entries[j] = s_list_entries[j + 1u];
            }
            s_list_count--;
            memset(&s_list_entries[s_list_count], 0,
                   sizeof(s_list_entries[s_list_count]));
            return PM_OK;
        }
    }
    return PM_ERR_NOT_FOUND;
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
    s_last_gen_length = length;
    s_last_gen_mask = enabled_mask;
    if (!out || out_size <= length) {
        return false;
    }
    if (length < PM_GEN_MIN_LEN || length > PM_GEN_MAX_LEN ||
        enabled_mask == 0u ||
        (enabled_mask & (uint8_t)~PM_CHARSET_ALL) != 0u) {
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
    s_type_calls++;
    return s_type_status;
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

static void goto_password_screen(const char *child_text)
{
    set_now_ms(1000);
    CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
    CHECK(current_menu_is("Main Menu"));

    struct menu_item *root = menu_state_get_current_menu();
    for (int i = 0; i < 8; i++) {
        if (root && root->focused_child &&
            strcmp(root->focused_child->text, "Passwords") == 0) {
            break;
        }
        set_now_ms(1100u + (uint32_t)i);
        CHECK(menu_state_process_event(INPUT_EVENT_ENCODER_CW, 0));
        root = menu_state_get_current_menu();
    }
    CHECK(root && root->focused_child &&
          strcmp(root->focused_child->text, "Passwords") == 0);

    set_now_ms(1200);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Passwords"));

    const char *children[] = {
        "Add Password", "Input Password", "Delete Password"
    };
    int target_index = -1;
    for (int i = 0; i < 3; i++) {
        if (strcmp(children[i], child_text) == 0) {
            target_index = i;
            break;
        }
    }
    CHECK(target_index >= 0);
    struct menu_item *pw_menu = menu_state_get_current_menu();
    for (int i = 0; i < 3; i++) {
        pw_menu = menu_state_get_current_menu();
        if (pw_menu && pw_menu->focused_child &&
            strcmp(pw_menu->focused_child->text, child_text) == 0) {
            break;
        }
        set_now_ms(1300u + (uint32_t)i);
        CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    }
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

static struct menu_item *current_pw_item(void)
{
    struct menu_item *item = menu_state_get_current_menu();
    CHECK(item && item->user_ctx);
    return item;
}

static void type_string(void *ctx, const char *text)
{
    while (*text) {
        CHECK(keyboard_gui_passwords_handle_input(ctx, INPUT_EVENT_KEYCODE, *text));
        text++;
    }
}

static void press_backspace_n(void *ctx, int count)
{
    for (int i = 0; i < count; i++) {
        CHECK(keyboard_gui_passwords_handle_input(ctx, INPUT_EVENT_BACKSPACE, 0));
    }
}

static void press_enter(void *ctx)
{
    CHECK(keyboard_gui_passwords_action(ctx) == ESP_OK);
}

static void press_enter_rejected(void *ctx)
{
    CHECK(keyboard_gui_passwords_action(ctx) == ESP_ERR_INVALID_STATE);
}

static bool press_menu_enter(void)
{
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    return menu_enter_feedback_is_active();
}

static void press_event(void *ctx, input_event_e event)
{
    CHECK(keyboard_gui_passwords_handle_input(ctx, event, 0));
}

static bool test_checkbox_is(const char *text, bool checked)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].is_checkbox &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i])) {
            bool is_checked =
                (s_lv_pool[i].state & (lv_state_t)LV_STATE_CHECKED) != 0u;
            if (is_checked == checked) {
                return true;
            }
        }
    }
    return false;
}

static bool test_visible_textarea_text_contains(const char *text, const char *needle)
{
    (void)text;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].is_textarea &&
            lv_obj_is_visible(&s_lv_pool[i]) &&
            strstr(s_lv_pool[i].text, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static bool test_visible_textarea_password_mode(const char *value, bool expected_mode)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].is_textarea &&
            lv_obj_is_visible(&s_lv_pool[i]) &&
            strcmp(s_lv_pool[i].text, value) == 0 &&
            s_lv_pool[i].password_mode == expected_mode) {
            return true;
        }
    }
    return false;
}

/* ASCII advance widths in px for LVGL 9's bundled Montserrat fonts, derived
 * from glyph_dsc[].adv_w via (adv_w + 8) >> 4. Summing advances without
 * kerning is conservative for the header status strings (kerning is zero or
 * negative after LVGL rounding for these characters) and matches the
 * measured bundled widths. */
static int test_montserrat_width(const uint8_t adv_px[95], const char *text)
{
    int width = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p < 32u || *p > 126u) {
            return -1;
        }
        width += adv_px[*p - 32u];
    }
    return width;
}

static int test_montserrat_8_width(const char *text)
{
    static const uint8_t adv_px[95] = {
        2, 2, 3, 6, 5, 7, 6, 2, 3, 3, 3, 5, 2, 3, 2, 3,
        5, 3, 5, 5, 5, 5, 5, 5, 5, 5, 2, 2, 5, 5, 5, 5,
        8, 6, 6, 6, 7, 5, 5, 6, 7, 3, 4, 6, 5, 8, 7, 7,
        6, 7, 6, 5, 5, 6, 6, 9, 5, 5, 5, 3, 3, 3, 5, 4,
        5, 5, 5, 5, 5, 5, 3, 6, 5, 2, 2, 5, 2, 8, 5, 5,
        5, 5, 3, 4, 3, 5, 5, 7, 4, 5, 4, 3, 2, 3, 5
    };
    return test_montserrat_width(adv_px, text);
}

static int test_montserrat_10_width(const char *text)
{
    static const uint8_t adv_px[95] = {
        3, 3, 4, 7, 6, 8, 7, 2, 3, 3, 4, 6, 2, 4, 2, 4,
        7, 4, 6, 6, 7, 6, 6, 6, 6, 6, 2, 2, 6, 6, 6, 6,
        10, 7, 8, 7, 8, 7, 6, 8, 8, 3, 5, 7, 6, 10, 8, 8,
        7, 8, 7, 6, 6, 8, 7, 11, 7, 7, 7, 3, 4, 3, 6, 5,
        6, 6, 7, 6, 7, 6, 4, 7, 7, 3, 3, 6, 3, 11, 7, 6,
        7, 7, 4, 5, 4, 7, 6, 9, 6, 6, 5, 4, 3, 4, 6
    };
    return test_montserrat_width(adv_px, text);
}

static bool test_visible_text_object_bg(const char *text, uint32_t expected)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i]) &&
            s_lv_pool[i].bg_opa == LV_OPA_COVER &&
            s_lv_pool[i].bg_color.value == expected) {
            return true;
        }
    }
    return false;
}

static bool test_checkbox_style_ok(const char *text)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].is_checkbox &&
            strcmp(s_lv_pool[i].text, text) == 0 &&
            lv_obj_is_visible(&s_lv_pool[i])) {
            return s_lv_pool[i].pad_all ==
                       (int32_t)PW_FORM_CHECKBOX_PAD_ALL_PX &&
                   s_lv_pool[i].pad_all_indicator == 0 &&
                   s_lv_pool[i].font == &lv_font_montserrat_8 &&
                   s_lv_pool[i].height ==
                       (int32_t)PW_FORM_CHECKBOX_HEIGHT_PX &&
                   s_lv_pool[i].height >=
                       (int32_t)PW_FORM_CHECKBOX_LINE_HEIGHT_PX +
                           2 * s_lv_pool[i].pad_all;
        }
    }
    return false;
}

static bool test_visible_button_label(const char *text)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use || !s_lv_pool[i].is_button ||
            !lv_obj_is_visible(&s_lv_pool[i])) {
            continue;
        }
        for (const struct _lv_obj_t *child = s_lv_pool[i].first_child;
             child; child = child->next_sibling) {
            if (child->is_label && lv_obj_is_visible(child) &&
                strcmp(child->text, text) == 0) {
                return true;
            }
        }
    }
    return false;
}

static struct _lv_obj_t *test_find_visible_label(const char *text)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].is_label &&
            lv_obj_is_visible(&s_lv_pool[i]) &&
            strcmp(s_lv_pool[i].text, text) == 0) {
            return &s_lv_pool[i];
        }
    }
    return NULL;
}

static bool test_label_font_height(const char *text, const lv_font_t *font,
                                   int32_t height)
{
    struct _lv_obj_t *label = test_find_visible_label(text);
    return label && label->font == font && label->height == height;
}

static size_t test_visible_textarea_font_height_count(const lv_font_t *font,
                                                      int32_t height)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].is_textarea &&
            lv_obj_is_visible(&s_lv_pool[i]) &&
            s_lv_pool[i].font == font &&
            s_lv_pool[i].height == height) {
            count++;
        }
    }
    return count;
}

static bool test_visible_confirm_card_ok(const char *text)
{
    struct _lv_obj_t *label = test_find_visible_label(text);
    if (!label || !label->parent || !label->parent->parent) {
        return false;
    }
    struct _lv_obj_t *card = label->parent->parent;
    return label->font == &lv_font_montserrat_10 &&
           label->height == (int32_t)PW_CARD_LINE_HEIGHT_PX &&
           card->height == (int32_t)PW_CONFIRM_CARD_HEIGHT_PX &&
           card->height >= label->height + 2 * (int32_t)PW_CARD_BORDER_PX +
                                2 * (int32_t)PW_TEXT_TARGET_PAD_Y_PX;
}

static bool test_visible_message_card_ok(const char *text)
{
    struct _lv_obj_t *label = test_find_visible_label(text);
    if (!label || !label->parent || !label->parent->parent) {
        return false;
    }
    struct _lv_obj_t *card = label->parent->parent;
    return label->font == &lv_font_montserrat_10 &&
           label->height == (int32_t)PW_CARD_LINE_HEIGHT_PX &&
           card->height == (int32_t)PW_MESSAGE_CARD_HEIGHT_PX &&
           card->height >= label->height + 2 * (int32_t)PW_CARD_BORDER_PX +
                                2 * (int32_t)PW_TEXT_TARGET_PAD_Y_PX;
}

static bool test_title_widths_fit(void)
{
    static const char *const titles[] = {
        "Passwords", "Add Password", "Input Password",
        "Select Password", "Delete Password"
    };
    for (size_t i = 0; i < sizeof(titles) / sizeof(titles[0]); i++) {
        int width = test_montserrat_10_width(titles[i]);
        if (width <= 0 || width > (int)PW_HEADER_TITLE_WIDTH_PX) {
            return false;
        }
    }
    return true;
}

static bool test_field_row_font_fit(const char *label_text)
{
    struct _lv_obj_t *label = test_find_visible_label(label_text);
    if (!label || !label->parent || !label->parent->parent) {
        return false;
    }
    bool compact = strcmp(label_text, "Name:") == 0;
    const lv_font_t *font = compact ? &lv_font_montserrat_8
                                    : &lv_font_montserrat_10;
    int32_t line_height = compact ? (int32_t)PW_FORM_NAME_LINE_HEIGHT_PX
                                  : (int32_t)PW_FIELD_LINE_HEIGHT_PX;
    if (label->font != font || label->height != line_height ||
        label->parent->height < line_height) {
        return false;
    }
    struct _lv_obj_t *row = label->parent->parent;
    for (struct _lv_obj_t *child = row->first_child; child;
         child = child->next_sibling) {
        if (child == label->parent || child->is_label) {
            continue;
        }
        if (child->border_width <= 0) {
            continue;
        }
        if (child->height < line_height +
                                   2 * (int32_t)PW_FIELD_BORDER_PX +
                                   2 * (int32_t)PW_TEXT_TARGET_PAD_Y_PX) {
            continue;
        }
        for (struct _lv_obj_t *value = child->first_child; value;
             value = value->next_sibling) {
            if (value->is_textarea) {
                return value->font == font && value->height == line_height;
            }
        }
    }
    return false;
}

static bool test_list_row_card(const char *name, bool selected, bool muted)
{
    struct _lv_obj_t *label = test_find_visible_label(name);
    if (!label || !label->parent || !label->parent->parent) {
        return false;
    }
    struct _lv_obj_t *inner = label->parent;
    struct _lv_obj_t *row = inner->parent;
    uint32_t expected_bg = selected ? 0x0080FFu : 0x202020u;
    uint32_t expected_border = selected ? 0xFFFFFFu : 0x404040u;
    uint32_t expected_accent = selected ? 0xFFFFFFu
                                        : (muted ? 0x808080u : 0x00AAFFu);
    uint32_t expected_text = muted ? 0x808080u : 0xFFFFFFu;
    if (row->radius < 4 || row->border_width <= 0 ||
        row->width != (int32_t)PW_CONTENT_WIDTH_PX ||
        row->height != (int32_t)PW_LIST_ROW_HEIGHT_PX ||
        row->bg_opa != LV_OPA_COVER ||
        row->bg_color.value != expected_bg ||
        row->border_color.value != expected_border ||
        inner->pad_column < (int32_t)PW_LIST_ROW_INNER_GAP_PX ||
        label->font != &lv_font_montserrat_10 ||
        label->height != (int32_t)PW_LIST_ROW_LINE_HEIGHT_PX ||
        label->text_color.value != expected_text) {
        return false;
    }
    bool accent_ok = false;
    bool cue_ok = false;
    for (struct _lv_obj_t *child = inner->first_child; child;
         child = child->next_sibling) {
        if (child == label) {
            continue;
        }
        if (!child->is_label && child->bg_opa == LV_OPA_COVER &&
            child->width == (int32_t)PW_LIST_ROW_ACCENT_WIDTH_PX &&
            child->height == (int32_t)PW_LIST_ROW_ACCENT_HEIGHT_PX &&
            child->bg_color.value == expected_accent) {
            accent_ok = true;
        }
        if (child->is_label && strcmp(child->text, ">") == 0) {
            bool cue_font_ok =
                child->font == &lv_font_montserrat_10 &&
                child->height == (int32_t)PW_LIST_ROW_LINE_HEIGHT_PX;
            if (muted) {
                cue_ok = cue_font_ok &&
                         (child->flags & LV_OBJ_FLAG_HIDDEN) != 0u;
            } else {
                cue_ok = cue_font_ok && lv_obj_is_visible(child) &&
                         child->text_color.value ==
                             (selected ? 0xFFFFFFu : 0x808080u);
            }
        }
    }
    return accent_ok && cue_ok;
}

static bool test_unlock_stack_geometry(const char *error_text)
{
    struct _lv_obj_t *field_label = test_find_visible_label("Local password");
    struct _lv_obj_t *error_label = test_find_visible_label(error_text);
    if (!field_label || !error_label || !field_label->parent ||
        !field_label->parent->parent || !field_label->parent->parent->parent) {
        return false;
    }
    struct _lv_obj_t *field_row = field_label->parent->parent;
    struct _lv_obj_t *content = field_row->parent;
    if (error_label->parent != content ||
        content->height != (int32_t)PW_CONTENT_HEIGHT_PX ||
        content->pad_row != (int32_t)PW_FIELD_ROW_GAP_PX ||
        field_row->height != (int32_t)PW_FIELD_ROW_HEIGHT_PX ||
        error_label->height != (int32_t)PW_INLINE_ERROR_HEIGHT_PX ||
        error_label->font != &lv_font_montserrat_8 ||
        error_label->pad_top != (int32_t)PW_INLINE_ERROR_PAD_Y_PX ||
        error_label->pad_bottom != (int32_t)PW_INLINE_ERROR_PAD_Y_PX) {
        return false;
    }
    int total = field_row->height + content->pad_row + error_label->height;
    return total == (int)PW_AUTH_WITH_ERROR_HEIGHT_PX &&
           total <= (int)PW_CONTENT_HEIGHT_PX;
}

static bool test_local_stack_geometry(const char *name_text,
                                      const char *error_text)
{
    struct _lv_obj_t *name_label = test_find_visible_label(name_text);
    struct _lv_obj_t *field_label = test_find_visible_label("Local password");
    struct _lv_obj_t *error_label = test_find_visible_label(error_text);
    if (!name_label || !field_label || !error_label ||
        !name_label->parent || !name_label->parent->parent ||
        !field_label->parent || !field_label->parent->parent) {
        return false;
    }
    struct _lv_obj_t *name_card = name_label->parent->parent;
    struct _lv_obj_t *field_row = field_label->parent->parent;
    struct _lv_obj_t *content = name_card->parent;
    if (!content || field_row->parent != content ||
        error_label->parent != content ||
        content->width != (int32_t)PW_CONTENT_WIDTH_PX ||
        content->height != (int32_t)PW_CONTENT_HEIGHT_PX ||
        content->pad_row != (int32_t)PW_INPUT_LOCAL_GAP_PX ||
        name_card->width != (int32_t)PW_NAME_CARD_WIDTH_PX ||
        name_card->height != (int32_t)PW_NAME_CARD_HEIGHT_PX ||
        field_row->width != (int32_t)PW_CONTENT_WIDTH_PX ||
        field_row->height != (int32_t)PW_FIELD_ROW_HEIGHT_PX ||
        error_label->width != (int32_t)PW_CONTENT_WIDTH_PX ||
        error_label->height != (int32_t)PW_INLINE_ERROR_HEIGHT_PX ||
        error_label->font != &lv_font_montserrat_8 ||
        error_label->pad_top != (int32_t)PW_INLINE_ERROR_PAD_Y_PX ||
        error_label->pad_bottom != (int32_t)PW_INLINE_ERROR_PAD_Y_PX ||
        name_label->font != &lv_font_montserrat_10 ||
        name_label->height != (int32_t)PW_CARD_LINE_HEIGHT_PX) {
        return false;
    }
    int total = name_card->height + content->pad_row +
                field_row->height + content->pad_row + error_label->height;
    return total == (int)PW_INPUT_LOCAL_HEIGHT_PX &&
           total <= (int)PW_CONTENT_HEIGHT_PX;
}

static bool test_field_row_separated(const char *label_text, bool focused)
{
    struct _lv_obj_t *label = test_find_visible_label(label_text);
    if (!label || !label->parent || !label->parent->parent) {
        return false;
    }
    struct _lv_obj_t *cell = label->parent;
    struct _lv_obj_t *row = cell->parent;
    if (row->bg_opa == LV_OPA_COVER || row->border_width != 0 ||
        row->pad_column < 4 ||
        cell->bg_opa != LV_OPA_COVER ||
        cell->bg_color.value != 0x202020u ||
        label->text_color.value != 0x808080u) {
        return false;
    }
    for (struct _lv_obj_t *child = row->first_child; child;
         child = child->next_sibling) {
        if (child == cell || child->is_label) {
            continue;
        }
        if (child->border_width <= 0 || child->bg_opa != LV_OPA_COVER) {
            continue;
        }
        uint32_t expected_border = focused ? 0x00AAFFu : 0x404040u;
        uint32_t expected_bg = focused ? 0x404040u : 0x333333u;
        return child->border_color.value == expected_border &&
               child->bg_color.value == expected_bg &&
               child->bg_color.value != cell->bg_color.value;
    }
    return false;
}

static bool test_no_footer_hints_visible(void)
{
    static const char *forbidden[] = {
        "Enter:", "Esc:", "Up/Dn", "Tab:", "Backspace:", "Enter: ", "Esc: "
    };
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use || s_lv_pool[i].text[0] == '\0' ||
            !lv_obj_is_visible(&s_lv_pool[i])) {
            continue;
        }
        for (size_t j = 0; j < sizeof(forbidden) / sizeof(forbidden[0]); j++) {
            if (strstr(s_lv_pool[i].text, forbidden[j]) != NULL) {
                return false;
            }
        }
    }
    return true;
}

static bool test_only_compact_mode_buttons_visible(void)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use || !s_lv_pool[i].is_button ||
            !lv_obj_is_visible(&s_lv_pool[i])) {
            continue;
        }
        count++;
        if (s_lv_pool[i].width != (int32_t)PW_FORM_MODE_SEG_WIDTH_PX ||
            s_lv_pool[i].height != (int32_t)PW_FORM_MODE_SEG_HEIGHT_PX ||
            s_lv_pool[i].width >= (int32_t)PW_CONTENT_WIDTH_PX ||
            !s_lv_pool[i].parent ||
            s_lv_pool[i].parent->pad_column != (int32_t)PW_FORM_MODE_GAP_PX) {
            return false;
        }
        bool label_ok = false;
        for (const struct _lv_obj_t *child = s_lv_pool[i].first_child;
             child; child = child->next_sibling) {
            if (child->is_label &&
                (strcmp(child->text, "Generate") == 0 ||
                 strcmp(child->text, "Manual") == 0)) {
                int32_t border = s_lv_pool[i].border_width;
                int32_t interior = s_lv_pool[i].height - 2 * border;
                bool border_ok =
                    border == 0 ||
                    border == (int32_t)PW_FORM_MODE_FOCUS_BORDER_PX;
                bool padding_ok =
                    border == 0
                        ? interior >=
                              child->height +
                                  2 * (int32_t)PW_TEXT_TARGET_PAD_Y_PX
                        : interior ==
                                  (int32_t)
                                      PW_FORM_MODE_FOCUS_CONTENT_HEIGHT_PX &&
                              interior >= child->height + 2;
                label_ok =
                    child->font == &lv_font_montserrat_8 &&
                    child->height == (int32_t)PW_FORM_MODE_LINE_HEIGHT_PX &&
                    border_ok && padding_ok;
            }
        }
        if (!label_ok) {
            return false;
        }
    }
    return count == 2u;
}

static bool test_no_action_buttons_visible(void)
{
    return !test_visible_button_label("Add password") &&
           !test_visible_button_label("Save") &&
           !test_visible_button_label("Add") &&
           !test_visible_button_label("Unlock") &&
           !test_visible_button_label("Cancel") &&
           !test_visible_button_label("Continue") &&
           !test_visible_button_label("Delete");
}

/* LVGL renders password-mode lv_textarea text as LV_SYMBOL_BULLET glyphs;
 * the host stub keeps the raw widget value. Assert password_mode plus the
 * underlying placeholder length (one '*' per entered byte, no caret). */
static int test_count_visible_masked_textareas_with_value_len(size_t expected_len)
{
    int count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use || !s_lv_pool[i].is_textarea ||
            !s_lv_pool[i].password_mode ||
            !lv_obj_is_visible(&s_lv_pool[i]) ||
            strlen(s_lv_pool[i].text) != expected_len) {
            continue;
        }
        bool placeholder = true;
        for (size_t j = 0; j < expected_len; j++) {
            if (s_lv_pool[i].text[j] != '*') {
                placeholder = false;
                break;
            }
        }
        if (placeholder) {
            count++;
        }
    }
    return count;
}

static bool test_visible_masked_textarea_value_len(size_t expected_len)
{
    return test_count_visible_masked_textareas_with_value_len(expected_len) > 0;
}

static void switch_password_child(const char *target)
{
    for (int i = 0; i < 3; i++) {
        struct menu_item *cur = menu_state_get_current_menu();
        if (cur && cur->text && strcmp(cur->text, "Passwords") == 0) {
            break;
        }
        CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    }
    CHECK(current_menu_is("Passwords"));
    bool found = false;
    for (int i = 0; i < 3; i++) {
        struct menu_item *pw = menu_state_get_current_menu();
        if (pw && pw->focused_child &&
            strcmp(pw->focused_child->text, target) == 0) {
            found = true;
            break;
        }
        CHECK(menu_state_process_event(INPUT_EVENT_RIGHT_ARROW, 0));
    }
    CHECK(found);
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is(target));
}

static void test_add_unlock_render_refreshes_after_slow_action(void)
{
    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");
    /* Browsing the Add form never prompts for the local password. */
    CHECK(test_visible_text_contains("Name:"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_unlock_calls == 0);
    CHECK(s_setup_calls == 0);
    CHECK(test_only_compact_mode_buttons_visible());
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(test_field_row_separated("Name:", true));
    CHECK(test_field_row_font_fit("Name:"));
    CHECK(test_visible_textarea_font_height_count(
              &lv_font_montserrat_8,
              (int32_t)PW_FORM_NAME_LINE_HEIGHT_PX) == 1u);
    CHECK(test_visible_textarea_font_height_count(
              &lv_font_montserrat_10, (int32_t)PW_FIELD_LINE_HEIGHT_PX) == 0u);
    CHECK(test_label_font_height("Add Password", &lv_font_montserrat_10,
                                 (int32_t)PW_HEADER_TITLE_LINE_HEIGHT_PX));
    CHECK(test_label_font_height("Name:", &lv_font_montserrat_8,
                                 (int32_t)PW_FORM_NAME_LINE_HEIGHT_PX));
    CHECK(test_label_font_height("Length 16", &lv_font_montserrat_10,
                                 (int32_t)PW_FORM_LENGTH_LINE_HEIGHT_PX));
    CHECK(test_title_widths_fit());

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    set_now_ms(100000);
    press_enter(item->user_ctx); /* Enter submits the form -> auth needed */
    CHECK(s_add_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(test_field_row_separated("Local password", true));
    CHECK(test_field_row_font_fit("Local password"));
    CHECK(test_visible_textarea_font_height_count(
              &lv_font_montserrat_10, (int32_t)PW_FIELD_LINE_HEIGHT_PX) == 1u);
    CHECK(test_visible_textarea_font_height_count(
              &lv_font_montserrat_8,
              (int32_t)PW_FORM_NAME_LINE_HEIGHT_PX) == 0u);

    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(test_visible_masked_textarea_value_len(8));

    /* Invoke the action directly (no event completion touch) with a slow
     * PBKDF2-like unlock to prove the render completion refreshes activity. */
    set_now_ms(100000);
    s_unlock_delay_ms = 4900;
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(s_unlock_calls == 1);
    CHECK(s_add_calls == 1);
    CHECK(s_now_us / 1000 == 104900);
    CHECK(test_visible_text_contains("Saved: site"));
    CHECK(test_visible_text_contains("Saved"));
    CHECK(test_no_footer_hints_visible());
    check_timeout_after(104900, "Add Password");
    CHECK(s_lock_calls >= 1);
    CHECK(!password_manager_is_unlocked());
}

static void test_input_select_to_local_render_refresh(void)
{
    reset_pm_stubs();
    const char *names[] = {"beta"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    CHECK(test_visible_text_contains("beta"));
    CHECK(test_list_row_card("beta", true, false));
    CHECK(test_visible_text_contains("1/1"));
    CHECK(test_no_footer_hints_visible());

    struct menu_item *item = current_pw_item();
    set_now_ms(200000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(test_visible_text_contains("Name: beta"));
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_field_row_separated("Local password", true));
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(test_visible_textarea_password_mode("********", true));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    check_timeout_after(200000, "Input Password");
}

static void test_delete_select_to_confirm_render_refresh(void)
{
    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    /* Delete opens its selection list without auth. */
    CHECK(test_visible_text_contains("alpha"));
    CHECK(test_list_row_card("alpha", true, false));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_unlock_calls == 0);
    CHECK(test_no_footer_hints_visible());

    struct menu_item *item = current_pw_item();
    set_now_ms(300000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(s_unlock_calls == 0);
    CHECK(test_visible_text_contains("Local password") == false);

    /* Confirm Delete -> auth prompt; after reload render timeout refreshes. */
    set_now_ms(400000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(s_unlock_calls == 1);
    CHECK(s_delete_calls == 1);
    CHECK(s_list_count == 0);
    check_timeout_after(400000, "Delete Password");
    CHECK(s_lock_calls >= 1);
}

static void test_typing_pause_and_poll_completion_refresh(void)
{
    reset_pm_stubs();
    const char *names[] = {"beta"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");

    struct menu_item *item = current_pw_item();

    /* Select entry -> local password prompt. */
    set_now_ms(500000);
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    type_string(item->user_ctx, "aaaaaaaa");

    /* Enter -> unlock/get/queue typing job. */
    set_now_ms(510000);
    s_output_state = PM_OUTPUT_TYPING;
    CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_OK);
    CHECK(keyboard_gui_passwords_is_typing());
    CHECK(test_visible_text_contains("Typing beta to host..."));
    CHECK(test_visible_text_contains("Please wait"));
    CHECK(test_no_footer_hints_visible());

    /* While typing, no completion poll yet. */
    set_now_ms(520000);
    keyboard_gui_passwords_poll();
    CHECK(keyboard_gui_passwords_is_typing());

    /* Completion poll refreshes timeout from when the result screen renders. */
    s_output_state = PM_OUTPUT_SUCCESS;
    set_now_ms(530000);
    keyboard_gui_passwords_poll();
    CHECK(!keyboard_gui_passwords_is_typing());
    CHECK(test_visible_text_contains("Typed beta to host"));
    CHECK(test_visible_text_contains("Done"));
    check_timeout_after(530000, "Input Password");
}

static void test_local_setup_two_fields_inline_mismatch_and_success(void)
{
    reset_pm_stubs();
    s_vault_initialized = false;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    /* Add opens the form first; uninitialized setup is deferred to Save. */
    CHECK(test_visible_text_contains("Name:"));
    CHECK(!test_visible_text_contains("Add password"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_only_compact_mode_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(!test_visible_text_contains("Confirm password"));
    CHECK(s_setup_calls == 0);

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    /* Enter submits the form; the uninitialized vault opens setup. */
    press_enter(item->user_ctx);
    CHECK(!test_visible_text_contains("Vault not set up"));

    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_visible_text_contains("Confirm password"));
    CHECK(test_field_row_separated("Local password", true));
    CHECK(test_field_row_separated("Confirm password", false));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(s_setup_calls == 0);

    /* Tab/arrow switches the active field between the two same-screen rows. */
    press_event(item->user_ctx, INPUT_EVENT_TAB);
    CHECK(test_field_row_separated("Local password", false));
    CHECK(test_field_row_separated("Confirm password", true));
    press_event(item->user_ctx, INPUT_EVENT_TAB);
    CHECK(test_field_row_separated("Local password", true));
    CHECK(test_field_row_separated("Confirm password", false));

    /* Too-short local password is rejected inline without setup. */
    type_string(item->user_ctx, "short");
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Use 8-64 chars, no spaces"));
    CHECK(s_setup_calls == 0);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_visible_text_contains("Confirm password"));

    press_backspace_n(item->user_ctx, 5);
    type_string(item->user_ctx, "secret12");
    CHECK(test_visible_textarea_password_mode("********", true));
    CHECK(test_visible_masked_textarea_value_len(8));
    press_enter(item->user_ctx);
    CHECK(test_field_row_separated("Confirm password", true));

    type_string(item->user_ctx, "secret13");
    CHECK(test_visible_text_contains("Mismatch"));
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Passwords do not match"));
    CHECK(s_setup_calls == 0);
    /* Both fields keep their masked contents for correction. */
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_visible_text_contains("Confirm password"));
    CHECK(test_count_visible_masked_textareas_with_value_len(8) >= 2);

    press_backspace_n(item->user_ctx, 1);
    type_string(item->user_ctx, "2");
    CHECK(test_visible_text_contains("Match"));
    press_enter(item->user_ctx);
    CHECK(s_setup_calls == 1);
    CHECK(strcmp(s_last_setup_local, "secret12") == 0);
    CHECK(s_last_setup_local_len == 8);
    /* Setup unlocked the vault and the pending Save completed immediately. */
    CHECK(s_add_calls == 1);
    CHECK(strcmp(s_last_add_name, "site") == 0);
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    CHECK(test_visible_text_contains("Saved: site"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(!test_visible_text_contains("Confirm password"));
    CHECK(!test_any_text_contains("secret12"));
}

static void test_add_form_generate_length_and_charset(void)
{
    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    CHECK(test_visible_text_contains("Name:"));
    CHECK(test_visible_textarea_text_contains(NULL, "|"));
    CHECK(test_visible_text_contains("Generate"));
    CHECK(test_visible_text_contains("Manual"));
    CHECK(test_visible_button_label("Generate"));
    CHECK(test_visible_button_label("Manual"));
    CHECK(test_only_compact_mode_buttons_visible());
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(!test_visible_text_contains("Add password"));
    CHECK(test_checkbox_is("Upper", true));
    CHECK(test_checkbox_is("Lower", true));
    CHECK(test_checkbox_is("Digit", true));
    CHECK(test_checkbox_is("Symbol", true));
    CHECK(test_checkbox_style_ok("Upper"));
    CHECK(test_checkbox_style_ok("Lower"));
    CHECK(test_checkbox_style_ok("Digit"));
    CHECK(test_checkbox_style_ok("Symbol"));
    CHECK(test_visible_text_contains("Length 16"));
    CHECK(test_field_row_separated("Name:", true));
    CHECK(s_unlock_calls == 0);
    CHECK(s_add_calls == 0);

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    CHECK(test_visible_textarea_text_contains(NULL, "site|"));
    CHECK(test_visible_textarea_password_mode("site|", false));
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Mode */

    /* Focus on Mode is drawn on the selected segment itself, distinct from
     * the segment's selected accent background. */
    CHECK(test_visible_text_parent_border("Generate", 0xFFFFFF));
    CHECK(test_visible_text_parent_border_width(
        "Generate", (int32_t)PW_FORM_MODE_FOCUS_BORDER_PX));
    CHECK(test_visible_text_parent_border_width("Manual", 0));
    CHECK(test_visible_text_parent_bg("Generate", 0x00AAFF));
    CHECK(!test_visible_text_parent_border("Manual", 0xFFFFFF));
    CHECK(test_visible_text_parent_bg("Manual", 0x333333));

    /* Space on a non-checkbox control must neither toggle mode nor submit. */
    CHECK(keyboard_gui_passwords_handle_input(item->user_ctx,
                                              INPUT_EVENT_KEYCODE, ' '));
    CHECK(test_visible_text_contains("Name:"));
    CHECK(test_visible_text_contains("Upper"));
    CHECK(test_visible_text_parent_bg("Generate", 0x00AAFF));
    CHECK(s_add_calls == 0);
    CHECK(s_unlock_calls == 0);

    /* Left/Right on Mode toggles Generate/Manual while preserving state. */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW);
    CHECK(test_visible_text_exact("Password"));
    CHECK(!test_visible_text_contains("Upper"));
    CHECK(!test_visible_text_contains("Length 16"));
    CHECK(test_visible_text_parent_border("Manual", 0xFFFFFF));
    CHECK(test_visible_text_parent_border_width(
        "Manual", (int32_t)PW_FORM_MODE_FOCUS_BORDER_PX));
    CHECK(test_visible_text_parent_border_width("Generate", 0));
    CHECK(test_visible_text_parent_bg("Manual", 0x00AAFF));
    CHECK(!test_visible_text_parent_border("Generate", 0xFFFFFF));
    CHECK(test_visible_text_parent_bg("Generate", 0x333333));
    press_event(item->user_ctx, INPUT_EVENT_LEFT_ARROW);
    CHECK(test_checkbox_is("Upper", true));
    CHECK(test_visible_text_contains("Length 16"));
    CHECK(test_visible_text_parent_border("Generate", 0xFFFFFF));
    CHECK(!test_visible_text_parent_border("Manual", 0xFFFFFF));

    /* Move from Mode through the four checkboxes. Selection stays accent but
     * the focus border leaves the Generate segment. */
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Upper */
    CHECK(test_visible_text_parent_bg("Generate", 0x00AAFF));
    CHECK(!test_visible_text_parent_border("Generate", 0xFFFFFF));
    CHECK(test_visible_text_parent_border_width("Generate", 0));
    CHECK(test_visible_text_parent_border_width("Manual", 0));
    /* Space toggles a focused checkbox just like Left/Right. */
    CHECK(keyboard_gui_passwords_handle_input(item->user_ctx,
                                              INPUT_EVENT_KEYCODE, ' '));
    CHECK(test_checkbox_is("Upper", false));
    CHECK(test_visible_text_object_bg("Upper", 0x0080FF));

    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Lower */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW);
    CHECK(test_checkbox_is("Lower", false));

    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Digits */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW);
    CHECK(test_checkbox_is("Digit", false));

    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Symbols */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW);
    CHECK(test_visible_text_contains("Keep at least one set"));
    CHECK(test_checkbox_is("Symbol", true));

    /* Length selector: Left/Right changes 8..64 (clamped in policy). */
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Length */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW);
    CHECK(test_visible_text_contains("Length 17"));
    press_event(item->user_ctx, INPUT_EVENT_LEFT_ARROW);
    CHECK(test_visible_text_contains("Length 16"));
    for (int i = 0; i < 4; i++) {
        press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW);
    }
    CHECK(test_visible_text_contains("Length 20"));

    /* Enter submits the whole form; auth is deferred until this point. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(s_add_calls == 0);
    CHECK(s_unlock_calls == 0);
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(test_visible_masked_textarea_value_len(8));
    press_enter(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(s_last_gen_length == 20);
    CHECK(s_last_gen_mask == PM_CHARSET_SYMBOLS);
    CHECK(s_add_calls == 1);
    CHECK(strcmp(s_last_add_name, "site") == 0);
    CHECK(s_last_add_password_len == 20);
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    CHECK(test_visible_text_contains("Saved: site"));
    CHECK(test_visible_message_card_ok("Saved: site"));
    CHECK(!test_any_text_contains("aaaaaaaa"));

    /* Done -> fresh form while visit auth remains unlocked (no prompt/lock). */
    press_enter(item->user_ctx);
    CHECK(s_lock_calls == 0);
    CHECK(test_visible_text_contains("Name:"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(password_manager_is_unlocked());
}

static void test_add_form_manual_and_name_validation(void)
{
    reset_pm_stubs();
    const char *names[] = {"Beta"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");
    CHECK(s_unlock_calls == 0);

    struct menu_item *item = current_pw_item();

    /* Name validation inline. */
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Name 1-15 printable"));
    type_string(item->user_ctx, "  meta  ");
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Name meta is reserved"));
    CHECK(s_add_calls == 0);

    press_backspace_n(item->user_ctx, 8);
    type_string(item->user_ctx, "beta");
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Name already exists"));
    CHECK(s_add_calls == 0);

    press_backspace_n(item->user_ctx, 4);
    type_string(item->user_ctx, "ok");
    CHECK(!test_visible_text_contains("Name already exists"));

    /* Move to Mode and switch to Manual with Right arrow. */
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Mode */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW); /* Manual */
    CHECK(test_visible_text_exact("Password"));
    CHECK(!test_visible_text_contains("Upper"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_field_row_font_fit("Password"));
    CHECK(test_visible_textarea_font_height_count(
              &lv_font_montserrat_10, (int32_t)PW_FIELD_LINE_HEIGHT_PX) == 1u);
    CHECK(test_visible_textarea_font_height_count(
              &lv_font_montserrat_8,
              (int32_t)PW_FORM_NAME_LINE_HEIGHT_PX) == 1u);
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Manual field */
    CHECK(test_field_row_separated("Password", true));

    type_string(item->user_ctx, "short");
    CHECK(test_visible_textarea_password_mode("*****", true));
    CHECK(test_visible_masked_textarea_value_len(5));
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Password 8-64 no spaces"));
    CHECK(s_add_calls == 0);
    CHECK(test_field_row_separated("Password", true));

    type_string(item->user_ctx, "123");
    CHECK(test_visible_masked_textarea_value_len(8));
    press_enter(item->user_ctx); /* Enter submits the valid Manual form */
    /* Save prompts for local auth before writing. */
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    CHECK(s_add_calls == 0);
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(s_add_calls == 1);
    CHECK(strcmp(s_last_add_name, "ok") == 0);
    CHECK(strcmp(s_last_add_password, "short123") == 0);
    CHECK(s_last_add_password_len == 8);
    CHECK(s_lock_calls == 0);
    CHECK(test_visible_text_contains("Saved: ok"));
    CHECK(!test_any_text_contains("short123"));
    CHECK(!test_any_text_contains("aaaaaaaa"));
}

static void test_continuous_delete_flow(void)
{
    reset_pm_stubs();
    const char *names[] = {"alpha", "beta"};
    set_list_entries(names, 2);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    /* Delete opens the record list without any auth prompt. */
    CHECK(test_visible_text_exact("alpha"));
    CHECK(test_visible_text_exact("beta"));
    CHECK(test_list_row_card("alpha", true, false));
    CHECK(test_list_row_card("beta", false, false));
    CHECK(test_visible_text_contains("1/2"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(test_no_footer_hints_visible());
    CHECK(s_unlock_calls == 0);

    struct menu_item *item = current_pw_item();

    /* Select alpha -> confirm panel, still no auth. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
    CHECK(s_unlock_calls == 0);

    /* Backspace cancels the confirmation without deleting or locking. */
    press_event(item->user_ctx, INPUT_EVENT_BACKSPACE);
    CHECK(s_delete_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(s_lock_calls == 0);
    CHECK(test_visible_text_exact("alpha"));
    CHECK(test_list_row_card("alpha", true, false));

    /* Select alpha again, then Escape cancels the confirm state. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Delete Password"));
    CHECK(s_delete_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(s_lock_calls == 0);
    CHECK(test_visible_text_exact("alpha"));
    CHECK(test_list_row_card("alpha", true, false));

    /* Confirm Delete -> auth prompt (session still locked). Deleting with a
     * storage failure stays inline in the confirmation and keeps the
     * now-unlocked session. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Delete alpha?"));
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    CHECK(s_unlock_calls == 0);
    CHECK(s_delete_calls == 0);
    s_delete_status = PM_ERR_STORAGE;
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter_rejected(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(s_delete_calls == 1);
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(test_visible_text_contains("Storage error"));
    CHECK(s_lock_calls == 0);
    s_delete_status = PM_OK;

    /* Delete alpha directly now that the visit session is unlocked. */
    press_enter(item->user_ctx);
    CHECK(s_delete_calls == 2);
    CHECK(s_unlock_calls == 1);
    CHECK(s_lock_calls == 0);
    CHECK(s_list_count == 1);
    CHECK(!test_visible_text_exact("alpha"));
    CHECK(test_visible_text_exact("beta"));
    CHECK(test_visible_text_contains("Deleted alpha"));
    CHECK(test_list_row_card("beta", true, false));

    /* Delete beta without re-entering the local password -> empty state. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Delete beta?"));
    press_enter(item->user_ctx);
    CHECK(s_delete_calls == 3);
    CHECK(s_unlock_calls == 1);
    CHECK(s_lock_calls == 0);
    CHECK(s_list_count == 0);
    CHECK(test_visible_text_contains("No saved passwords"));
    CHECK(test_list_row_card("No saved passwords", false, true));
    CHECK(test_visible_text_contains("Deleted beta"));

    /* Enter on the empty list preserves the deletion status. */
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_contains("Deleted beta"));
    CHECK(s_delete_calls == 3);

    /* Esc back to the Passwords submenu keeps the visit auth unlocked. */
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Passwords"));
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    CHECK(!test_visible_text_exact("Local password"));

    /* Leaving the Password menu (Passwords -> Main Menu) locks the vault. */
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Main Menu"));
    CHECK(s_lock_calls == 1);
    CHECK(s_unlock_calls == 1);
    CHECK(!password_manager_is_unlocked());
}

static void test_input_list_empty_error_and_paging(void)
{
    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    CHECK(test_visible_text_contains("No saved passwords"));
    CHECK(test_list_row_card("No saved passwords", false, true));
    CHECK(test_visible_text_contains("0/0"));
    CHECK(!test_visible_text_contains("Esc: exit"));
    CHECK(test_no_footer_hints_visible());

    reset_pm_stubs();
    s_count_status = PM_ERR_STORAGE;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    CHECK(test_visible_text_contains("Load failed"));
    CHECK(test_list_row_card("Load failed", false, true));
    CHECK(test_visible_text_contains("Storage error"));
    CHECK(test_no_footer_hints_visible());

    reset_pm_stubs();
    const char *names[] = {"zeta", "alpha", "gamma", "beta"};
    set_list_entries(names, 4);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    CHECK(test_visible_text_exact("alpha"));
    CHECK(test_visible_text_exact("beta"));
    CHECK(test_visible_text_exact("gamma"));
    CHECK(!test_visible_text_exact("zeta"));
    CHECK(test_list_row_card("alpha", true, false));
    CHECK(test_list_row_card("beta", false, false));
    CHECK(test_list_row_card("gamma", false, false));
    CHECK(test_visible_text_contains("1-3/4"));

    struct menu_item *item = current_pw_item();
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW);
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW);
    CHECK(test_list_row_card("gamma", true, false));
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW);
    CHECK(!test_visible_text_exact("alpha"));
    CHECK(test_visible_text_exact("beta"));
    CHECK(test_visible_text_exact("gamma"));
    CHECK(test_visible_text_exact("zeta"));
    CHECK(test_list_row_card("zeta", true, false));
    CHECK(test_visible_text_contains("2-4/4"));
}

static struct menu_item *create_test_pw_item(esp_err_t (*prepare)(struct menu_item *))
{
    return menu_item_create("PW Lifecycle Test", NULL, prepare,
                            keyboard_gui_post_passwords,
                            keyboard_gui_passwords_handle_input,
                            keyboard_gui_passwords_action);
}

static void test_password_gui_lifecycle_repeated_cycles(void)
{
    reset_pm_stubs();
    lv_test_reset();
    struct menu_item *item = create_test_pw_item(keyboard_gui_prepare_passwords_add);
    CHECK(item != NULL);
    if (!item) {
        return;
    }

    size_t widget_count = 0;
    for (int cycle = 0; cycle < 4; cycle++) {
        lv_test_clear_allocation_failure();
        CHECK(keyboard_gui_prepare_passwords_add(item) == ESP_OK);
        CHECK(item->user_ctx != NULL);
        CHECK(lv_test_live_count() > 0);
        CHECK(test_count_live_containers() > 0u);
        CHECK(test_count_scrollable_containers() == 0u);
        CHECK(test_count_objects_with_flag(LV_OBJ_FLAG_HIDDEN) > 0u);
        if (cycle == 0) {
            widget_count = lv_test_live_count();
        } else {
            CHECK(lv_test_live_count() == widget_count);
        }
        CHECK(lv_test_total_allocations() - lv_test_total_deletions() ==
              lv_test_live_count());

        CHECK(keyboard_gui_post_passwords(item) == ESP_OK);
        CHECK(item->user_ctx == NULL);
        CHECK(lv_test_live_count() == 0);
        CHECK(lv_test_total_allocations() == lv_test_total_deletions());
        CHECK(!keyboard_gui_passwords_is_typing());
        keyboard_gui_passwords_poll();
        /* Reentrant/double post must be a safe no-op. */
        CHECK(keyboard_gui_post_passwords(item) == ESP_OK);
        CHECK(item->user_ctx == NULL);
        CHECK(lv_test_live_count() == 0);
        CHECK(lv_test_total_allocations() == lv_test_total_deletions());
    }
    CHECK(widget_count > 0);
    printf("Password GUI lifecycle: %zu LVGL objects per active context; "
           "4 prepare/post cycles leave 0 live objects\n",
           widget_count);
    menu_item_destroy(item);
}

static void test_password_gui_single_active_context_across_modes(void)
{
    reset_pm_stubs();
    lv_test_reset();
    struct menu_item *add_item =
        create_test_pw_item(keyboard_gui_prepare_passwords_add);
    struct menu_item *input_item =
        create_test_pw_item(keyboard_gui_prepare_passwords_input);
    struct menu_item *delete_item =
        create_test_pw_item(keyboard_gui_prepare_passwords_delete);
    struct menu_item *picker_item =
        create_test_pw_item(keyboard_gui_passwords_prepare_picker);
    CHECK(add_item && input_item && delete_item && picker_item);
    if (!add_item || !input_item || !delete_item || !picker_item) {
        return;
    }

    CHECK(keyboard_gui_prepare_passwords_add(add_item) == ESP_OK);
    CHECK(add_item->user_ctx != NULL);
    size_t widget_count = lv_test_live_count();
    CHECK(widget_count > 0);

    /* Opening another password mode without post must still leave only one
     * tree alive (defensive cleanup of the stale context). */
    CHECK(keyboard_gui_prepare_passwords_delete(delete_item) == ESP_OK);
    CHECK(add_item->user_ctx == NULL);
    CHECK(delete_item->user_ctx != NULL);
    CHECK(lv_test_live_count() == widget_count);
    CHECK(lv_test_total_allocations() - lv_test_total_deletions() == widget_count);
    CHECK(keyboard_gui_post_passwords(delete_item) == ESP_OK);
    CHECK(delete_item->user_ctx == NULL);
    CHECK(lv_test_live_count() == 0);

    struct {
        struct menu_item *item;
        esp_err_t (*prepare)(struct menu_item *);
    } modes[] = {
        { add_item, keyboard_gui_prepare_passwords_add },
        { input_item, keyboard_gui_prepare_passwords_input },
        { delete_item, keyboard_gui_prepare_passwords_delete },
        { picker_item, keyboard_gui_passwords_prepare_picker },
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        CHECK(modes[i].prepare(modes[i].item) == ESP_OK);
        CHECK(modes[i].item->user_ctx != NULL);
        CHECK(lv_test_live_count() == widget_count);
        CHECK(lv_test_total_allocations() - lv_test_total_deletions() ==
              widget_count);
        CHECK(keyboard_gui_post_passwords(modes[i].item) == ESP_OK);
        CHECK(modes[i].item->user_ctx == NULL);
        CHECK(lv_test_live_count() == 0);
        CHECK(lv_test_total_allocations() == lv_test_total_deletions());
        CHECK(!keyboard_gui_passwords_is_typing());
    }

    menu_item_destroy(add_item);
    menu_item_destroy(input_item);
    menu_item_destroy(delete_item);
    menu_item_destroy(picker_item);
    printf("Password GUI device lifecycle: all four modes keep one tree of "
           "%zu objects and return to 0 live objects after post\n",
           widget_count);
}

static void test_password_gui_allocation_failure_cleanup(void)
{
    reset_pm_stubs();
    lv_test_reset();
    struct menu_item *item = create_test_pw_item(keyboard_gui_prepare_passwords_add);
    CHECK(item != NULL);
    if (!item) {
        return;
    }

    CHECK(keyboard_gui_prepare_passwords_add(item) == ESP_OK);
    size_t widget_count = lv_test_live_count();
    CHECK(widget_count > 0);
    CHECK(keyboard_gui_post_passwords(item) == ESP_OK);
    CHECK(item->user_ctx == NULL);
    CHECK(lv_test_live_count() == 0);

    for (size_t fail_at = 1; fail_at <= widget_count; fail_at++) {
        lv_test_reset();
        item->user_ctx = NULL;
        lv_test_fail_allocation_at(fail_at);
        esp_err_t result = keyboard_gui_prepare_passwords_add(item);
        lv_test_clear_allocation_failure();
        CHECK(result == ESP_ERR_NO_MEM);
        CHECK(item->user_ctx == NULL);
        CHECK(lv_test_live_count() == 0);
        CHECK(lv_test_total_allocations() == lv_test_total_deletions());
        CHECK(!keyboard_gui_passwords_is_typing());
        CHECK(keyboard_gui_passwords_action(item->user_ctx) == ESP_ERR_INVALID_ARG);
        CHECK(keyboard_gui_passwords_handle_input(item->user_ctx,
                                                  INPUT_EVENT_ENTER, 0) == false);
    }

    lv_test_reset();
    item->user_ctx = NULL;
    lv_test_fail_allocation_at(widget_count + 1);
    CHECK(keyboard_gui_prepare_passwords_add(item) == ESP_OK);
    lv_test_clear_allocation_failure();
    CHECK(item->user_ctx != NULL);
    CHECK(lv_test_live_count() == widget_count);
    CHECK(keyboard_gui_post_passwords(item) == ESP_OK);
    CHECK(item->user_ctx == NULL);
    CHECK(lv_test_live_count() == 0);

    menu_item_destroy(item);
    printf("Password GUI allocation failure: all %zu LVGL allocation fail "
           "points clean up to 0 live objects\n",
           widget_count);
}

static void test_unlock_error_and_lockout_display(void)
{
    reset_pm_stubs();
    s_unlock_status = PM_ERR_AUTH;
    s_lockout_remaining = 60;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    press_enter(item->user_ctx); /* Enter submits the form -> auth prompt */
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    CHECK(s_add_calls == 0);

    type_string(item->user_ctx, "short");
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_exact("Use 8-64 chars, no spaces"));
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_label_font_height("Locked 60s", &lv_font_montserrat_8,
                                 (int32_t)PW_HEADER_STATUS_LINE_HEIGHT_PX));
    CHECK(test_label_font_height("Use 8-64 chars, no spaces",
                                 &lv_font_montserrat_8,
                                 (int32_t)PW_INLINE_ERROR_HEIGHT_PX));
    CHECK(test_unlock_stack_geometry("Use 8-64 chars, no spaces"));
    CHECK(!test_any_text_contains("Locked 60s  "));
    CHECK(test_no_footer_hints_visible());
    CHECK(s_unlock_calls == 0);

    press_backspace_n(item->user_ctx, 5);
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(test_visible_textarea_password_mode("********", true));
    press_enter_rejected(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(test_visible_text_exact("Wrong password"));
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_unlock_stack_geometry("Wrong password"));
    CHECK(!test_any_text_contains("Wrong password  Locked"));
    CHECK(test_montserrat_8_width("Wrong password") <=
          (int)PW_HEADER_STATUS_WIDTH_PX);
    CHECK(test_montserrat_8_width("Locked 60s") <=
          (int)PW_HEADER_STATUS_WIDTH_PX);
    CHECK(!test_visible_masked_textarea_value_len(8));
    CHECK(s_add_calls == 0);
    CHECK(s_lock_calls == 0);
}

static void test_lockout_status_priority_and_width(void)
{
    static const char *const patterns[] = {
        "Wrong password",
        "Use 8-64 chars, no spaces",
        "Passwords do not match",
        "Name already exists",
        "Vault storage full",
        "Name 1-15 printable",
        "Name meta is reserved",
        "Vault not set up",
        "Vault already set up",
        "Password not found",
        "Vault data corrupt",
        "Crypto error",
        "Storage error",
        "Vault locked",
        "Data too large",
        "Output busy",
        "Target not ready",
        "Error",
        "Keep at least one set",
        "Length 8-64",
        "Generate failed",
        "Password 8-64 no spaces",
        "No password selected",
        "Record error",
        "Deleted alpha",
        "Deleted beta",
        "Deleted WWWWWWWWW",
        "Saved",
        "Please wait",
        "Done",
        "Failed",
        "Match",
        "Mismatch",
        "Load failed",
        "No saved passwords",
        "0/0",
        "1-3/120",
        "120/120"
    };
    for (size_t i = 0; i < sizeof(patterns) / sizeof(patterns[0]); i++) {
        int width = test_montserrat_8_width(patterns[i]);
        CHECK(width > 0);
        CHECK(width <= (int)PW_HEADER_STATUS_WIDTH_PX);
    }
    CHECK(PM_LOCKOUT_THRESHOLD == 5u);
    CHECK(PM_LOCKOUT_BASE_S == 60u);
    CHECK(PM_LOCKOUT_MAX_S == 60u);
    for (uint32_t seconds = 1u; seconds <= PM_LOCKOUT_MAX_S; seconds++) {
        char lockout[24];
        snprintf(lockout, sizeof(lockout), "Locked %us", (unsigned)seconds);
        int width = test_montserrat_8_width(lockout);
        CHECK(width > 0);
        CHECK(width <= (int)PW_HEADER_STATUS_WIDTH_PX);
    }
    CHECK(test_montserrat_8_width("Locked 60s") > 0);
    CHECK(test_montserrat_8_width("Locked 60s") <=
          (int)PW_HEADER_STATUS_WIDTH_PX);
    /* Concatenating any error with lockout would overflow the 150 px box and
     * clip the seconds tail, so the UI must never render a combined string. */
    /* Every single status fits the 150 px box with the 8 px font; the
     * longest error-plus-lockout string still overflows it, and behavior
     * tests/static checks require lockout to be rendered alone. */
    CHECK(test_montserrat_8_width("Wrong password  Locked 60s") <=
          (int)PW_HEADER_STATUS_WIDTH_PX);
    CHECK(test_montserrat_8_width("Use 8-64 chars, no spaces  Locked 60s") >
          (int)PW_HEADER_STATUS_WIDTH_PX);

    reset_pm_stubs();
    s_lockout_remaining = 60;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    press_enter(item->user_ctx); /* valid form -> unlock prompt while locked */
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_montserrat_8_width("Locked 60s") <=
          (int)PW_HEADER_STATUS_WIDTH_PX);

    /* Validation error while locked: header keeps the readable lockout, and
     * the single-field prompt shows the error on its separate inline line. */
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_visible_text_exact("Use 8-64 chars, no spaces"));
    CHECK(!test_any_text_contains("Locked 60s  "));
    CHECK(test_montserrat_8_width("Use 8-64 chars, no spaces") <=
          (int)PW_CONTENT_WIDTH_PX);

    /* Back to the Add form with lockout active: there is no inline line, so
     * the lockout wins and the stale form error is not concatenated. */
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Add Password"));
    press_backspace_n(item->user_ctx, 4);
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(!test_visible_text_contains("Name 1-15 printable"));
    CHECK(!test_any_text_contains("Name 1-15 printable  Locked"));

    /* Once lockout clears, the pending validation error surfaces normally. */
    s_lockout_remaining = 0;
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_exact("Name 1-15 printable"));
    CHECK(!test_visible_text_contains("Locked"));
}

static void test_input_local_lockout_and_inline_error(void)
{
    reset_pm_stubs();
    const char *names[] = {"beta"};
    set_list_entries(names, 1);
    s_unlock_status = PM_ERR_AUTH;
    s_lockout_remaining = 60;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");

    struct menu_item *item = current_pw_item();
    press_enter(item->user_ctx); /* select beta -> local prompt (locked) */
    CHECK(test_visible_text_contains("Name: beta"));
    CHECK(test_visible_text_contains("Local password"));
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter_rejected(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_visible_text_exact("Wrong password"));
    CHECK(!test_any_text_contains("Wrong password  Locked"));
    CHECK(test_local_stack_geometry("Name: beta", "Wrong password"));

    /* Typing clears the stale error; lockout stays visible. */
    type_string(item->user_ctx, "a");
    CHECK(!test_visible_text_contains("Wrong password"));
    CHECK(test_visible_text_exact("Locked 60s"));

    /* Empty Enter during lockout shows validation error inline while the
     * header keeps the readable lockout. */
    press_backspace_n(item->user_ctx, 1);
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_visible_text_exact("Use 8-64 chars, no spaces"));
    CHECK(test_local_stack_geometry("Name: beta",
                                    "Use 8-64 chars, no spaces"));
    CHECK(!test_any_text_contains("Locked 60s  "));

    /* Once lockout clears, the pending error remains visible inline. */
    s_lockout_remaining = 0;
    press_enter_rejected(item->user_ctx);
    CHECK(!test_visible_text_contains("Locked"));
    CHECK(test_visible_text_exact("Use 8-64 chars, no spaces"));
    CHECK(test_local_stack_geometry("Name: beta",
                                    "Use 8-64 chars, no spaces"));
    CHECK(s_type_calls == 0);
}

static void test_picker_local_lockout_and_inline_error(void)
{
    reset_pm_stubs();
    const char *names[] = {"beta"};
    set_list_entries(names, 1);
    s_unlock_status = PM_ERR_AUTH;
    s_lockout_remaining = 60;
    lv_test_reset();
    struct menu_item *item =
        create_test_pw_item(keyboard_gui_passwords_prepare_picker);
    CHECK(item != NULL);
    if (!item) {
        return;
    }
    CHECK(keyboard_gui_passwords_prepare_picker(item) == ESP_OK);
    CHECK(item->user_ctx != NULL);
    press_enter(item->user_ctx); /* select beta -> picker local (locked) */
    CHECK(test_visible_text_contains("Name: beta"));
    CHECK(test_visible_text_contains("Local password"));
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter_rejected(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_visible_text_exact("Wrong password"));
    CHECK(!test_any_text_contains("Wrong password  Locked"));
    CHECK(test_local_stack_geometry("Name: beta", "Wrong password"));

    type_string(item->user_ctx, "a");
    CHECK(!test_visible_text_contains("Wrong password"));
    CHECK(test_visible_text_exact("Locked 60s"));

    press_backspace_n(item->user_ctx, 1);
    press_enter_rejected(item->user_ctx);
    CHECK(test_visible_text_exact("Locked 60s"));
    CHECK(test_visible_text_exact("Use 8-64 chars, no spaces"));
    CHECK(test_local_stack_geometry("Name: beta",
                                    "Use 8-64 chars, no spaces"));
    CHECK(!test_any_text_contains("Locked 60s  "));

    s_lockout_remaining = 0;
    press_enter_rejected(item->user_ctx);
    CHECK(!test_visible_text_contains("Locked"));
    CHECK(test_visible_text_exact("Use 8-64 chars, no spaces"));
    CHECK(test_local_stack_geometry("Name: beta",
                                    "Use 8-64 chars, no spaces"));
    CHECK(s_type_calls == 0);

    CHECK(keyboard_gui_post_passwords(item) == ESP_OK);
    CHECK(lv_test_live_count() == 0);
    menu_item_destroy(item);
}

static void test_deleted_status_truncation_marker(void)
{
    reset_pm_stubs();
    const char *names[] = {"WWWWWWWWWWWWWWW"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    s_unlocked = true;

    struct menu_item *item = current_pw_item();
    press_enter(item->user_ctx); /* select name -> confirm card */
    CHECK(test_visible_text_contains("Delete WWWWWWWWWWWWWWW?"));
    press_enter(item->user_ctx); /* unlocked -> delete */
    CHECK(s_delete_calls == 1);
    CHECK(test_visible_text_exact("Deleted WWWWWWW.."));
    CHECK(!test_visible_text_contains("Deleted WWWWWWWWW"));
    CHECK(test_montserrat_8_width("Deleted WWWWWWW..") <=
          (int)PW_HEADER_STATUS_WIDTH_PX);
    CHECK(test_montserrat_8_width("Deleted WWWWWWWWWWWWWWW") >
          (int)PW_HEADER_STATUS_WIDTH_PX);
}

static void test_cancel_auth_returns_cleanly(void)
{
    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");

    struct menu_item *item = current_pw_item();
    press_enter(item->user_ctx); /* select alpha */
    press_enter(item->user_ctx); /* Delete -> auth prompt */
    CHECK(test_visible_text_contains("Local password"));
    CHECK(s_unlock_calls == 0);
    CHECK(s_delete_calls == 0);

    /* Esc cancels pending delete auth back to the confirmation with context. */
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Delete Password"));
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_delete_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(s_lock_calls == 0);

    /* Escape on the auth prompt returns to the confirmation and wipes the
     * typed secret; no action buttons are involved. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_no_action_buttons_visible());
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(test_visible_masked_textarea_value_len(8));
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Delete Password"));
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(!test_any_text_contains("aaaaaaaa"));
    CHECK(s_delete_calls == 0);
    CHECK(s_unlock_calls == 0);

    /* Add Save auth cancel returns to the form with its fields preserved. */
    switch_password_child("Add Password");
    item = current_pw_item();
    type_string(item->user_ctx, "site");
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Add Password"));
    CHECK(test_visible_text_contains("Name:"));
    CHECK(test_visible_textarea_text_contains(NULL, "site"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(!test_any_text_contains("aaaaaaaa"));
    CHECK(s_add_calls == 0);
    CHECK(s_unlock_calls == 0);

    press_enter(item->user_ctx); /* Enter again -> auth prompt */
    CHECK(test_visible_text_contains("Local password"));
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Add Password"));
    CHECK(test_visible_text_contains("Name:"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(!test_any_text_contains("aaaaaaaa"));
    CHECK(s_add_calls == 0);

    /* Input Password local-prompt cancel returns to the loaded list. */
    switch_password_child("Input Password");
    item = current_pw_item();
    press_enter(item->user_ctx); /* select alpha -> local prompt */
    CHECK(test_visible_text_contains("Local password"));
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Input Password"));
    CHECK(test_visible_text_exact("alpha"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_type_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(s_lock_calls == 0);
}

static void test_cancel_setup_returns_to_form(void)
{
    reset_pm_stubs();
    s_vault_initialized = false;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_visible_text_contains("Confirm password"));
    type_string(item->user_ctx, "secret12");
    press_enter(item->user_ctx);
    type_string(item->user_ctx, "secret12");
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Add Password"));
    CHECK(test_visible_text_contains("Name:"));
    CHECK(test_visible_textarea_text_contains(NULL, "site"));
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(!test_visible_text_contains("Confirm password"));
    CHECK(!test_any_text_contains("secret12"));
    CHECK(s_setup_calls == 0);
    CHECK(s_lock_calls == 0);

    /* Save again starts a clean setup prompt with wiped fields. */
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(test_visible_text_contains("Confirm password"));
    CHECK(!test_any_text_contains("secret12"));
    CHECK(!test_visible_masked_textarea_value_len(8));
}

static void test_shared_visit_auth_across_submenus_and_lock(void)
{
    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    /* Authenticate once while saving an Add form. */
    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "one");
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(s_add_calls == 1);
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    CHECK(test_visible_text_contains("Saved: one"));

    /* Switching to Delete keeps the visit auth; no prompt or lock. */
    switch_password_child("Delete Password");
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    CHECK(test_visible_text_exact("alpha"));
    item = current_pw_item();
    press_enter(item->user_ctx); /* select alpha */
    press_enter(item->user_ctx); /* Delete -> unlocked, direct delete */
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_delete_calls == 1);
    CHECK(s_unlock_calls == 1);
    CHECK(s_lock_calls == 0);
    CHECK(s_list_count == 1);

    /* Switching back to Add with visit auth saves without prompting. */
    switch_password_child("Add Password");
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    item = current_pw_item();
    type_string(item->user_ctx, "two");
    press_enter(item->user_ctx);
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_add_calls == 2);
    CHECK(s_unlock_calls == 1);
    CHECK(test_visible_text_contains("Saved: two"));

    /* Esc to the Passwords submenu keeps auth; leaving to Main locks. */
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Passwords"));
    CHECK(s_lock_calls == 0);
    CHECK(password_manager_is_unlocked());
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Main Menu"));
    CHECK(s_lock_calls == 1);
    CHECK(!password_manager_is_unlocked());

    /* Re-entering asks for auth again on the next vault operation. */
    CHECK(menu_state_process_event(INPUT_EVENT_ENTER, 0));
    CHECK(current_menu_is("Passwords"));
    switch_password_child("Add Password");
    item = current_pw_item();
    type_string(item->user_ctx, "three");
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(s_unlock_calls == 1);

    /* Wrong password keeps the prompt and allows retry. */
    s_unlock_status = PM_ERR_AUTH;
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter_rejected(item->user_ctx);
    CHECK(s_unlock_calls == 2);
    CHECK(test_visible_text_contains("Wrong password"));
    CHECK(s_add_calls == 2);
    s_unlock_status = PM_OK;
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter(item->user_ctx);
    CHECK(s_unlock_calls == 3);
    CHECK(s_add_calls == 3);
    CHECK(test_visible_text_contains("Saved: three"));
    CHECK(password_manager_is_unlocked());

    /* Input Password also reuses the visit auth and skips the local prompt. */
    switch_password_child("Input Password");
    item = current_pw_item();
    CHECK(test_visible_text_contains("one"));
    press_enter(item->user_ctx); /* select one -> decrypt+type directly */
    CHECK(!test_visible_text_contains("Local password"));
    CHECK(s_type_calls == 1);
    CHECK(test_visible_text_contains("Typing one to host..."));
    CHECK(s_unlock_calls == 3);
}

static void test_timeout_exit_locks_and_reenter_prompts(void)
{
    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");

    struct menu_item *item = current_pw_item();
    press_enter(item->user_ctx); /* select alpha */
    press_enter(item->user_ctx); /* Delete -> auth prompt */
    set_now_ms(600000);
    type_string(item->user_ctx, "aaaaaaaa");
    press_enter(item->user_ctx);
    CHECK(s_unlock_calls == 1);
    CHECK(s_delete_calls == 1);
    CHECK(password_manager_is_unlocked());
    CHECK(s_lock_calls == 0);

    /* Inactivity timeout leaving the Password menu locks the vault. */
    set_now_ms(605001);
    menu_state_update_timeout();
    CHECK(current_menu_is("Keyboard Meter"));
    CHECK(s_lock_calls == 1);
    CHECK(!password_manager_is_unlocked());

    /* Re-entering still requires auth for the next Save. */
    goto_password_screen("Add Password");
    item = current_pw_item();
    type_string(item->user_ctx, "again");
    press_enter(item->user_ctx);
    CHECK(test_visible_text_contains("Local password"));
    CHECK(s_unlock_calls == 1);
    CHECK(s_add_calls == 0);
}

static void test_add_form_escape_discards_unsaved_edit(void)
{
    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Mode */
    press_event(item->user_ctx, INPUT_EVENT_RIGHT_ARROW); /* Manual */
    press_event(item->user_ctx, INPUT_EVENT_DOWN_ARROW); /* Manual field */
    type_string(item->user_ctx, "secret12");
    CHECK(test_visible_masked_textarea_value_len(8));

    /* Escape discards the whole unsaved edit and returns to Passwords. */
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(current_menu_is("Passwords"));
    CHECK(s_add_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(s_lock_calls == 0);
    CHECK(!test_any_text_contains("secret12"));

    switch_password_child("Add Password");
    item = current_pw_item();
    CHECK(test_visible_text_contains("Name:"));
    CHECK(!test_visible_text_contains("site"));
    CHECK(!test_visible_text_exact("Password"));
    CHECK(test_visible_text_contains("Generate"));
    CHECK(test_no_action_buttons_visible());
    CHECK(test_no_footer_hints_visible());
}

static void test_vault_not_set_up_status_visible(void)
{
    reset_pm_stubs();
    s_probe_status = PM_ERR_NOT_INITIALIZED;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");

    struct menu_item *item = current_pw_item();
    type_string(item->user_ctx, "site");
    press_enter_rejected(item->user_ctx);
    CHECK(s_add_calls == 0);
    CHECK(s_unlock_calls == 0);
    CHECK(test_visible_text_contains("Vault not set up"));
    CHECK(test_no_footer_hints_visible());
    CHECK(test_no_action_buttons_visible());
}

static void test_typing_failure_status_visible(void)
{
    reset_pm_stubs();
    const char *names[] = {"beta"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");

    struct menu_item *item = current_pw_item();
    press_enter(item->user_ctx); /* select beta */
    type_string(item->user_ctx, "aaaaaaaa");
    s_output_state = PM_OUTPUT_TYPING;
    press_enter(item->user_ctx);
    CHECK(keyboard_gui_passwords_is_typing());
    CHECK(test_visible_text_contains("Typing beta to host..."));
    CHECK(test_visible_text_contains("Please wait"));
    CHECK(test_no_footer_hints_visible());

    s_output_state = PM_OUTPUT_FAILED;
    keyboard_gui_passwords_poll();
    CHECK(!keyboard_gui_passwords_is_typing());
    CHECK(test_visible_text_contains("Typing beta failed"));
    CHECK(test_visible_text_contains("Failed"));
    CHECK(test_no_footer_hints_visible());
    CHECK(s_type_calls == 1);
}

static void test_enter_feedback_password_acceptance(void)
{
    /* Add Password: form validation, auth transition, unlock/save, done. */
    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Add Password");
    CHECK(menu_enter_feedback_is_active());
    menu_enter_feedback_cancel();

    struct menu_item *item = current_pw_item();
    CHECK(!press_menu_enter()); /* empty name rejected */
    CHECK(test_visible_text_contains("Name 1-15 printable"));
    type_string(item->user_ctx, "site");
    CHECK(press_menu_enter()); /* whole form submits -> auth prompt accepted */
    menu_enter_feedback_cancel();
    CHECK(test_visible_text_contains("Local password"));
    type_string(item->user_ctx, "short");
    CHECK(!press_menu_enter()); /* short local password rejected */
    CHECK(test_visible_text_contains("Use 8-64 chars, no spaces"));
    press_backspace_n(item->user_ctx, 5);
    type_string(item->user_ctx, "aaaaaaaa");
    s_unlock_status = PM_ERR_AUTH;
    CHECK(!press_menu_enter()); /* wrong local password rejected */
    CHECK(test_visible_text_contains("Wrong password"));
    s_unlock_status = PM_OK;
    type_string(item->user_ctx, "aaaaaaaa");
    CHECK(press_menu_enter()); /* unlock + save accepted */
    CHECK(s_add_calls == 1);
    CHECK(test_visible_text_contains("Saved: site"));
    menu_enter_feedback_cancel();
    CHECK(press_menu_enter()); /* Done -> fresh form accepted */
    CHECK(test_visible_text_contains("Name:"));

    /* Input Password select list: empty/list-error selection suppressed,
     * populated selection accepted. */
    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    menu_enter_feedback_cancel();
    item = current_pw_item();
    CHECK(!press_menu_enter());
    CHECK(test_visible_text_contains("No saved passwords"));

    reset_pm_stubs();
    s_count_status = PM_ERR_STORAGE;
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    menu_enter_feedback_cancel();
    item = current_pw_item();
    CHECK(!press_menu_enter());
    CHECK(test_visible_text_contains("Load failed"));

    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    menu_enter_feedback_cancel();
    item = current_pw_item();
    CHECK(press_menu_enter()); /* select entry accepted */
    CHECK(test_visible_text_contains("Local password"));

    /* Input Password: select, rejected local password/unlock, typing start,
     * typing-state suppression, done -> new flow. */
    reset_pm_stubs();
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Input Password");
    menu_enter_feedback_cancel();
    item = current_pw_item();
    CHECK(press_menu_enter()); /* select alpha -> local prompt accepted */
    CHECK(test_visible_text_contains("Local password"));
    menu_enter_feedback_cancel();
    type_string(item->user_ctx, "short");
    CHECK(!press_menu_enter());
    press_backspace_n(item->user_ctx, 5);
    type_string(item->user_ctx, "aaaaaaaa");
    s_unlock_status = PM_ERR_AUTH;
    CHECK(!press_menu_enter());
    s_unlock_status = PM_OK;
    type_string(item->user_ctx, "aaaaaaaa");
    s_output_state = PM_OUTPUT_TYPING;
    CHECK(press_menu_enter()); /* typing job started accepted */
    CHECK(keyboard_gui_passwords_is_typing());
    menu_enter_feedback_cancel();
    CHECK(!press_menu_enter()); /* Enter while typing suppressed */
    CHECK(keyboard_gui_passwords_is_typing());
    s_output_state = PM_OUTPUT_SUCCESS;
    keyboard_gui_passwords_poll();
    CHECK(!keyboard_gui_passwords_is_typing());
    CHECK(press_menu_enter()); /* DONE -> new selection accepted */

    /* Direct Password picker: select accepted, empty list suppressed. */
    reset_pm_stubs();
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    keyboard_gui_passwords_open_picker();
    CHECK(current_menu_is("Input Password"));
    CHECK(!menu_enter_feedback_is_active());
    item = current_pw_item();
    CHECK(press_menu_enter()); /* select alpha -> local prompt accepted */
    CHECK(test_visible_text_contains("Local password"));
    menu_enter_feedback_cancel();

    reset_pm_stubs();
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    keyboard_gui_passwords_open_picker();
    item = current_pw_item();
    CHECK(!press_menu_enter()); /* empty picker list suppressed */

    /* Delete Password: select, confirm cancel via Escape, auth prompt,
     * rejected password, failed delete, successful delete, empty list. */
    reset_pm_stubs();
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    menu_enter_feedback_cancel();
    item = current_pw_item();
    CHECK(press_menu_enter()); /* select alpha -> confirm accepted */
    CHECK(test_visible_text_contains("Delete alpha?"));
    CHECK(test_visible_confirm_card_ok("Delete alpha?"));
    menu_enter_feedback_cancel();
    CHECK(menu_state_process_event(INPUT_EVENT_ESC, 0));
    CHECK(test_visible_text_exact("alpha"));
    CHECK(!menu_enter_feedback_is_active());
    CHECK(press_menu_enter()); /* select alpha */
    menu_enter_feedback_cancel();
    CHECK(press_menu_enter()); /* confirm Delete -> auth prompt accepted */
    CHECK(test_visible_text_contains("Local password"));
    menu_enter_feedback_cancel();
    type_string(item->user_ctx, "short");
    CHECK(!press_menu_enter());
    press_backspace_n(item->user_ctx, 5);
    type_string(item->user_ctx, "aaaaaaaa");
    s_delete_status = PM_ERR_STORAGE;
    CHECK(!press_menu_enter()); /* delete storage failure suppressed */
    CHECK(test_visible_text_contains("Storage error"));
    s_delete_status = PM_OK;
    CHECK(press_menu_enter()); /* delete succeeds accepted */
    CHECK(s_delete_calls == 2);
    CHECK(test_visible_text_contains("Deleted alpha"));
    menu_enter_feedback_cancel();
    CHECK(!press_menu_enter()); /* empty select list suppressed */
}

static void run_input_or_picker_to_result(bool picker, pm_output_state_t result)
{
    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    if (picker) {
        keyboard_gui_passwords_open_picker();
        CHECK(current_menu_is("Input Password"));
    } else {
        goto_password_screen("Input Password");
    }
    menu_enter_feedback_cancel();
    struct menu_item *item = current_pw_item();
    CHECK(press_menu_enter()); /* select alpha -> local prompt */
    CHECK(test_visible_text_contains("Local password"));
    menu_enter_feedback_cancel();
    type_string(item->user_ctx, "aaaaaaaa");
    s_output_state = PM_OUTPUT_TYPING;
    CHECK(press_menu_enter()); /* unlock + start typing */
    CHECK(keyboard_gui_passwords_is_typing());
    menu_enter_feedback_cancel();
    s_output_state = result;
    keyboard_gui_passwords_poll();
    CHECK(!keyboard_gui_passwords_is_typing());
}

static void test_enter_feedback_password_reload_failures(void)
{
    /* Input DONE/FAILED reload failures reject Enter and preserve the error. */
    run_input_or_picker_to_result(false, PM_OUTPUT_SUCCESS);
    s_count_status = PM_ERR_STORAGE;
    CHECK(!press_menu_enter());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_visible_text_contains("Storage error"));

    run_input_or_picker_to_result(false, PM_OUTPUT_FAILED);
    s_count_status = PM_ERR_STORAGE;
    CHECK(!press_menu_enter());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_visible_text_contains("Storage error"));

    /* Picker DONE/FAILED reload failures likewise reject Enter. */
    run_input_or_picker_to_result(true, PM_OUTPUT_SUCCESS);
    s_count_status = PM_ERR_STORAGE;
    CHECK(!press_menu_enter());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_visible_text_contains("Storage error"));

    run_input_or_picker_to_result(true, PM_OUTPUT_FAILED);
    s_count_status = PM_ERR_STORAGE;
    CHECK(!press_menu_enter());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_visible_text_contains("Storage error"));

    /* Delete success followed by reload failure preserves the storage error
     * and suppresses the success border. */
    reset_pm_stubs();
    const char *names[] = {"alpha"};
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    menu_enter_feedback_cancel();
    struct menu_item *item = current_pw_item();
    CHECK(press_menu_enter()); /* select -> confirm */
    menu_enter_feedback_cancel();
    CHECK(press_menu_enter()); /* confirm -> auth prompt */
    menu_enter_feedback_cancel();
    type_string(item->user_ctx, "aaaaaaaa");
    s_count_status = PM_ERR_STORAGE;
    CHECK(!press_menu_enter());
    CHECK(s_delete_calls == 1);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_visible_text_contains("Storage error"));

    /* Delete confirm-cancel (Backspace) reload failure preserves the error
     * and never triggers Enter feedback. */
    reset_pm_stubs();
    set_list_entries(names, 1);
    lv_test_reset();
    menu_state_init();
    menu_return_to_keyboard_mode();
    goto_password_screen("Delete Password");
    menu_enter_feedback_cancel();
    item = current_pw_item();
    CHECK(press_menu_enter()); /* select -> confirm */
    menu_enter_feedback_cancel();
    s_count_status = PM_ERR_STORAGE;
    press_event(item->user_ctx, INPUT_EVENT_BACKSPACE);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(test_visible_text_contains("Storage error"));
}

int main(void)
{
    test_add_unlock_render_refreshes_after_slow_action();
    test_input_select_to_local_render_refresh();
    test_delete_select_to_confirm_render_refresh();
    test_typing_pause_and_poll_completion_refresh();
    test_local_setup_two_fields_inline_mismatch_and_success();
    test_add_form_generate_length_and_charset();
    test_add_form_manual_and_name_validation();
    test_continuous_delete_flow();
    test_input_list_empty_error_and_paging();
    test_unlock_error_and_lockout_display();
    test_lockout_status_priority_and_width();
    test_input_local_lockout_and_inline_error();
    test_picker_local_lockout_and_inline_error();
    test_deleted_status_truncation_marker();
    test_cancel_auth_returns_cleanly();
    test_cancel_setup_returns_to_form();
    test_shared_visit_auth_across_submenus_and_lock();
    test_timeout_exit_locks_and_reenter_prompts();
    test_add_form_escape_discards_unsaved_edit();
    test_vault_not_set_up_status_visible();
    test_typing_failure_status_visible();
    test_enter_feedback_password_acceptance();
    test_enter_feedback_password_reload_failures();
    test_password_gui_lifecycle_repeated_cycles();
    test_password_gui_single_active_context_across_modes();
    test_password_gui_allocation_failure_cleanup();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password GUI timeout and behavior tests passed\n");
    return 0;
}
