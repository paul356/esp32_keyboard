/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the Security Key (FIDO/U2F/SSH) LCD menu and modal
 * confirmation prompt, including backend registration/gating, no-backend
 * unsupported state, confirmation flows/timeouts, input capture and lifecycle.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "display_hardware_info.h"
#include "drv_loop.h"
#include "key_definitions.h"
#include "keyboard_gui.h"
#include "keyboard_gui_internal.h"
#include "keyboard_gui_widgets.h"
#include "menu_enter_feedback.h"
#include "menu_icons.h"
#include "menu_state_machine.h"
#include "fido_ui.h"
#include "fido_layout.h"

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

/* ------------------------------------------------------------------------- */
/* Minimal deterministic LVGL object model (labels keep text, objects track  */
/* visibility/geometry/lifecycle).                                            */
/* ------------------------------------------------------------------------- */

#define TEST_LV_MAX_OBJS 256
#define TEST_LV_TEXT_LEN 160

struct _lv_obj_t {
    bool in_use;
    bool is_label;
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
static size_t s_lv_live;
static int s_lv_fail_alloc = -1;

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

const lv_font_t lv_font_montserrat_8 = {0};
const lv_font_t lv_font_montserrat_10 = {0};
const lv_font_t lv_font_montserrat_12 = {0};

static void lv_model_reset(void)
{
    memset(s_lv_pool, 0, sizeof(s_lv_pool));
    memset(s_lv_timers, 0, sizeof(s_lv_timers));
    memset(&s_screen, 0, sizeof(s_screen));
    memset(&s_layer_top, 0, sizeof(s_layer_top));
    s_screen.in_use = true;
    s_layer_top.in_use = true;
    s_lv_live = 0;
    s_lv_fail_alloc = -1;
}

static struct _lv_obj_t *lv_alloc(lv_obj_t *parent, bool is_label)
{
    if (s_lv_fail_alloc == 0) {
        return NULL;
    }
    if (s_lv_fail_alloc > 0) {
        s_lv_fail_alloc--;
    }
    if (!parent) {
        parent = &s_screen;
    }
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use) {
            struct _lv_obj_t *obj = &s_lv_pool[i];
            memset(obj, 0, sizeof(*obj));
            obj->in_use = true;
            obj->is_label = is_label;
            obj->flags = LV_OBJ_FLAG_SCROLLABLE;
            obj->parent = parent;
            obj->next_sibling = parent->first_child;
            parent->first_child = obj;
            s_lv_live++;
            return obj;
        }
    }
    fprintf(stderr, "FAIL test LVGL object pool exhausted\n");
    abort();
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
    if (s_lv_live > 0) {
        s_lv_live--;
    }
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

static bool visible_text_contains(const char *needle)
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

static bool visible_text_exact(const char *text)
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

