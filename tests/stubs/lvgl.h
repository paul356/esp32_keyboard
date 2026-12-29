#ifndef TEST_STUB_LVGL_H
#define TEST_STUB_LVGL_H

#include <stdint.h>

typedef struct {
    int dummy;
} lv_image_dsc_t;

typedef struct {
    uint8_t dummy;
} lv_color_t;

typedef struct _lv_font_t {
    int dummy;
} lv_font_t;

typedef struct _lv_obj_t lv_obj_t;

extern const lv_font_t lv_font_montserrat_10;
extern const lv_font_t lv_font_montserrat_12;

enum {
    LV_OBJ_FLAG_HIDDEN = 1u << 0,
    LV_OBJ_FLAG_SCROLLABLE = 1u << 1,
};

enum {
    LV_FLEX_FLOW_COLUMN = 0,
};

enum {
    LV_FLEX_ALIGN_START = 0,
};

enum {
    LV_LABEL_LONG_WRAP = 0,
};

lv_color_t lv_color_black(void);
lv_color_t lv_color_white(void);
lv_obj_t *lv_screen_active(void);
lv_obj_t *lv_obj_create(lv_obj_t *parent);
lv_obj_t *lv_label_create(lv_obj_t *parent);
void lv_obj_set_size(lv_obj_t *obj, int w, int h);
void lv_obj_set_pos(lv_obj_t *obj, int x, int y);
void lv_obj_set_width(lv_obj_t *obj, int w);
void lv_obj_set_style_bg_color(lv_obj_t *obj, lv_color_t color, int selector);
void lv_obj_set_style_border_width(lv_obj_t *obj, int width, int selector);
void lv_obj_set_style_pad_all(lv_obj_t *obj, int pad, int selector);
void lv_obj_set_style_pad_row(lv_obj_t *obj, int pad, int selector);
void lv_obj_set_style_pad_column(lv_obj_t *obj, int pad, int selector);
void lv_obj_set_style_text_color(lv_obj_t *obj, lv_color_t color, int selector);
void lv_obj_set_style_text_font(lv_obj_t *obj, const lv_font_t *font, int selector);
void lv_obj_set_style_text_line_space(lv_obj_t *obj, int space, int selector);
void lv_obj_add_flag(lv_obj_t *obj, uint32_t flag);
void lv_obj_remove_flag(lv_obj_t *obj, uint32_t flag);
void lv_obj_clear_flag(lv_obj_t *obj, uint32_t flag);
void lv_obj_set_flex_flow(lv_obj_t *obj, int flow);
void lv_obj_set_flex_align(lv_obj_t *obj, int main_place, int cross_place, int track_cross_place);
void lv_label_set_text(lv_obj_t *obj, const char *text);
void lv_label_set_long_mode(lv_obj_t *obj, int mode);

#endif
