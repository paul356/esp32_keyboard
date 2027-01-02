#ifndef TEST_STUB_LVGL_H
#define TEST_STUB_LVGL_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int dummy;
} lv_image_dsc_t;

typedef struct {
    uint32_t value;
} lv_color_t;

typedef struct _lv_font_t {
    int dummy;
} lv_font_t;

typedef struct _lv_obj_t lv_obj_t;
typedef struct _lv_display_t lv_display_t;
typedef struct _lv_timer_t lv_timer_t;
typedef void (*lv_timer_cb_t)(lv_timer_t *timer);

typedef uint8_t lv_opa_t;
typedef uint32_t lv_style_selector_t;
typedef uint32_t lv_state_t;

extern const lv_font_t lv_font_montserrat_8;
extern const lv_font_t lv_font_montserrat_10;
extern const lv_font_t lv_font_montserrat_12;

/* LVGL 9.6.1 public enum values. */
typedef enum {
    LV_OBJ_FLAG_HIDDEN = (1u << 0),
    LV_OBJ_FLAG_CLICKABLE = (1u << 1),
    LV_OBJ_FLAG_SCROLLABLE = (1u << 4),
} lv_obj_flag_t;

#define LV_STATE_CHECKED ((lv_state_t)(1u << 2))
#define LV_PART_MAIN 0x000000u
#define LV_PART_INDICATOR 0x020000u

typedef enum {
    LV_FLEX_FLOW_ROW = 0x00,
    LV_FLEX_FLOW_COLUMN = 0x01,
} lv_flex_flow_t;

typedef enum {
    LV_FLEX_ALIGN_START = 0,
    LV_FLEX_ALIGN_END,
    LV_FLEX_ALIGN_CENTER,
} lv_flex_align_t;

typedef enum {
    LV_LABEL_LONG_MODE_WRAP = 0,
    LV_LABEL_LONG_MODE_DOTS,
    LV_LABEL_LONG_MODE_SCROLL,
    LV_LABEL_LONG_MODE_SCROLL_CIRCULAR,
    LV_LABEL_LONG_MODE_CLIP,
} lv_label_long_mode_t;

typedef enum {
    LV_TEXT_ALIGN_AUTO = 0,
    LV_TEXT_ALIGN_LEFT,
    LV_TEXT_ALIGN_CENTER,
    LV_TEXT_ALIGN_RIGHT,
} lv_text_align_t;

enum {
    LV_OPA_TRANSP = 0,
    LV_OPA_COVER = 255,
};

lv_color_t lv_color_black(void);
lv_color_t lv_color_white(void);
lv_color_t lv_color_hex(uint32_t hex);
uint32_t lv_tick_get(void);
lv_obj_t *lv_screen_active(void);
lv_obj_t *lv_layer_top(void);
lv_obj_t *lv_obj_create(lv_obj_t *parent);
lv_obj_t *lv_label_create(lv_obj_t *parent);
lv_obj_t *lv_button_create(lv_obj_t *parent);
lv_obj_t *lv_textarea_create(lv_obj_t *parent);
lv_obj_t *lv_checkbox_create(lv_obj_t *parent);
void lv_obj_delete(lv_obj_t *obj);
void lv_obj_set_size(lv_obj_t *obj, int32_t w, int32_t h);
void lv_obj_set_pos(lv_obj_t *obj, int32_t x, int32_t y);
void lv_obj_set_width(lv_obj_t *obj, int32_t w);
void lv_obj_set_height(lv_obj_t *obj, int32_t h);
void lv_obj_set_style_bg_color(lv_obj_t *obj, lv_color_t color, lv_style_selector_t selector);
void lv_obj_set_style_bg_opa(lv_obj_t *obj, lv_opa_t opa, lv_style_selector_t selector);
void lv_obj_set_style_border_width(lv_obj_t *obj, int32_t width, lv_style_selector_t selector);
void lv_obj_set_style_border_color(lv_obj_t *obj, lv_color_t color, lv_style_selector_t selector);
void lv_obj_set_style_border_opa(lv_obj_t *obj, lv_opa_t opa, lv_style_selector_t selector);
void lv_obj_set_style_opa(lv_obj_t *obj, lv_opa_t opa, lv_style_selector_t selector);
void lv_obj_set_style_radius(lv_obj_t *obj, int32_t radius, lv_style_selector_t selector);
void lv_obj_set_style_pad_all(lv_obj_t *obj, int32_t pad, lv_style_selector_t selector);
void lv_obj_set_style_pad_top(lv_obj_t *obj, int32_t pad, lv_style_selector_t selector);
void lv_obj_set_style_pad_bottom(lv_obj_t *obj, int32_t pad, lv_style_selector_t selector);
void lv_obj_set_style_pad_row(lv_obj_t *obj, int32_t pad, lv_style_selector_t selector);
void lv_obj_set_style_pad_column(lv_obj_t *obj, int32_t pad, lv_style_selector_t selector);
void lv_obj_set_style_text_color(lv_obj_t *obj, lv_color_t color, lv_style_selector_t selector);
void lv_obj_set_style_text_font(lv_obj_t *obj, const lv_font_t *font, lv_style_selector_t selector);
void lv_obj_set_style_text_line_space(lv_obj_t *obj, int32_t space, lv_style_selector_t selector);
void lv_obj_set_style_text_align(lv_obj_t *obj, lv_text_align_t align, lv_style_selector_t selector);
void lv_obj_add_flag(lv_obj_t *obj, lv_obj_flag_t flag);
void lv_obj_remove_flag(lv_obj_t *obj, lv_obj_flag_t flag);
void lv_obj_clear_flag(lv_obj_t *obj, lv_obj_flag_t flag);
void lv_obj_set_flex_flow(lv_obj_t *obj, lv_flex_flow_t flow);
void lv_obj_set_flex_align(lv_obj_t *obj, lv_flex_align_t main_place,
                           lv_flex_align_t cross_place,
                           lv_flex_align_t track_cross_place);
void lv_label_set_text(lv_obj_t *obj, const char *text);
void lv_label_set_long_mode(lv_obj_t *obj, lv_label_long_mode_t mode);
void lv_textarea_set_one_line(lv_obj_t *obj, bool en);
void lv_textarea_set_password_mode(lv_obj_t *obj, bool en);
void lv_textarea_set_placeholder_text(lv_obj_t *obj, const char *txt);
void lv_textarea_set_text(lv_obj_t *obj, const char *txt);
void lv_checkbox_set_text(lv_obj_t *obj, const char *txt);
void lv_obj_add_state(lv_obj_t *obj, lv_state_t state);
void lv_obj_remove_state(lv_obj_t *obj, lv_state_t state);
bool lv_obj_has_state(const lv_obj_t *obj, lv_state_t state);
void lv_obj_invalidate(lv_obj_t *obj);
void lv_refr_now(lv_display_t *disp);
lv_timer_t *lv_timer_create(lv_timer_cb_t timer_xcb, uint32_t period, void *user_data);
void lv_timer_delete(lv_timer_t *timer);
void lv_timer_pause(lv_timer_t *timer);
void lv_timer_resume(lv_timer_t *timer);
void lv_timer_reset(lv_timer_t *timer);
void lv_timer_set_period(lv_timer_t *timer, uint32_t period);
void *lv_timer_get_user_data(lv_timer_t *timer);
void lv_timer_handler(void);

#endif