static bool any_text_contains(const char *needle)
{
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (s_lv_pool[i].in_use && s_lv_pool[i].text[0] != '\0' &&
            strstr(s_lv_pool[i].text, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static size_t live_objects(void)
{
    return s_lv_live;
}

static size_t live_scrollable_containers(void)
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

static size_t live_prompt_overlay_objects(void)
{
    size_t count = 0;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        if (!s_lv_pool[i].in_use) {
            continue;
        }
        const struct _lv_obj_t *p = &s_lv_pool[i];
        while (p && p != &s_layer_top) {
            p = p->parent;
        }
        if (p == &s_layer_top) {
            count++;
        }
    }
    return count;
}

static bool prompt_layout_fits_panel(void)
{
    struct _lv_obj_t *panel = NULL;
    for (size_t i = 0; i < TEST_LV_MAX_OBJS; i++) {
        struct _lv_obj_t *obj = &s_lv_pool[i];
        if (obj->in_use && obj->parent == &s_layer_top &&
            obj->width == LCD_WIDTH && obj->height == LCD_HEIGHT &&
            obj->border_width == (int32_t)FIDO_PROMPT_CARD_BORDER_PX &&
            obj->pad_all == (int32_t)FIDO_PROMPT_PAD_PX) {
            panel = obj;
            break;
        }
    }
    if (!panel) {
        return false;
    }
    int32_t inner_w =
        panel->width - 2 * (panel->border_width + panel->pad_all);
    int32_t inner_h =
        panel->height - 2 * (panel->border_width + panel->pad_all);
    if (inner_w != (int32_t)FIDO_PROMPT_WIDTH_PX ||
        inner_h != (int32_t)FIDO_PROMPT_HEIGHT_PX) {
        return false;
    }
    int32_t total_h = 0;
    int32_t child_count = 0;
    for (struct _lv_obj_t *child = panel->first_child;
         child; child = child->next_sibling) {
        if (child->width > inner_w || child->height > inner_h) {
            return false;
        }
        total_h += child->height;
        child_count++;
        int32_t child_w =
            child->width - 2 * (child->border_width + child->pad_all);
        int32_t child_h =
            child->height - 2 * (child->border_width + child->pad_all);
        int32_t content_h = 0;
        int32_t content_w = 0;
        size_t n = 0;
        for (struct _lv_obj_t *gc = child->first_child;
             gc; gc = gc->next_sibling) {
            if (gc->width > child_w || gc->height > child_h) {
                return false;
            }
            content_h += gc->height;
            content_w += gc->width;
            n++;
        }
        if (child->flex_flow == LV_FLEX_FLOW_ROW) {
            if (n > 1) {
                content_w += (int32_t)(n - 1) * child->pad_column;
            }
            if (content_w > child_w) {
                return false;
            }
        } else {
            if (n > 1) {
                content_h += (int32_t)(n - 1) * child->pad_row;
            }
            if (content_h > child_h) {
                return false;
            }
        }
    }
    if (child_count > 1) {
        total_h += (child_count - 1) * panel->pad_row;
    }
    return child_count >= 2 && total_h <= inner_h;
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
    return (uint32_t)(s_now_us / 1000);
}

lv_obj_t *lv_screen_active(void)
{
    return &s_screen;
}

lv_obj_t *lv_layer_top(void)
{
    return &s_layer_top;
}

lv_obj_t *lv_obj_create(lv_obj_t *parent)
{
    return lv_alloc(parent, false);
}

lv_obj_t *lv_label_create(lv_obj_t *parent)
{
    return lv_alloc(parent, true);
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

void lv_obj_invalidate(lv_obj_t *obj)
{
    (void)obj;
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

void *lv_timer_get_user_data(lv_timer_t *timer)
{
    return timer ? timer->user_data : NULL;
}

void lv_timer_handler(void)
{
}

/* ------------------------------------------------------------------------- */
/* Deterministic drv_loop event queue + esp_timer/task stubs.                */
/* ------------------------------------------------------------------------- */

#define TEST_MAX_HANDLERS 16
#define TEST_MAX_EVENTS 64
#define TEST_EVENT_DATA 32

typedef struct {
    esp_event_base_t base;
    int32_t id;
    esp_event_handler_t handler;
    void *arg;
} test_handler_t;

typedef struct {
    esp_event_base_t base;
    int32_t id;
    size_t size;
    uint8_t data[TEST_EVENT_DATA];
} test_event_t;

static test_handler_t s_handlers[TEST_MAX_HANDLERS];
static size_t s_handler_count;
static test_event_t s_events[TEST_MAX_EVENTS];
static size_t s_event_head;
static size_t s_event_tail;
static size_t s_event_count;
static bool s_drv_post_fail;

esp_err_t drv_loop_register_handler(esp_event_base_t event_base,
                                    int32_t event_id,
                                    esp_event_handler_t event_handler,
                                    void *event_handler_arg)
{
    if (s_handler_count >= TEST_MAX_HANDLERS) {
        return ESP_ERR_NO_MEM;
    }
    s_handlers[s_handler_count].base = event_base;
    s_handlers[s_handler_count].id = event_id;
    s_handlers[s_handler_count].handler = event_handler;
    s_handlers[s_handler_count].arg = event_handler_arg;
    s_handler_count++;
    return ESP_OK;
}

esp_err_t drv_loop_post_event(esp_event_base_t event_base, int32_t event_id,
                              const void *event_data, size_t event_data_size,
                              TickType_t ticks_to_wait)
{
    (void)ticks_to_wait;
    if (s_drv_post_fail) {
        return ESP_FAIL;
    }
    if (s_event_count >= TEST_MAX_EVENTS) {
        return ESP_ERR_NO_MEM;
    }
    if (event_data_size > TEST_EVENT_DATA) {
        event_data_size = TEST_EVENT_DATA;
    }
    test_event_t *ev = &s_events[s_event_tail];
    ev->base = event_base;
    ev->id = event_id;
    ev->size = event_data_size;
    if (event_data && event_data_size > 0) {
        memcpy(ev->data, event_data, event_data_size);
    }
    s_event_tail = (s_event_tail + 1) % TEST_MAX_EVENTS;
    s_event_count++;
    return ESP_OK;
}

esp_err_t drv_loop_post_event_isr(esp_event_base_t event_base, int32_t event_id,
                                  const void *event_data, size_t event_data_size)
{
    return drv_loop_post_event(event_base, event_id, event_data,
                               event_data_size, 0);
}

esp_err_t drv_loop_unregister_handler(esp_event_base_t event_base,
                                      int32_t event_id,
                                      esp_event_handler_t event_handler)
{
    (void)event_base;
    (void)event_id;
    (void)event_handler;
    return ESP_OK;
}

static bool pump_one_event(void)
{
    if (s_event_count == 0) {
        return false;
    }
    test_event_t ev = s_events[s_event_head];
    s_event_head = (s_event_head + 1) % TEST_MAX_EVENTS;
    s_event_count--;
    for (size_t i = 0; i < s_handler_count; i++) {
        if (s_handlers[i].base == ev.base &&
            s_handlers[i].id == ev.id &&
            s_handlers[i].handler) {
            s_handlers[i].handler(s_handlers[i].arg, ev.base, ev.id,
                                  ev.data);
        }
    }
    return true;
}

static void pump_events(void)
{
    while (pump_one_event()) {
    }
}

static bool last_queued_event(esp_event_base_t *base, int32_t *id)
{
    if (s_event_count == 0) {
        return false;
    }
    size_t index = (s_event_tail + TEST_MAX_EVENTS - 1) % TEST_MAX_EVENTS;
    if (base) {
        *base = s_events[index].base;
    }
    if (id) {
        *id = s_events[index].id;
    }
    return true;
}

static void clear_events(void)
{
    s_event_head = 0;
    s_event_tail = 0;
    s_event_count = 0;
}

static int s_timer_stub;
esp_err_t esp_timer_create(const esp_timer_create_args_t *args,
                           esp_timer_handle_t *out_handle)
{
    (void)args;
    if (out_handle) {
        *out_handle = &s_timer_stub;
    }
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    (void)timer;
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us)
{
    (void)timer;
    (void)period_us;
    return ESP_OK;
}

static int s_task_token;
void *xTaskGetCurrentTaskHandle(void)
{
    return &s_task_token;
}

/* ------------------------------------------------------------------------- */
/* Display/input stubs and counters.                                         */
/* ------------------------------------------------------------------------- */

static int s_clear_keyboard_calls;
static bool s_clear_keyboard_while_prompt_active;
static bool s_typing;
static int s_update_stats_calls;
static int s_passwords_poll_calls;
static int s_open_picker_calls;
static bool (*s_suppression_fn)(void);

void clear_keyboard(void)
{
    s_clear_keyboard_calls++;
    s_clear_keyboard_while_prompt_active = fido_ui_prompt_is_active();
}

bool keyboard_gui_passwords_is_typing(void)
{
    return s_typing;
}

void keyboard_gui_passwords_poll(void)
{
    s_passwords_poll_calls++;
}

void keyboard_gui_passwords_open_picker(void)
{
    s_open_picker_calls++;
}

void keyboard_gui_bt_pair_kb_prompt_for_passkey(struct menu_item *self,
                                                enum passkey_event_e event,
                                                esp_bd_addr_t bd_addr)
{
    (void)self;
    (void)event;
    (void)bd_addr;
}

void keyboard_gui_update_stats(uint32_t count)
{
    (void)count;
    s_update_stats_calls++;
}

esp_err_t lcd_hardware_init(void)
{
    return ESP_OK;
}

esp_err_t lcd_hardware_set_backlight(uint8_t brightness)
{
    (void)brightness;
    return ESP_OK;
}

esp_err_t lcd_hardware_display_on_off(bool on)
{
    (void)on;
    return ESP_OK;
}

void keyboard_gui_init_keyboard_stats(void)
{
}

void function_key_set_password_picker_callback(
    void (*fn)(void))
{
    (void)fn;
}

void function_key_set_suppression_callback(bool (*fn)(void))
{
    s_suppression_fn = fn;
}

input_event_e scancode_to_input_event(uint8_t scancode)
{
    if (scancode == SCAN_CODE_ENTER) {
        return INPUT_EVENT_ENTER;
    }
    if (scancode == 0x29) {
        return INPUT_EVENT_ESC;
    }
    if (scancode == 0x2A) {
        return INPUT_EVENT_BACKSPACE;
    }
    return INPUT_EVENT_KEYCODE;
}

char scancode_to_printable_char(bool shifted, uint8_t scancode)
{
    (void)shifted;
    return scancode == 0x04 ? 'a' : '\0';
}

/* ------------------------------------------------------------------------- */
/* Non-FIDO menu callbacks and icons (same shape as other display tests).    */
/* ------------------------------------------------------------------------- */

void ble_gap_set_passkey_callback(ble_passkey_callback callback, void *arg)
{
    (void)callback;
    (void)arg;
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
STUB_PREPARE(keyboard_gui_prepare_passwords_input)
STUB_PREPARE(keyboard_gui_prepare_passwords_delete)
STUB_PREPARE(keyboard_gui_post_passwords)
STUB_PREPARE(keyboard_gui_passwords_prepare_picker)
STUB_INPUT(keyboard_gui_passwords_handle_input)
STUB_ACTION(keyboard_gui_passwords_action)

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
STUB_ICON(keyboard_meter_reset_icon)
STUB_ICON(password_icon)
STUB_ICON(password_add_icon)
STUB_ICON(password_input_icon)
STUB_ICON(password_delete_icon)
STUB_ICON(keyboard_lock_icon)

/* ------------------------------------------------------------------------- */
/* Mock FIDO backend and test helpers.                                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    fido_ui_status_t status;
    esp_err_t get_err;
    esp_err_t set_err;
    esp_err_t reset_err;
    int get_calls;
    int set_calls;
    int reset_calls;
    bool last_set_value;
} mock_backend_t;

static mock_backend_t s_mock;

static esp_err_t mock_get_status(fido_ui_status_t *status)
{
    s_mock.get_calls++;
    if (s_mock.get_err != ESP_OK) {
        return s_mock.get_err;
    }
    *status = s_mock.status;
    status->available = true;
    return ESP_OK;
}

static esp_err_t mock_set_enabled(bool enabled)
{
    s_mock.set_calls++;
    s_mock.last_set_value = enabled;
    if (s_mock.set_err != ESP_OK) {
        return s_mock.set_err;
    }
    s_mock.status.enabled = enabled;
    return ESP_OK;
}

static esp_err_t mock_reset_credentials(void)
{
    s_mock.reset_calls++;
    if (s_mock.reset_err != ESP_OK) {
        return s_mock.reset_err;
    }
    s_mock.status.signature_counter = 0;
    s_mock.status.resident_key_count = 0;
    return ESP_OK;
}

static const fido_ui_backend_ops_t s_mock_ops = {
    .get_status = mock_get_status,
    .set_enabled = mock_set_enabled,
    .reset_credentials = mock_reset_credentials,
};

static void mock_setup(void)
{
    memset(&s_mock, 0, sizeof(s_mock));
    s_mock.status.enabled = true;
    s_mock.status.storage_ok = true;
    s_mock.status.ctap2_supported = false;
    s_mock.status.ctap2_enabled = false;
    s_mock.status.pin_supported = false;
    s_mock.status.pin_set = false;
    s_mock.status.pin_locked = false;
    s_mock.status.keys_non_resident = true;
    s_mock.status.resident_key_count = 0;
    s_mock.status.signature_counter = 7;
    s_mock.get_err = ESP_OK;
    s_mock.set_err = ESP_OK;
    s_mock.reset_err = ESP_OK;
}

static bool g_ui_initialized = false;

static void teardown_display(void)
{
    struct menu_item *cur = menu_state_get_current_menu();
    if (cur && cur->post_gui_func) {
        cur->post_gui_func(cur);
    }
    keyboard_gui_fido_reset();
    menu_enter_feedback_reset();
}

static void reset_scenario(const fido_ui_backend_ops_t *ops)
{
    if (!g_ui_initialized) {
        lv_model_reset();
        fido_ui_register_backend(NULL);
        CHECK(keyboard_gui_init() == ESP_OK);
        g_ui_initialized = true;
    }
    teardown_display();
    lv_model_reset();
    clear_events();
    s_now_us = 0;
    s_typing = false;
    s_clear_keyboard_calls = 0;
    s_clear_keyboard_while_prompt_active = false;
    s_update_stats_calls = 0;
    s_passwords_poll_calls = 0;
    s_open_picker_calls = 0;
    s_drv_post_fail = false;
    mock_setup();
    fido_ui_register_backend(ops);
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
}

static struct menu_item *current_menu(void)
{
    return menu_state_get_current_menu();
}

static bool current_is(const char *text)
{
    struct menu_item *cur = current_menu();
    return cur && cur->text && strcmp(cur->text, text) == 0;
}

static struct menu_item *focused_child(void)
{
    struct menu_item *cur = current_menu();
    return cur ? cur->focused_child : NULL;
}

static bool focused_is(const char *text)
{
    struct menu_item *child = focused_child();
    return child && child->text && strcmp(child->text, text) == 0;
}

static void send_event(input_event_e event, char ch)
{
    CHECK(menu_state_process_event(event, ch));
}

static void goto_main_menu(void)
{
    send_event(INPUT_EVENT_ENCODER_CW, 0);
    CHECK(current_is("Main Menu"));
}

static void goto_security_menu(void)
{
    if (!current_is("Main Menu")) {
        menu_return_to_keyboard_mode();
        goto_main_menu();
    }
    for (int i = 0; i < 12; i++) {
        if (focused_is("Security Key")) {
            break;
        }
        send_event(INPUT_EVENT_ENCODER_CW, 0);
    }
    CHECK(focused_is("Security Key"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Security Key"));
    menu_enter_feedback_cancel();
}

static void goto_security_child(const char *name)
{
    goto_security_menu();
    for (int i = 0; i < 8; i++) {
        if (focused_is(name)) {
            break;
        }
        send_event(INPUT_EVENT_RIGHT_ARROW, 0);
    }
    CHECK(focused_is(name));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is(name));
    menu_enter_feedback_cancel();
}

static bool security_child_exists(const char *name)
{
    struct menu_item *menu = current_menu();
    if (!menu) {
        return false;
    }
    struct menu_item *child;
    LIST_FOREACH(child, &menu->children, entry) {
        if (child->text && strcmp(child->text, name) == 0) {
            return true;
        }
    }
    return false;
}

static int security_child_count(void)
{
    struct menu_item *menu = current_menu();
    if (!menu) {
        return 0;
    }
    int count = 0;
    struct menu_item *child;
    LIST_FOREACH(child, &menu->children, entry) {
        count++;
    }
    return count;
}

/* ------------------------------------------------------------------------- */
/* Tests.                                                                    */
/* ------------------------------------------------------------------------- */

static int s_prompt_calls;
static fido_ui_action_t s_last_prompt_action;
static fido_ui_prompt_result_t s_last_prompt_result;
static int s_report_outcome_in_cb;
static void test_prompt_cb(fido_ui_action_t action,
                           fido_ui_prompt_result_t result, void *ctx);
static void reset_prompt_counters(void);

static const uint8_t SSH_HASH[FIDO_UI_APP_HASH_SIZE] = {
    0xe3, 0x06, 0x10, 0xe8, 0xa1, 0x62, 0x11, 0x59,
    0x60, 0xfe, 0x1e, 0xc2, 0x23, 0xe6, 0x52, 0x9c,
    0x9f, 0x4b, 0x6e, 0x80, 0x20, 0x0d, 0xcb, 0x5e,
    0x5c, 0x32, 0x1c, 0x8a, 0xf1, 0xe2, 0xb1, 0xbf,
};

static void test_menu_tree_and_no_backend(void)
{
    reset_scenario(NULL);
    goto_main_menu();

    static const char *const expected_root[] = {
        "Keyboard Mode", "Bluetooth", "WiFi", "LED",
        "Games", "Passwords", "About", "Security Key"
    };
    struct menu_item *root = current_menu();
    CHECK(root != NULL);
    size_t idx = 0;
    struct menu_item *child;
    LIST_FOREACH(child, &root->children, entry) {
        CHECK(idx < sizeof(expected_root) / sizeof(expected_root[0]));
        if (idx < sizeof(expected_root) / sizeof(expected_root[0])) {
            CHECK(strcmp(child->text, expected_root[idx]) == 0);
        }
        idx++;
    }
    CHECK(idx == sizeof(expected_root) / sizeof(expected_root[0]));

    goto_security_menu();
    static const char *const expected_children[] = {
        "Status", "Enable / Disable", "Reset Credentials"
    };
    CHECK(security_child_count() == 3);
    idx = 0;
    LIST_FOREACH(child, &current_menu()->children, entry) {
        if (idx < 3) {
            CHECK(strcmp(child->text, expected_children[idx]) == 0);
        }
        idx++;
    }
    CHECK(!security_child_exists("PIN Settings"));
    CHECK(focused_is("Status"));

    /* Status without a backend must be explicit and never fake state. */
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Status"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_exact("State: Unsupported"));
    CHECK(visible_text_exact("Backend: Unavailable"));
    CHECK(!visible_text_contains("Enabled"));
    CHECK(!visible_text_contains("Disabled"));
    CHECK(!visible_text_contains("Storage: OK"));
    CHECK(!visible_text_contains("Counter:"));
    CHECK(visible_text_exact("Unsupported"));
    /* Navigation wraps and Esc returns to Security Key. */
    send_event(INPUT_EVENT_ENCODER_CW, 0);
    CHECK(visible_text_exact("State: Unsupported"));
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));

    /* Enable/Disable unavailable: explicit unsupported and Enter is no-op. */
    goto_security_child("Enable / Disable");
    CHECK(visible_text_exact("State: Unsupported"));
    CHECK(visible_text_exact("Backend: Unavailable"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Enable / Disable"));
    CHECK(s_mock.set_calls == 0);
    CHECK(s_mock.reset_calls == 0);
    CHECK(!visible_text_contains("Enabled"));
    CHECK(!visible_text_contains("Disabled"));
    CHECK(!menu_enter_feedback_is_active());
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));

    /* Reset unavailable: no confirmation reset call on Enter/Esc/timeout. */
    goto_security_child("Reset Credentials");
    CHECK(visible_text_exact("State: Unsupported"));
    CHECK(visible_text_exact("Backend: Unavailable"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.reset_calls == 0);
    CHECK(!visible_text_contains("Credentials reset"));
    advance_ms(11000);
    fido_ui_poll();
    CHECK(s_mock.reset_calls == 0);
    CHECK(current_is("Reset Credentials"));
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));

    /* Prompt requests reject without backend, no prompt, no callback. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) != ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());
}

static int s_prompt_calls;
static fido_ui_action_t s_last_prompt_action;
static fido_ui_prompt_result_t s_last_prompt_result;
static int s_report_outcome_in_cb; /* 0 none, 1 success, -1 failure */
static bool s_cancel_in_reserved_hook;
static int s_reserved_hook_cancel_rc;
static uint32_t s_reserved_hook_seq;
static int s_reserved_hook_calls;

#ifdef FIDO_UI_TEST_HOOKS
void fido_ui_test_prompt_reserved_hook(uint32_t seq)
{
    s_reserved_hook_calls++;
    s_reserved_hook_seq = seq;
    if (s_cancel_in_reserved_hook) {
        s_cancel_in_reserved_hook = false;
        s_reserved_hook_cancel_rc = (int)fido_ui_prompt_cancel();
    }
}
#endif

static void test_prompt_cb(fido_ui_action_t action,
                           fido_ui_prompt_result_t result, void *ctx)
{
    (void)ctx;
    s_prompt_calls++;
    s_last_prompt_action = action;
    s_last_prompt_result = result;
    if (s_report_outcome_in_cb != 0) {
        fido_ui_prompt_report_outcome(s_report_outcome_in_cb > 0);
    }
}

static void reset_prompt_counters(void)
{
    s_prompt_calls = 0;
    s_last_prompt_action = FIDO_UI_ACTION_REGISTER;
    s_last_prompt_result = FIDO_UI_PROMPT_CONFIRMED;
    s_report_outcome_in_cb = 0;
}

typedef struct {
    int id;
    int calls;
    fido_ui_action_t action;
    fido_ui_prompt_result_t result;
} reentrant_prompt_ctx_t;

static reentrant_prompt_ctx_t *s_reenter_first;
static reentrant_prompt_ctx_t *s_reenter_second;
static int s_reenter_request_rc = -999;

static const uint8_t ALT_HASH[FIDO_UI_APP_HASH_SIZE] = {
    0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
};

static void reentrant_prompt_cb(fido_ui_action_t action,
                                fido_ui_prompt_result_t result, void *ctx)
{
    reentrant_prompt_ctx_t *req = (reentrant_prompt_ctx_t *)ctx;
    if (!req) {
        return;
    }
    req->calls++;
    req->action = action;
    req->result = result;
    if (req == s_reenter_first && req->calls == 1 && s_reenter_second) {
        /* Re-enter the prompt API from the callback after the reservation
         * was released; the new request must remain intact. */
        s_reenter_request_rc = fido_ui_prompt_request(
            FIDO_UI_ACTION_LOGIN, ALT_HASH, reentrant_prompt_cb,
            s_reenter_second);
    }
}

static void test_status_and_toggle_with_backend(void)
{
    reset_scenario(&s_mock_ops);
    /* Set state after reset_scenario and rebuild the menu tree so the
     * capability-gated PIN Settings child is present. */
    s_mock.status.enabled = true;
    s_mock.status.storage_ok = true;
    s_mock.status.ctap2_supported = true;
    s_mock.status.ctap2_enabled = true;
    s_mock.status.pin_supported = true;
    s_mock.status.pin_set = true;
    s_mock.status.keys_non_resident = true;
    s_mock.status.signature_counter = 42;
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();

    goto_security_child("Status");
    CHECK(visible_text_exact("State: Enabled"));
    CHECK(visible_text_contains("Mode: U2F/SSH  CTAP2: On"));
    CHECK(visible_text_contains("Counter: 42  Keys: Non-resident"));
    CHECK(visible_text_contains("Storage: OK  PIN: Set"));
    CHECK(!any_text_contains("private"));
    CHECK(!any_text_contains("handle"));

    /* Disabled/storage error/PIN not set/CTAP2 off. */
    s_mock.status.enabled = false;
    s_mock.status.storage_ok = false;
    s_mock.status.ctap2_enabled = false;
    s_mock.status.pin_set = false;
    s_mock.status.signature_counter = 0;
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Status"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_exact("State: Disabled"));
    CHECK(visible_text_contains("CTAP2: Off"));
    CHECK(visible_text_contains("Counter: 0  Keys: Non-resident"));
    CHECK(visible_text_contains("Storage error  PIN: Not set"));
    CHECK(visible_text_exact("Disabled"));

    /* Worker initializing/resetting: explicit non-error status, fail closed. */
    s_mock.status.initializing = true;
    send_event(INPUT_EVENT_ESC, 0);
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Status"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_contains("Initializing...  PIN: Not set"));
    s_mock.status.initializing = false;

    /* Resident keys and locked PIN hints. */
    s_mock.status.enabled = true;
    s_mock.status.storage_ok = true;
    s_mock.status.keys_non_resident = false;
    s_mock.status.resident_key_count = 3;
    s_mock.status.pin_locked = true;
    send_event(INPUT_EVENT_ESC, 0);
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Status"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_contains("Keys: 3 resident"));
    CHECK(visible_text_contains("PIN: Locked"));

    /* PIN unsupported => PIN: Off. */
    s_mock.status.pin_supported = false;
    s_mock.status.pin_locked = false;
    send_event(INPUT_EVENT_ESC, 0);
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Status"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_contains("PIN: Off"));

    /* Status read error is explicit error and never fake state. */
    s_mock.get_err = ESP_FAIL;
    send_event(INPUT_EVENT_ESC, 0);
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Status"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_exact("State: Error"));
    CHECK(visible_text_exact("Backend: Read failed"));
    CHECK(!visible_text_contains("Enabled"));
    s_mock.get_err = ESP_OK;
    send_event(INPUT_EVENT_ESC, 0);

    /* Toggle: exact inverse set_enabled once and refreshed status. */
    s_mock.status.enabled = true;
    goto_security_child("Enable / Disable");
    CHECK(visible_text_exact("State: Enabled"));
    CHECK(visible_text_exact("Enter: Disable"));
    s_mock.set_calls = 0;
    s_mock.last_set_value = true;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.set_calls == 1);
    CHECK(s_mock.last_set_value == false);
    CHECK(visible_text_exact("State: Disabled"));
    CHECK(visible_text_exact("Enter: Enable"));
    CHECK(visible_text_exact("Disabled"));
    menu_enter_feedback_cancel();
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.set_calls == 2);
    CHECK(s_mock.last_set_value == true);
    CHECK(visible_text_exact("State: Enabled"));
    CHECK(visible_text_exact("Enabled"));
    menu_enter_feedback_cancel();

    /* Backend failure: Update failed and state remains consistent. */
    s_mock.set_calls = 0;
    s_mock.set_err = ESP_FAIL;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.set_calls == 1);
    CHECK(visible_text_exact("Update failed"));
    CHECK(visible_text_exact("State: Enabled"));
    CHECK(!visible_text_exact("Disabled"));
    CHECK(!menu_enter_feedback_is_active());
    s_mock.set_err = ESP_OK;

    /* Unreadable status at Enter: no backend call, no fake success. */
    s_mock.set_calls = 0;
    s_mock.get_err = ESP_FAIL;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.set_calls == 0);
    CHECK(visible_text_exact("State: Enabled"));
    s_mock.get_err = ESP_OK;
}

static void test_reset_flow(void)
{
    reset_scenario(&s_mock_ops);
    s_mock.status.enabled = true;
    s_mock.status.signature_counter = 5;
    s_mock.reset_calls = 0;
    goto_security_child("Reset Credentials");
    CHECK(current_is("Reset Credentials"));
    CHECK(s_mock.reset_calls == 0);
    CHECK(visible_text_exact("Reset SSH keys?"));
    CHECK(visible_text_exact("Erases all SSH keys"));
    CHECK(visible_text_exact("Enter=Confirm Esc=Cancel"));

    /* Esc cancels without reset. */
    s_mock.reset_calls = 0;
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));
    CHECK(s_mock.reset_calls == 0);

    /* 10 s timeout auto-cancels without reset and is not preempted by the
     * 5 s menu inactivity timeout while confirmation is active. */
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Reset Credentials"));
    menu_enter_feedback_cancel();
    s_mock.reset_calls = 0;
    advance_ms(5000);
    fido_ui_poll();
    menu_state_update_timeout();
    CHECK(current_is("Reset Credentials"));
    advance_ms(4999);
    fido_ui_poll();
    menu_state_update_timeout();
    CHECK(current_is("Reset Credentials"));
    CHECK(s_mock.reset_calls == 0);
    advance_ms(1);
    fido_ui_poll();
    CHECK(current_is("Security Key"));
    CHECK(s_mock.reset_calls == 0);

    /* Enter confirms exactly once, refreshes status, shows success; repeated
     * Enter does not issue a second reset. */
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Reset Credentials"));
    menu_enter_feedback_cancel();
    int get_before = s_mock.get_calls;
    s_mock.reset_calls = 0;
    s_mock.status.signature_counter = 5;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.reset_calls == 1);
    CHECK(s_mock.get_calls > get_before);
    CHECK(visible_text_exact("Credentials reset"));
    CHECK(s_mock.status.signature_counter == 0);
    CHECK(visible_text_contains("State: Enabled"));
    menu_enter_feedback_cancel();
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.reset_calls == 1);
    CHECK(current_is("Reset Credentials"));
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));

    /* Reset failure shows Reset failed, stays consistent, no double call. */
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("Reset Credentials"));
    menu_enter_feedback_cancel();
    s_mock.reset_calls = 0;
    s_mock.reset_err = ESP_FAIL;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.reset_calls == 1);
    CHECK(visible_text_exact("Reset failed"));
    CHECK(!visible_text_contains("Credentials reset"));
    CHECK(!menu_enter_feedback_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.reset_calls == 1);
    CHECK(current_is("Reset Credentials"));
    s_mock.reset_err = ESP_OK;
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));

    /* Registered backend with failed get_status on Reset shows explicit error,
     * starts no confirmation timer and never calls reset. */
    s_mock.get_err = ESP_FAIL;
    s_mock.reset_calls = 0;
    goto_security_child("Reset Credentials");
    CHECK(current_is("Reset Credentials"));
    CHECK(visible_text_exact("State: Error"));
    CHECK(visible_text_exact("Backend: Read failed"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_mock.reset_calls == 0);
    advance_ms(FIDO_UI_RESET_CONFIRM_TIMEOUT_MS + 1000);
    fido_ui_poll();
    CHECK(current_is("Reset Credentials"));
    CHECK(s_mock.reset_calls == 0);
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));
    s_mock.get_err = ESP_OK;
}

static void test_pin_gating_and_guidance(void)
{
    /* ctap2_supported false => hidden even if pin_supported true. */
    reset_scenario(&s_mock_ops);
    s_mock.status.ctap2_supported = false;
    s_mock.status.pin_supported = true;
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    goto_security_menu();
    CHECK(security_child_count() == 3);
    CHECK(!security_child_exists("PIN Settings"));
    send_event(INPUT_EVENT_ESC, 0);

    /* ctap2 true but pin_supported false => hidden. */
    s_mock.status.ctap2_supported = true;
    s_mock.status.pin_supported = false;
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    goto_security_menu();
    CHECK(security_child_count() == 3);
    CHECK(!security_child_exists("PIN Settings"));
    send_event(INPUT_EVENT_ESC, 0);

    /* Both capabilities true => PIN Settings present, 4 children. */
    s_mock.status.ctap2_supported = true;
    s_mock.status.pin_supported = true;
    s_mock.status.pin_set = true;
    s_mock.status.pin_locked = false;
    CHECK(menu_state_init());
    menu_return_to_keyboard_mode();
    goto_security_menu();
    CHECK(security_child_count() == 4);
    CHECK(security_child_exists("PIN Settings"));
    goto_security_child("PIN Settings");
    CHECK(visible_text_exact("PIN: Set"));
    CHECK(visible_text_exact("Enter PIN on computer"));

    /* No host PIN input path and no PIN collection: printable keycodes and
     * masked textarea widgets must not appear or change the screen. */
    int get_before = s_mock.get_calls;
    send_event(INPUT_EVENT_KEYCODE, '1');
    send_event(INPUT_EVENT_KEYCODE, '2');
    send_event(INPUT_EVENT_KEYCODE, '3');
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("PIN Settings"));
    CHECK(s_mock.get_calls == get_before);
    CHECK(!any_text_contains("123"));
    CHECK(!visible_text_contains("123"));
    CHECK(live_scrollable_containers() == 0);

    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));
    s_mock.status.pin_set = false;
    s_mock.status.pin_locked = true;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("PIN Settings"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_exact("PIN: Locked"));
    send_event(INPUT_EVENT_ESC, 0);

    s_mock.status.pin_locked = false;
    s_mock.status.pin_set = false;
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(current_is("PIN Settings"));
    menu_enter_feedback_cancel();
    CHECK(visible_text_exact("PIN: Not set"));
}

static void test_prompt_identity_and_inputs(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    goto_security_menu();
    CHECK(current_is("Security Key"));

    /* Request while in menu; event is queued then shown in GUI context. */
    int release_before = s_clear_keyboard_calls;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    CHECK(s_clear_keyboard_calls == release_before);
    CHECK(!fido_ui_prompt_is_active());
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(s_clear_keyboard_calls == release_before + 1);
    CHECK(!s_clear_keyboard_while_prompt_active);
    CHECK(visible_text_exact("SSH Register"));
    CHECK(visible_text_exact("App e30610e8a1621159"));
    CHECK(visible_text_exact("Enter=OK Esc=Cancel"));
    CHECK(visible_text_exact("Waiting"));
    CHECK(!any_text_contains("e30610e8a162115960fe1ec223e6529c"));
    CHECK(live_scrollable_containers() == 0);

    /* Encoder/arrows/keycodes are consumed and ignored. */
    send_event(INPUT_EVENT_ENCODER_CW, 0);
    send_event(INPUT_EVENT_ENCODER_CCW, 0);
    send_event(INPUT_EVENT_RIGHT_ARROW, 0);
    send_event(INPUT_EVENT_LEFT_ARROW, 0);
    send_event(INPUT_EVENT_UP_ARROW, 0);
    send_event(INPUT_EVENT_DOWN_ARROW, 0);
    send_event(INPUT_EVENT_KEYCODE, 'x');
    send_event(INPUT_EVENT_TAB, 0);
    CHECK(fido_ui_prompt_is_active());
    CHECK(s_prompt_calls == 0);
    CHECK(current_is("Security Key"));
    CHECK(visible_text_exact("SSH Register"));

    /* Menu timeout is suspended during the modal prompt. */
    advance_ms(6000);
    menu_state_update_timeout();
    CHECK(current_is("Security Key"));
    CHECK(fido_ui_prompt_is_active());

    /* Second concurrent request is rejected with no second prompt/callback. */
    int saved_calls = s_prompt_calls;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) != ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == saved_calls);
    CHECK(fido_ui_prompt_is_active());
    CHECK(visible_text_exact("SSH Register"));

    /* Backspace cancels prompt only: underlying menu unchanged. */
    send_event(INPUT_EVENT_BACKSPACE, 0);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(current_is("Security Key"));
    CHECK(visible_text_exact("Cancelled"));

    /* Result banner is visual-only: next menu event is consumed to dismiss
     * it, never feeds the underlying menu; timeout is resumed on finish. */
    CHECK(fido_ui_prompt_dismiss_feedback_pending());
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Security Key"));
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    advance_ms(5001);
    menu_state_update_timeout();
    CHECK(current_is("Keyboard Meter"));

    /* Login prompt in keyboard mode: Enter confirms once, no menu feedback,
     * report outcome updates feedback to Success. */
    reset_prompt_counters();
    s_report_outcome_in_cb = 1;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(menu_state_accept_keys());
    CHECK(visible_text_exact("SSH Login"));
    CHECK(visible_text_exact("App e30610e8a1621159"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_action == FIDO_UI_ACTION_LOGIN);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!menu_state_accept_keys());
    CHECK(!menu_enter_feedback_is_active());
    CHECK(visible_text_exact("Success"));
    CHECK(!any_text_contains("private"));
    /* Rapid second Enter during feedback banner cannot reach menu/re-prompt. */
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);

    /* Failed outcome updates feedback to Failed. */
    reset_prompt_counters();
    s_report_outcome_in_cb = -1;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(visible_text_exact("Failed"));

    /* Poll hides feedback after its brief display window. */
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
    CHECK(!visible_text_exact("Failed"));
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());

    /* Esc cancels; report_outcome does not affect cancel. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    fido_ui_prompt_report_outcome(true);
    fido_ui_poll();
    CHECK(visible_text_exact("Cancelled"));
}

static void test_prompt_timeout_and_busy_guards(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();

    /* Timeout at exactly 30 s from show, callback once. */
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    advance_ms(29999);
    fido_ui_poll();
    CHECK(fido_ui_prompt_is_active());
    CHECK(s_prompt_calls == 0);
    advance_ms(1);
    fido_ui_poll();
    CHECK(!fido_ui_prompt_is_active());
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_TIMED_OUT);
    CHECK(visible_text_exact("Timed out"));
    advance_ms(1);
    fido_ui_poll();
    CHECK(s_prompt_calls == 1);

    /* Unavailable/disabled backend rejects prompt without callback. */
    reset_scenario(NULL);
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) != ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(live_prompt_overlay_objects() == 0);

    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    s_mock.status.enabled = false;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) != ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());

    /* Status read error rejects request. */
    s_mock.status.enabled = true;
    s_mock.get_err = ESP_FAIL;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) != ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 0);
    s_mock.get_err = ESP_OK;

    /* Password typing job active: queued request finishes Busy, no prompt. */
    s_typing = true;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_BUSY);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(live_prompt_overlay_objects() == 0);
    s_typing = false;
}

static void test_input_gate_consumes_keys_and_blocks_host(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();

    /* Keyboard mode (menu inactive): normal typing goes to host. */
    CHECK(current_is("Keyboard Meter"));
    CHECK(!menu_state_accept_keys());
    uint8_t a_press[1] = {0x04};
    s_update_stats_calls = 0;
    CHECK(!keyboard_gui_handle_key_input(0, a_press, 1, false));
    CHECK(s_update_stats_calls == 1);

    /* Start prompt while typing/keyboard mode: gate captures and posts GUI
     * events; host output is blocked and prompt takes the key event. */
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(menu_state_accept_keys());
    uint8_t *scan = a_press;
    s_update_stats_calls = 0;
    CHECK(keyboard_gui_handle_key_input(0, scan, 1, false));
    CHECK(s_update_stats_calls == 0);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(s_prompt_calls == 0);

    /* Key release is consumed too (not forwarded to host). */
    uint8_t release[1] = {0};
    CHECK(keyboard_gui_handle_key_input(0, release, 1, false));

    /* Enter key is captured, delivered to prompt, confirms exactly once. */
    uint8_t enter_press[1] = {SCAN_CODE_ENTER};
    CHECK(keyboard_gui_handle_key_input(0, enter_press, 1, false));
    pump_events();
    CHECK(!fido_ui_prompt_is_active());
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    CHECK(!menu_enter_feedback_is_active());
    CHECK(!menu_state_accept_keys());

    /* Normal typing gate restored after prompt end. */
    uint8_t release2[1] = {0};
    CHECK(!keyboard_gui_handle_key_input(0, release2, 1, false));
    s_update_stats_calls = 0;
    CHECK(!keyboard_gui_handle_key_input(0, a_press, 1, false));
    CHECK(s_update_stats_calls == 1);
}

static void test_prompt_overlay_lifecycle_and_cleanup(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    size_t baseline = live_objects();
    size_t baseline_overlay = live_prompt_overlay_objects();
    CHECK(baseline_overlay == 0);

    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(prompt_layout_fits_panel());
    size_t first_objects = live_objects();
    size_t overlay_objects = live_prompt_overlay_objects();
    CHECK(first_objects > baseline);
    CHECK(overlay_objects > 0);
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(s_prompt_calls == 1);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    CHECK(live_objects() == first_objects);

    /* Many prompts reuse the static overlay: no object or timer growth. */
    for (int i = 0; i < 25; i++) {
        reset_prompt_counters();
        CHECK(fido_ui_prompt_request((i % 2) ? FIDO_UI_ACTION_LOGIN
                                            : FIDO_UI_ACTION_REGISTER,
                                     SSH_HASH, test_prompt_cb, NULL) == ESP_OK);
        pump_events();
        CHECK(fido_ui_prompt_is_active());
        CHECK(prompt_layout_fits_panel());
        if (i % 3 == 0) {
            send_event(INPUT_EVENT_ENTER, 0);
            CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
        } else if (i % 3 == 1) {
            send_event(INPUT_EVENT_ESC, 0);
            CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
        } else {
            advance_ms(FIDO_UI_PROMPT_TIMEOUT_MS);
            fido_ui_poll();
            CHECK(s_last_prompt_result == FIDO_UI_PROMPT_TIMED_OUT);
        }
        CHECK(live_objects() == first_objects);
        CHECK(live_prompt_overlay_objects() == overlay_objects);
        advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
        fido_ui_poll();
        CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    }
    CHECK(live_objects() == first_objects);
    CHECK(live_scrollable_containers() == 0);

    /* Screen entries/exits also balance objects. */
    menu_return_to_keyboard_mode();
    size_t screen_baseline = live_objects();
    for (int i = 0; i < 5; i++) {
        goto_security_child("Status");
        CHECK(live_objects() > screen_baseline);
        send_event(INPUT_EVENT_ESC, 0);
        CHECK(current_is("Security Key"));
        CHECK(live_objects() < screen_baseline + 5);
        send_event(INPUT_EVENT_ESC, 0);
        CHECK(current_is("Main Menu"));
        goto_security_menu();
    }
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Main Menu"));
}

static void run_reentrant_prompt_case(int mode)
{
    /* mode 0: normal finish; mode 1: busy rejection; mode 2: overlay error. */
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    reentrant_prompt_ctx_t first = {0};
    reentrant_prompt_ctx_t second = {0};
    first.id = 1;
    second.id = 2;
    s_reenter_first = &first;
    s_reenter_second = &second;
    s_reenter_request_rc = -999;
    if (mode == 1) {
        s_typing = true;
    } else if (mode == 2) {
        s_lv_fail_alloc = 0;
    }

    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 reentrant_prompt_cb, &first) == ESP_OK);
    CHECK(pump_one_event());
    if (mode == 0) {
        CHECK(fido_ui_prompt_is_active());
        CHECK(first.calls == 0);
        CHECK(visible_text_exact("SSH Register"));
        send_event(INPUT_EVENT_ENTER, 0);
        CHECK(first.result == FIDO_UI_PROMPT_CONFIRMED);
    } else if (mode == 1) {
        CHECK(!fido_ui_prompt_is_active());
        CHECK(first.result == FIDO_UI_PROMPT_BUSY);
        s_typing = false;
    } else {
        CHECK(!fido_ui_prompt_is_active());
        CHECK(first.result == FIDO_UI_PROMPT_ERROR);
        CHECK(live_prompt_overlay_objects() == 0);
        s_lv_fail_alloc = -1;
    }
    CHECK(first.calls == 1);
    CHECK(first.action == FIDO_UI_ACTION_REGISTER);
    CHECK(second.calls == 0);
    /* The callback's reentrant request must return OK and its pending
     * action/callback/context/app_line must survive the old finish path. */
    CHECK(s_reenter_request_rc == ESP_OK);

    CHECK(pump_one_event());
    CHECK(fido_ui_prompt_is_active());
    CHECK(second.calls == 0);
    CHECK(visible_text_exact("SSH Login"));
    CHECK(visible_text_exact("App 1111111111111111"));
    CHECK(visible_text_exact("Waiting"));
    CHECK(prompt_layout_fits_panel());

    send_event(INPUT_EVENT_ESC, 0);
    CHECK(second.calls == 1);
    CHECK(second.action == FIDO_UI_ACTION_LOGIN);
    CHECK(second.result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(first.calls == 1);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!pump_one_event());
    s_reenter_first = NULL;
    s_reenter_second = NULL;
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
}

static void test_prompt_reentrant_request_paths(void)
{
    run_reentrant_prompt_case(0);
    run_reentrant_prompt_case(1);
    run_reentrant_prompt_case(2);
}

static void test_prompt_validation_post_failure_and_async_outcome(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();

    /* Invalid args reject without reservation/prompt/callback. */
    CHECK(fido_ui_get_status(NULL) == ESP_ERR_INVALID_ARG);
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, NULL,
                                 test_prompt_cb, NULL) == ESP_ERR_INVALID_ARG);
    CHECK(fido_ui_prompt_request((fido_ui_action_t)99, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_ERR_INVALID_ARG);
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH, NULL,
                                 NULL) == ESP_ERR_INVALID_ARG);
    pump_events();
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(live_prompt_overlay_objects() == 0);

    /* Queue post failure must clear pending and release reservation. */
    s_drv_post_fail = true;
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_FAIL);
    s_drv_post_fail = false;
    pump_events();
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(live_prompt_overlay_objects() == 0);

    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(s_prompt_calls == 1);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());

    /* Async report_outcome after the callback returns updates the visible
     * result banner on the next poll. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(visible_text_exact("Done"));
    CHECK(visible_text_exact("Confirmed"));
    fido_ui_prompt_report_outcome(true);
    fido_ui_poll();
    CHECK(visible_text_exact("Success"));
    CHECK(!visible_text_exact("Confirmed"));

    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(visible_text_exact("Confirmed"));
    fido_ui_prompt_report_outcome(false);
    fido_ui_poll();
    CHECK(visible_text_exact("Failed"));
    CHECK(!visible_text_exact("Confirmed"));
}

static void test_prompt_cancel_generations_and_reservation(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    s_cancel_in_reserved_hook = false;
    s_reserved_hook_cancel_rc = -999;
    s_reserved_hook_seq = 0;
    s_reserved_hook_calls = 0;

    /* Cancel during the reservation/preparation window (after the claim is
     * taken but before the pending payload is filled/published): the cancel
     * API sees the preparing generation, queues a tagged cancel, and the
     * fully populated request is cancelled once without dropping callback. */
    s_cancel_in_reserved_hook = true;
    size_t baseline = live_objects();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    CHECK(s_reserved_hook_calls == 1);
    CHECK(s_reserved_hook_seq != 0);
    CHECK(s_reserved_hook_cancel_rc == ESP_OK);
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_action == FIDO_UI_ACTION_LOGIN);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    CHECK(!visible_text_exact("SSH Login"));
    CHECK(live_objects() == baseline);
    CHECK(fido_ui_prompt_cancel() == ESP_ERR_INVALID_STATE);
    /* Advancing past the prompt timeout must not produce a duplicate
     * callback for the already-cancelled request. */
    advance_ms(FIDO_UI_PROMPT_TIMEOUT_MS + 1000);
    fido_ui_poll();
    CHECK(s_prompt_calls == 1);

    /* New request immediately after the reservation race works and can be
     * confirmed normally. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    CHECK(s_reserved_hook_calls == 2);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();

    /* Two consecutive prompts with a stale cancel event queued for the first
     * one: the stale event must not cancel the newer prompt. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(fido_ui_prompt_cancel() == ESP_OK); /* queues tagged cancel event */
    /* Finish prompt A directly in GUI context so the cancel event stays in
     * the queue as a stale event for the next prompt. */
    CHECK(fido_ui_prompt_handle_input(INPUT_EVENT_ESC, 0));
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();

    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    /* Queue now holds [stale cancel token(seq A), request token(seq B)]. */
    pump_events();
    CHECK(s_prompt_calls == 0);
    CHECK(fido_ui_prompt_is_active());
    CHECK(visible_text_exact("SSH Login"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();

    /* Duplicate/concurrent cancels for the same prompt schedule at most one
     * callback and release the reservation so a later prompt works. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(fido_ui_prompt_cancel() == ESP_ERR_INVALID_STATE);
    /* A late event/poll after cancel must not double-call or cancel a new
     * prompt. */
    advance_ms(FIDO_UI_PROMPT_TIMEOUT_MS + 1000);
    fido_ui_poll();
    CHECK(s_prompt_calls == 1);

    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
}

static void test_keyboard_gui_fido_reset_cleanup(void)
{
    /* Pending request + active screen: reset deletes the screen and delivers
     * CANCELLED exactly once before clearing the pending request. */
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    /* Prime the one-time menu Enter-feedback overlay so the baseline
     * includes it; Reset cleanup must only remove FIDO-owned UI. */
    goto_security_child("Status");
    menu_return_to_keyboard_mode();
    size_t baseline = live_objects();
    size_t baseline_overlay = live_prompt_overlay_objects();
    goto_security_child("Status");
    CHECK(live_objects() > baseline);
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    CHECK(!fido_ui_prompt_is_active());
    keyboard_gui_fido_reset();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(live_objects() == baseline);
    keyboard_gui_fido_reset();
    CHECK(s_prompt_calls == 1);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(live_objects() == baseline);

    /* Active prompt + active Reset screen: reset deletes both UI trees,
     * cancels once and clears the reset timer so polling cannot touch freed
     * state. */
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    goto_security_child("Status");
    menu_return_to_keyboard_mode();
    baseline = live_objects();
    baseline_overlay = live_prompt_overlay_objects();
    goto_security_child("Reset Credentials");
    CHECK(current_is("Reset Credentials"));
    CHECK(live_objects() > baseline);
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(prompt_layout_fits_panel());
    CHECK(live_prompt_overlay_objects() > baseline_overlay);
    CHECK(s_prompt_calls == 0);
    s_mock.reset_calls = 0;
    keyboard_gui_fido_reset();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(live_prompt_overlay_objects() == baseline_overlay);
    CHECK(live_objects() == baseline);
    advance_ms(FIDO_UI_RESET_CONFIRM_TIMEOUT_MS + 1000);
    fido_ui_poll();
    CHECK(s_mock.reset_calls == 0);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(current_is("Reset Credentials"));
}

static void test_password_picker_event_handler_prompt_guard(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    goto_security_child("Reset Credentials");
    CHECK(current_is("Reset Credentials"));
    CHECK(any_text_contains("Reset SSH keys?"));

    /* Capture the exact OPEN_PASSWORD_PICKER_EVENT queued by the inactive
     * request path, then dispatch it through the registered handler. */
    int open_before = s_open_picker_calls;
    keyboard_gui_passwords_request_open();
    esp_event_base_t open_base = NULL;
    int32_t open_id = -1;
    CHECK(last_queued_event(&open_base, &open_id));
    CHECK(open_base != NULL);
    pump_events();
    CHECK(s_open_picker_calls == open_before + 1);
    CHECK(current_is("Reset Credentials"));
    CHECK(!fido_ui_prompt_is_active());

    /* With a prompt active, queue the same event directly (bypassing the
     * request-side guard) so the registered handler itself must reject it. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(current_is("Reset Credentials"));
    CHECK(any_text_contains("Reset SSH keys?"));
    CHECK(visible_text_exact("SSH Register"));
    open_before = s_open_picker_calls;
    CHECK(drv_loop_post_event(open_base, open_id, NULL, 0, 0) == ESP_OK);
    pump_events();
    CHECK(s_open_picker_calls == open_before);
    CHECK(fido_ui_prompt_is_active());
    CHECK(current_is("Reset Credentials"));
    CHECK(any_text_contains("Reset SSH keys?"));
    CHECK(visible_text_exact("SSH Register"));
    CHECK(s_prompt_calls == 0);

    /* After the prompt ends, the same handler accepts the event again. */
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
    CHECK(drv_loop_post_event(open_base, open_id, NULL, 0, 0) == ESP_OK);
    pump_events();
    CHECK(s_open_picker_calls == open_before + 1);
    CHECK(current_is("Reset Credentials"));
    CHECK(any_text_contains("Reset SSH keys?"));
}

static void test_function_key_prompt_suppression_mapping(void)
{
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    CHECK(s_suppression_fn == fido_ui_prompt_is_active);
    CHECK(!s_suppression_fn());

    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(s_suppression_fn());
    int open_before = s_open_picker_calls;
    keyboard_gui_passwords_request_open();
    pump_events();
    CHECK(s_open_picker_calls == open_before);

    send_event(INPUT_EVENT_ESC, 0);
    CHECK(!s_suppression_fn());
    keyboard_gui_passwords_request_open();
    pump_events();
    CHECK(s_open_picker_calls == open_before + 1);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
}

static void test_fido_helper_formatting(void)
{
    char line[FIDO_UI_APP_LINE_MAX_LEN];
    fido_ui_format_app_identity(SSH_HASH, line);
    CHECK(strcmp(line, "App e30610e8a1621159") == 0);
    fido_ui_format_app_identity(SSH_HASH, NULL);
    CHECK(FIDO_UI_PROMPT_TIMEOUT_MS == 30000u);
    CHECK(FIDO_UI_RESET_CONFIRM_TIMEOUT_MS == 10000u);
    CHECK(FIDO_UI_APP_HASH_DISPLAY_BYTES == 8u);
    CHECK(LCD_WIDTH == 284);
    CHECK(LCD_HEIGHT == 76);
    CHECK(FIDO_CONTENT_HEIGHT_PX == 59u);
    CHECK(FIDO_HEADER_HEIGHT_PX == 15u);
    CHECK(FIDO_PROMPT_CARD_BORDER_PX == 2u);
    CHECK(FIDO_PROMPT_PAD_PX == 1u);
    CHECK(FIDO_PROMPT_WIDTH_PX == 278u);
    CHECK(FIDO_PROMPT_HEIGHT_PX == 70u);
    CHECK(FIDO_PROMPT_CONTENT_HEIGHT_PX == 55u);
    CHECK(FIDO_PROMPT_LINES_HEIGHT_PX == 35u);
}


static void test_prompt_async_cancel(void)
{
    /* No pending/active prompt: cancel reports invalid state and queues
     * nothing. */
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    CHECK(fido_ui_prompt_cancel() == ESP_ERR_INVALID_STATE);
    CHECK(!pump_one_event());
    CHECK(s_prompt_calls == 0);
    CHECK(!fido_ui_prompt_is_active());

    /* Cancel before the queued request event is shown: callback once with
     * CANCELLED, no overlay, no feedback, reservation released. */
    size_t baseline = live_objects();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    CHECK(!visible_text_exact("SSH Register"));
    CHECK(!visible_text_exact("Cancelled"));
    CHECK(live_prompt_overlay_objects() == 0);
    CHECK(live_objects() == baseline);
    CHECK(fido_ui_prompt_cancel() == ESP_ERR_INVALID_STATE);

    /* Immediately following request works normally (no stuck reservation). */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    CHECK(!fido_ui_prompt_is_active());
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();

    /* Active cancel while in the Security Key menu: overlay hidden with no
     * stuck feedback/modal, underlying menu preserved and interactive,
     * callback once, input gate restored. */
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    /* Prime the persistent hidden overlay so live-object baselines include
     * it, then navigate to the menu screen. */
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    send_event(INPUT_EVENT_ESC, 0);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
    reset_prompt_counters();
    goto_security_menu();
    CHECK(current_is("Security Key"));
    baseline = live_objects();
    size_t baseline_overlay = live_prompt_overlay_objects();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(visible_text_exact("SSH Register"));
    CHECK(menu_state_accept_keys());
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    /* Cancel is applied by the registered GUI-loop cancel event. */
    CHECK(s_prompt_calls == 0);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    CHECK(!visible_text_exact("SSH Register"));
    CHECK(!visible_text_exact("Cancelled"));
    CHECK(live_objects() == baseline);
    CHECK(live_prompt_overlay_objects() == baseline_overlay);
    CHECK(current_is("Security Key"));
    CHECK(menu_state_accept_keys());
    menu_enter_feedback_cancel();
    /* Underlying menu receives input normally after cancel. */
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(current_is("Main Menu"));
    menu_return_to_keyboard_mode();
    CHECK(current_is("Keyboard Meter"));

    /* Active cancel in keyboard mode restores host typing and allows a new
     * prompt to complete normally. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(menu_state_accept_keys());
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!menu_state_accept_keys());
    uint8_t a_press[1] = {0x04};
    s_update_stats_calls = 0;
    CHECK(!keyboard_gui_handle_key_input(0, a_press, 1, false));
    CHECK(s_update_stats_calls == 1);

    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_LOGIN, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ESC, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();

    /* Event post failure: fido_ui_prompt_cancel still succeeds and leaves
     * the cancel flag for the next GUI poll, which cancels exactly once and
     * hides feedback. */
    reset_scenario(&s_mock_ops);
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    size_t active_objects = live_objects();
    s_drv_post_fail = true;
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    CHECK(s_prompt_calls == 0);
    CHECK(fido_ui_prompt_is_active());
    fido_ui_poll();
    s_drv_post_fail = false;
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!fido_ui_prompt_dismiss_feedback_pending());
    CHECK(!visible_text_exact("Cancelled"));
    CHECK(live_objects() == active_objects);
    fido_ui_poll();
    CHECK(s_prompt_calls == 1);

    /* Post failure on a queued-but-not-yet-shown request: next poll applies
     * cancel directly and clears the pending request without a second
     * callback when the stale request event is later pumped. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    s_drv_post_fail = true;
    CHECK(fido_ui_prompt_cancel() == ESP_OK);
    s_drv_post_fail = false;
    fido_ui_poll();
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CANCELLED);
    CHECK(!fido_ui_prompt_is_active());
    pump_events();
    CHECK(s_prompt_calls == 1);
    CHECK(!fido_ui_prompt_is_active());
    CHECK(!visible_text_exact("SSH Register"));

    /* After all cancel paths, a new confirmed prompt still succeeds. */
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_REGISTER, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
}

static void test_ctap2_prompt_actions_and_disabled_reset(void)
{
    reset_scenario(&s_mock_ops);
    s_mock.status.ctap2_supported = true;
    s_mock.status.ctap2_enabled = true;
    const struct {
        fido_ui_action_t action;
        const char *title;
    } cases[] = {
        {FIDO_UI_ACTION_CTAP2_REGISTER, "Security Key"},
        {FIDO_UI_ACTION_CTAP2_LOGIN, "SSH Login"},
        {FIDO_UI_ACTION_CTAP2_RESET, "Reset Key?"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset_prompt_counters();
        CHECK(fido_ui_prompt_request(cases[i].action, SSH_HASH,
                                     test_prompt_cb, NULL) == ESP_OK);
        pump_events();
        CHECK(fido_ui_prompt_is_active());
        CHECK(visible_text_exact(cases[i].title));
        CHECK(visible_text_exact("App e30610e8a1621159"));
        send_event(INPUT_EVENT_ENTER, 0);
        CHECK(s_prompt_calls == 1);
        CHECK(s_last_prompt_action == cases[i].action);
        CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
        CHECK(!fido_ui_prompt_is_active());
        advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
        fido_ui_poll();
        pump_events();
    }

    /* Disabled policy rejects non-reset prompts but still permits the
     * CTAP2 reset confirmation (authenticatorReset recovery path). */
    reset_scenario(&s_mock_ops);
    s_mock.status.enabled = false;
    s_mock.status.ctap2_supported = true;
    s_mock.status.ctap2_enabled = false;
    const fido_ui_action_t blocked[] = {
        FIDO_UI_ACTION_REGISTER,
        FIDO_UI_ACTION_LOGIN,
        FIDO_UI_ACTION_CTAP2_REGISTER,
        FIDO_UI_ACTION_CTAP2_LOGIN,
    };
    for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++) {
        reset_prompt_counters();
        CHECK(fido_ui_prompt_request(blocked[i], SSH_HASH,
                                     test_prompt_cb, NULL) ==
              ESP_ERR_INVALID_STATE);
        pump_events();
        CHECK(!fido_ui_prompt_is_active());
        CHECK(s_prompt_calls == 0);
    }
    reset_prompt_counters();
    CHECK(fido_ui_prompt_request(FIDO_UI_ACTION_CTAP2_RESET, SSH_HASH,
                                 test_prompt_cb, NULL) == ESP_OK);
    pump_events();
    CHECK(fido_ui_prompt_is_active());
    CHECK(visible_text_exact("Reset Key?"));
    send_event(INPUT_EVENT_ENTER, 0);
    CHECK(s_prompt_calls == 1);
    CHECK(s_last_prompt_action == FIDO_UI_ACTION_CTAP2_RESET);
    CHECK(s_last_prompt_result == FIDO_UI_PROMPT_CONFIRMED);
    CHECK(!fido_ui_prompt_is_active());
    advance_ms(FIDO_UI_PROMPT_FEEDBACK_MS);
    fido_ui_poll();
    pump_events();
}

int main(void)
{
    test_menu_tree_and_no_backend();
    test_status_and_toggle_with_backend();
    test_reset_flow();
    test_pin_gating_and_guidance();
    test_prompt_identity_and_inputs();
    test_prompt_timeout_and_busy_guards();
    test_input_gate_consumes_keys_and_blocks_host();
    test_prompt_overlay_lifecycle_and_cleanup();
    test_prompt_reentrant_request_paths();
    test_prompt_validation_post_failure_and_async_outcome();
    test_keyboard_gui_fido_reset_cleanup();
    test_password_picker_event_handler_prompt_guard();
    test_function_key_prompt_suppression_mapping();
    test_fido_helper_formatting();
    test_prompt_async_cancel();
    test_prompt_cancel_generations_and_reservation();
    test_ctap2_prompt_actions_and_disabled_reset();

    if (failures != 0) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("All FIDO UI menu/prompt tests passed\n");
    return 0;
}
