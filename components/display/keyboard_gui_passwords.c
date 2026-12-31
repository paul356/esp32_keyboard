/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Secure on-device password manager LCD menu screens.
 * Records are selected strictly by plaintext name; no numeric IDs exist.
 *
 * The UI is built from structured LVGL widgets (header strip, content rows /
 * cards, real textarea/checkbox/button widgets, footer status line) sized for
 * the 284x76 panel. Secrets are only ever placed in masked value widgets.
 * Local-password auth is deferred until an operation needs the vault key and
 * shared across Password submenus for the duration of one Password-menu visit.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "display_hardware_info.h"
#include "menu_state_machine.h"
#include "keyboard_gui_widgets.h"
#include "password_manager.h"
#include "password_setup_policy.h"
#include "password_picker_policy.h"
#include "password_layout.h"

#define TAG "gui_passwords"

#define PW_STATUS_BUF_SIZE    64u
#define PW_FOOTER_BUF_SIZE    96u
#define PW_LIST_RETRY_LIMIT   4
#define PW_MASK_MAX_STARS     28u

#define PW_COLOR_HEADER       0x202020u
#define PW_COLOR_CARD         0x202020u
#define PW_COLOR_CARD_ALT     0x333333u
#define PW_COLOR_ACTIVE       0x404040u
#define PW_COLOR_BORDER       0x404040u
#define PW_COLOR_MUTED        0x808080u
#define PW_COLOR_FOCUS        0x0080FFu
#define PW_COLOR_ACCENT       0x00AAFFu
#define PW_COLOR_TEXT         0xFFFFFFu

_Static_assert(2u * PW_SCREEN_PAD_PX + PW_HEADER_HEIGHT_PX +
                   PW_CONTENT_HEIGHT_PX + PW_FOOTER_HEIGHT_PX == LCD_HEIGHT,
               "Password header/content/footer must fill the LCD height");
_Static_assert(PW_LIST_PANEL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Password list rows must fit the content area");
_Static_assert(PW_SETUP_FIELDS_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Both local-password fields must fit on one content screen");
_Static_assert(PW_FORM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Combined Add Password form must fit the content area");
_Static_assert(PW_INPUT_LOCAL_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Selected name plus local password field must fit");
_Static_assert(PW_CONFIRM_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Delete confirmation prompt and buttons must fit");
_Static_assert(PW_AUTH_HEIGHT_PX <= PW_CONTENT_HEIGHT_PX,
               "Unlock field and action buttons must fit");
_Static_assert(PW_FORM_CHARSET_WIDTH_PX + PW_FORM_OPTIONS_WIDTH_PX ==
                   PW_CONTENT_WIDTH_PX,
               "Add Password columns must fill the content width");

typedef enum {
    PW_GUI_ADD = 0,
    PW_GUI_LIST,
    PW_GUI_INPUT,
    PW_GUI_PICKER,
    PW_GUI_DELETE
} password_gui_mode_t;

typedef enum {
    ADD_STATE_FORM = 0,
    ADD_STATE_UNLOCK,
    ADD_STATE_SETUP,
    ADD_STATE_DONE
} add_state_t;

typedef enum {
    LIST_STATE_ENTRIES = 0
} list_state_t;

typedef enum {
    INPUT_STATE_SELECT = 0,
    INPUT_STATE_LOCAL,
    INPUT_STATE_TYPING,
    INPUT_STATE_DONE,
    INPUT_STATE_FAILED
} input_state_t;

typedef enum {
    DELETE_STATE_SELECT = 0,
    DELETE_STATE_CONFIRM,
    DELETE_STATE_UNLOCK
} delete_state_t;

typedef enum {
    PICKER_STATE_LIST = 0,
    PICKER_STATE_LOCAL,
    PICKER_STATE_TYPING,
    PICKER_STATE_DONE,
    PICKER_STATE_FAILED
} picker_state_t;

typedef struct {
    struct menu_item *owner;
    password_gui_mode_t mode;
    int state;

    lv_obj_t *container;
    lv_obj_t *header;
    lv_obj_t *title_label;
    lv_obj_t *content;
    lv_obj_t *footer_label;

    /* Name list panel: fixed visible row cards. */
    lv_obj_t *list_panel;
    lv_obj_t *list_rows[PW_LIST_VISIBLE_ITEMS];
    lv_obj_t *list_row_labels[PW_LIST_VISIBLE_ITEMS];

    /* Single-card message/status screens. */
    lv_obj_t *message_row;
    lv_obj_t *message_label;

    /* Selected plaintext name card. */
    lv_obj_t *name_card;
    lv_obj_t *name_card_label;

    /* Masked input field cards (label + value). */
    lv_obj_t *field_a_row;
    lv_obj_t *field_a_label;
    lv_obj_t *field_a_value;
    lv_obj_t *field_b_row;
    lv_obj_t *field_b_label;
    lv_obj_t *field_b_value;

    /* Delete confirmation card. */
    lv_obj_t *confirm_prompt;
    lv_obj_t *confirm_prompt_label;
    lv_obj_t *confirm_buttons;
    lv_obj_t *confirm_delete_btn;
    lv_obj_t *confirm_delete_label;
    lv_obj_t *confirm_cancel_btn;
    lv_obj_t *confirm_cancel_label;

    /* Auth prompt action buttons (Unlock / Cancel). */
    lv_obj_t *auth_buttons;
    lv_obj_t *auth_primary_btn;
    lv_obj_t *auth_primary_label;
    lv_obj_t *auth_cancel_btn;
    lv_obj_t *auth_cancel_label;

    /* Combined Add Password form: name, mode, charsets/length or manual. */
    lv_obj_t *form_panel;
    lv_obj_t *form_name_row;
    lv_obj_t *form_name_label;
    lv_obj_t *form_name_value;
    lv_obj_t *form_mode_row;
    lv_obj_t *form_gen_btn;
    lv_obj_t *form_gen_seg_label;
    lv_obj_t *form_manual_btn;
    lv_obj_t *form_manual_seg_label;
    lv_obj_t *form_gen_panel;
    lv_obj_t *form_checkbox_rows[PM_SETUP_CHECKBOX_COUNT];
    lv_obj_t *form_length_row;
    lv_obj_t *form_length_label;
    lv_obj_t *form_add_row;
    lv_obj_t *form_add_label;
    lv_obj_t *form_manual_panel;
    lv_obj_t *form_manual_row;
    lv_obj_t *form_manual_field_label;
    lv_obj_t *form_manual_field_value;
    lv_obj_t *form_manual_add_row;
    lv_obj_t *form_manual_add_label;

    /* Secrets: masked on screen, wiped on exit/timeout. */
    char input[PM_PASSWORD_MAX_LEN + 1];
    size_t input_len;
    char pending_local[PM_LOCAL_MAX_LEN + 1];
    size_t pending_local_len;
    char auth_input[PM_PASSWORD_MAX_LEN + 1];
    size_t auth_input_len;
    char name[PM_NAME_MAX_LEN + 1];
    size_t name_len;
    char form_name[PM_NAME_MAX_LEN + 1];
    size_t form_name_len;

    uint8_t setup_focus; /* 0 = local password, 1 = confirm password */
    uint8_t auth_focus;  /* 0 = password field, 1 = primary, 2 = cancel */

    pm_setup_state_t setup;
    bool delete_confirm_cancel;

    pm_entry_t *entries;
    size_t entry_count;
    size_t entry_capacity;
    bool list_loaded; /* true only after a successful name-list load */
    pm_picker_state_t picker;
    int64_t typing_started_us;

    char status[PW_STATUS_BUF_SIZE];
} password_gui_t;

static void password_gui_render(password_gui_t *gui);
static bool password_gui_load_list(password_gui_t *gui);
static bool password_gui_load_picker(password_gui_t *gui);
static bool password_gui_load_select(password_gui_t *gui);
static bool password_gui_delete_cancel(password_gui_t *gui);
static bool password_gui_commit_add(password_gui_t *gui);
static bool password_gui_perform_delete(password_gui_t *gui);
static void password_gui_cancel_auth(password_gui_t *gui);
static bool password_gui_handle_password_input(password_gui_t *gui,
                                               input_event_e input_event,
                                               char key_code);
/* At most one password widget tree/context is alive at a time. prepare()
 * creates it for the active menu item and post() deletes the whole tree and
 * frees the context; s_active_gui also lets a new prepare clean up a stale
 * context defensively if menu navigation ever skipped post. */
static password_gui_t *s_active_gui = NULL;
static password_gui_t *s_active_input_gui = NULL;
static bool s_password_visit_active = false;

static unsigned long long password_gui_elapsed_ms(int64_t start_us)
{
    int64_t elapsed = esp_timer_get_time() - start_us;
    return (unsigned long long)(elapsed > 0 ? elapsed / 1000 : 0);
}

/* Visibility and scroll locking use LVGL 9 object flags consistently:
 * lv_obj_add_flag/lv_obj_remove_flag with LV_OBJ_FLAG_HIDDEN and
 * LV_OBJ_FLAG_SCROLLABLE. */
static void password_gui_set_hidden(lv_obj_t *obj, bool hidden)
{
    if (!obj) {
        return;
    }
    if (hidden) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void password_gui_row_fill(lv_obj_t *row, uint32_t base_rgb, bool focused)
{
    if (!row) {
        return;
    }
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row,
                              lv_color_hex(focused ? PW_COLOR_FOCUS : base_rgb), 0);
}

static void password_gui_mode_segment_style(lv_obj_t *btn, bool selected, bool focused)
{
    if (!btn) {
        return;
    }
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn,
                              lv_color_hex(selected ? PW_COLOR_ACCENT : PW_COLOR_CARD_ALT), 0);
    lv_obj_set_style_border_width(btn, focused ? 1 : 0, 0);
    lv_obj_set_style_border_color(btn,
                                  lv_color_hex(focused ? PW_COLOR_TEXT : PW_COLOR_CARD_ALT), 0);
}

static void password_gui_field_focus(lv_obj_t *row, bool focused)
{
    if (!row) {
        return;
    }
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row,
                              lv_color_hex(focused ? PW_COLOR_ACTIVE : PW_COLOR_CARD), 0);
    lv_obj_set_style_border_width(row, PW_FIELD_ROW_BORDER_PX, 0);
    lv_obj_set_style_border_color(row,
                                  lv_color_hex(focused ? PW_COLOR_ACCENT : PW_COLOR_BORDER), 0);
}

static void password_gui_label_color(lv_obj_t *label, uint32_t rgb)
{
    if (!label) {
        return;
    }
    lv_obj_set_style_text_color(label, lv_color_hex(rgb), 0);
}

/* Masked value: a bounded run of '*' with one placeholder per secret byte.
 * The value is placed in an lv_textarea with password mode enabled, so LVGL
 * renders each placeholder as LV_SYMBOL_BULLET instead of '*'. No synthetic
 * caret is appended: focus is shown by the row highlight/border. Secret bytes
 * are never read into this display buffer. */
static void password_gui_mask_text(char *out, size_t cap, size_t len)
{
    if (!out || cap == 0) {
        return;
    }
    size_t stars = len;
    if (stars > PW_MASK_MAX_STARS) {
        stars = PW_MASK_MAX_STARS;
    }
    size_t pos = 0;
    while (pos < stars && pos + 1u < cap) {
        out[pos++] = '*';
    }
    out[pos] = '\0';
}

static lv_obj_t *password_gui_make_box(lv_obj_t *parent, int width, int height,
                                       int pad, int pad_row, int pad_column)
{
    if (!parent) {
        return NULL;
    }
    lv_obj_t *obj = lv_obj_create(parent);
    if (!obj) {
        return NULL;
    }
    lv_obj_set_size(obj, width, height);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 2, 0);
    lv_obj_set_style_pad_all(obj, pad, 0);
    lv_obj_set_style_pad_row(obj, pad_row, 0);
    lv_obj_set_style_pad_column(obj, pad_column, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    return obj;
}

static lv_obj_t *password_gui_make_button(lv_obj_t *parent, int width, int height)
{
    if (!parent) {
        return NULL;
    }
    lv_obj_t *btn = lv_button_create(parent);
    if (!btn) {
        return NULL;
    }
    lv_obj_set_size(btn, width, height);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(PW_COLOR_CARD_ALT), 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(PW_COLOR_BORDER), 0);
    lv_obj_set_style_radius(btn, 2, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_pad_column(btn, 0, 0);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    return btn;
}

static lv_obj_t *password_gui_make_textarea(lv_obj_t *parent, int width, int height,
                                            bool secret)
{
    if (!parent) {
        return NULL;
    }
    lv_obj_t *field = lv_textarea_create(parent);
    if (!field) {
        return NULL;
    }
    lv_textarea_set_one_line(field, true);
    if (secret) {
        lv_textarea_set_password_mode(field, true);
    }
    lv_textarea_set_text(field, "");
    lv_obj_set_size(field, width, height);
    lv_obj_set_style_bg_opa(field, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(field, 0, 0);
    lv_obj_set_style_pad_all(field, 0, 0);
    lv_obj_set_style_text_color(field, lv_color_hex(PW_COLOR_TEXT), 0);
    lv_obj_set_style_text_font(field, &lv_font_montserrat_10, 0);
    lv_obj_remove_flag(field, LV_OBJ_FLAG_SCROLLABLE);
    return field;
}

static lv_obj_t *password_gui_make_checkbox(lv_obj_t *parent, int width, int height,
                                            const char *text)
{
    if (!parent) {
        return NULL;
    }
    lv_obj_t *cb = lv_checkbox_create(parent);
    if (!cb) {
        return NULL;
    }
    if (text) {
        lv_checkbox_set_text(cb, text);
    }
    lv_obj_set_size(cb, width, height);
    lv_obj_set_style_bg_opa(cb, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(cb, lv_color_hex(PW_COLOR_CARD), 0);
    lv_obj_set_style_border_width(cb, 0, 0);
    lv_obj_set_style_radius(cb, 2, 0);
    lv_obj_set_style_pad_all(cb, 0, 0);
    /* The default theme gives LV_PART_INDICATOR 2 px padding at 130 DPI,
     * making an 11 px font produce a 15 px marker and clipping it. Zeroing
     * indicator padding keeps both marker and label at 11 px. */
    lv_obj_set_style_pad_all(cb, 0, LV_PART_INDICATOR);
    lv_obj_set_style_text_font(cb, &lv_font_montserrat_10, LV_PART_INDICATOR);
    lv_obj_set_style_pad_column(cb, 2, 0);
    lv_obj_set_style_text_color(cb, lv_color_hex(PW_COLOR_TEXT), 0);
    lv_obj_set_style_text_font(cb, &lv_font_montserrat_10, 0);
    lv_obj_remove_flag(cb, LV_OBJ_FLAG_SCROLLABLE);
    return cb;
}

static lv_obj_t *password_gui_make_label(lv_obj_t *parent, const lv_font_t *font,
                                         uint32_t rgb, int width, int height)
{
    if (!parent) {
        return NULL;
    }
    lv_obj_t *label = lv_label_create(parent);
    if (!label) {
        return NULL;
    }
    lv_obj_set_style_text_color(label, lv_color_hex(rgb), 0);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_line_space(label, 0, 0);
    lv_obj_set_size(label, width, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
    lv_label_set_text(label, "");
    return label;
}

static bool password_gui_make_field_row(lv_obj_t *parent, lv_obj_t **row_out,
                                        lv_obj_t **label_out, lv_obj_t **value_out,
                                        int width)
{
    lv_obj_t *row = password_gui_make_box(parent, width, PW_FIELD_ROW_HEIGHT_PX,
                                          PW_FIELD_ROW_PAD_PX, 0, 0);
    if (!row) {
        return false;
    }
    lv_obj_set_style_border_width(row, PW_FIELD_ROW_BORDER_PX, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(PW_COLOR_BORDER), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(PW_COLOR_CARD), 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *label = password_gui_make_label(row, &lv_font_montserrat_10,
                                              PW_COLOR_TEXT,
                                              PW_FIELD_LABEL_WIDTH_PX, 11);
    if (!label) {
        return false;
    }
    lv_obj_t *value = password_gui_make_textarea(row, PW_FIELD_VALUE_WIDTH_PX, 11,
                                                 true);
    if (!value) {
        return false;
    }
    *row_out = row;
    *label_out = label;
    *value_out = value;
    return true;
}

static bool password_gui_make_list_row(lv_obj_t *parent, lv_obj_t **row_out,
                                       lv_obj_t **label_out)
{
    lv_obj_t *row = password_gui_make_box(parent, PW_CONTENT_WIDTH_PX,
                                          PW_LIST_ROW_HEIGHT_PX,
                                          PW_LIST_ROW_PAD_PX, 0, 0);
    if (!row) {
        return false;
    }
    lv_obj_set_style_border_width(row, PW_LIST_ROW_BORDER_PX, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(PW_COLOR_BORDER), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(PW_COLOR_CARD), 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_t *label = password_gui_make_label(row, &lv_font_montserrat_10,
                                              PW_COLOR_TEXT,
                                              PW_LIST_LABEL_WIDTH_PX, 11);
    if (!label) {
        return false;
    }
    *row_out = row;
    *label_out = label;
    return true;
}

static void password_gui_hide_content(password_gui_t *gui)
{
    password_gui_set_hidden(gui->list_panel, true);
    password_gui_set_hidden(gui->message_row, true);
    password_gui_set_hidden(gui->name_card, true);
    password_gui_set_hidden(gui->field_a_row, true);
    password_gui_set_hidden(gui->field_b_row, true);
    password_gui_set_hidden(gui->confirm_prompt, true);
    password_gui_set_hidden(gui->confirm_buttons, true);
    password_gui_set_hidden(gui->auth_buttons, true);
    password_gui_set_hidden(gui->form_panel, true);
}

static password_gui_t *password_gui_create(void)
{
    password_gui_t *gui = calloc(1, sizeof(password_gui_t));
    if (!gui) {
        ESP_LOGE(TAG, "Failed to allocate password GUI context");
        return NULL;
    }

    gui->container = lv_obj_create(lv_screen_active());
    if (!gui->container) {
        free(gui);
        return NULL;
    }
    lv_obj_set_size(gui->container, LCD_WIDTH, LCD_HEIGHT);
    lv_obj_set_pos(gui->container, 0, 0);
    lv_obj_set_style_bg_color(gui->container, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(gui->container, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(gui->container, 0, 0);
    lv_obj_set_style_pad_all(gui->container, PW_SCREEN_PAD_PX, 0);
    lv_obj_set_style_pad_row(gui->container, 0, 0);
    lv_obj_set_style_pad_column(gui->container, 0, 0);
    lv_obj_remove_flag(gui->container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(gui->container, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flex_flow(gui->container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(gui->container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    gui->header = password_gui_make_box(gui->container, PW_CONTENT_WIDTH_PX,
                                        PW_HEADER_HEIGHT_PX, 0, 0, 0);
    if (!gui->header) {
        goto fail;
    }
    lv_obj_set_style_bg_opa(gui->header, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(gui->header, lv_color_hex(PW_COLOR_HEADER), 0);
    lv_obj_set_flex_flow(gui->header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    gui->title_label = password_gui_make_label(gui->header, &lv_font_montserrat_12,
                                               PW_COLOR_TEXT,
                                               PW_CONTENT_WIDTH_PX,
                                               PW_HEADER_HEIGHT_PX);
    if (!gui->title_label) {
        goto fail;
    }

    gui->content = password_gui_make_box(gui->container, PW_CONTENT_WIDTH_PX,
                                         PW_CONTENT_HEIGHT_PX, 0, 0, 0);
    if (!gui->content) {
        goto fail;
    }
    lv_obj_set_style_pad_row(gui->content, PW_FIELD_ROW_GAP_PX, 0);

    gui->footer_label = password_gui_make_label(gui->container, &lv_font_montserrat_10,
                                                PW_COLOR_MUTED,
                                                PW_CONTENT_WIDTH_PX,
                                                PW_FOOTER_HEIGHT_PX);
    if (!gui->footer_label) {
        goto fail;
    }

    /* Selected record name card. */
    gui->name_card = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                           PW_NAME_CARD_HEIGHT_PX, 1, 0, 0);
    if (!gui->name_card) {
        goto fail;
    }
    lv_obj_set_style_border_width(gui->name_card, 1, 0);
    lv_obj_set_style_border_color(gui->name_card, lv_color_hex(PW_COLOR_BORDER), 0);
    lv_obj_set_style_bg_opa(gui->name_card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(gui->name_card, lv_color_hex(PW_COLOR_CARD), 0);
    lv_obj_set_flex_flow(gui->name_card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->name_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    gui->name_card_label = password_gui_make_label(gui->name_card,
                                                   &lv_font_montserrat_10,
                                                   PW_COLOR_TEXT,
                                                   PW_CONTENT_WIDTH_PX - 4, 11);
    if (!gui->name_card_label) {
        goto fail;
    }

    /* Two masked field cards: setup uses both, single-field flows use A. */
    if (!password_gui_make_field_row(gui->content, &gui->field_a_row,
                                     &gui->field_a_label, &gui->field_a_value,
                                     PW_CONTENT_WIDTH_PX)) {
        goto fail;
    }
    if (!password_gui_make_field_row(gui->content, &gui->field_b_row,
                                     &gui->field_b_label, &gui->field_b_value,
                                     PW_CONTENT_WIDTH_PX)) {
        goto fail;
    }

    /* List viewport (3 visible row cards). */
    gui->list_panel = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                            PW_LIST_PANEL_HEIGHT_PX, 0,
                                            PW_LIST_ROW_GAP_PX, 0);
    if (!gui->list_panel) {
        goto fail;
    }
    for (size_t i = 0; i < PW_LIST_VISIBLE_ITEMS; i++) {
        if (!password_gui_make_list_row(gui->list_panel, &gui->list_rows[i],
                                        &gui->list_row_labels[i])) {
            goto fail;
        }
    }

    /* Delete confirmation card. */
    gui->confirm_prompt = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                                PW_CONFIRM_PROMPT_HEIGHT_PX, 1, 0, 0);
    if (!gui->confirm_prompt) {
        goto fail;
    }
    lv_obj_set_style_border_width(gui->confirm_prompt, 1, 0);
    lv_obj_set_style_border_color(gui->confirm_prompt, lv_color_hex(PW_COLOR_BORDER), 0);
    lv_obj_set_style_bg_opa(gui->confirm_prompt, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(gui->confirm_prompt, lv_color_hex(PW_COLOR_CARD), 0);
    lv_obj_set_flex_flow(gui->confirm_prompt, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->confirm_prompt, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    gui->confirm_prompt_label = password_gui_make_label(gui->confirm_prompt,
                                                         &lv_font_montserrat_10,
                                                         PW_COLOR_TEXT,
                                                         PW_CONTENT_WIDTH_PX - 4, 11);
    if (!gui->confirm_prompt_label) {
        goto fail;
    }

    gui->confirm_buttons = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                                 PW_CONFIRM_BUTTON_HEIGHT_PX, 0, 0,
                                                 PW_FIELD_ROW_GAP_PX);
    if (!gui->confirm_buttons) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->confirm_buttons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->confirm_buttons, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    const int confirm_btn_width = (int)((PW_CONTENT_WIDTH_PX - PW_FIELD_ROW_GAP_PX) / 2u);
    gui->confirm_delete_btn = password_gui_make_button(gui->confirm_buttons,
                                                       confirm_btn_width,
                                                       PW_CONFIRM_BUTTON_HEIGHT_PX);
    if (!gui->confirm_delete_btn) {
        goto fail;
    }
    gui->confirm_delete_label = password_gui_make_label(gui->confirm_delete_btn,
                                                         &lv_font_montserrat_10,
                                                         PW_COLOR_TEXT,
                                                         confirm_btn_width - 2, 11);
    if (!gui->confirm_delete_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->confirm_delete_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->confirm_delete_label, "Delete");

    gui->confirm_cancel_btn = password_gui_make_button(gui->confirm_buttons,
                                                       confirm_btn_width,
                                                       PW_CONFIRM_BUTTON_HEIGHT_PX);
    if (!gui->confirm_cancel_btn) {
        goto fail;
    }
    gui->confirm_cancel_label = password_gui_make_label(gui->confirm_cancel_btn,
                                                         &lv_font_montserrat_10,
                                                         PW_COLOR_TEXT,
                                                         confirm_btn_width - 2, 11);
    if (!gui->confirm_cancel_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->confirm_cancel_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->confirm_cancel_label, "Cancel");

    /* Unlock prompt action buttons. */
    gui->auth_buttons = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                              PW_CONFIRM_BUTTON_HEIGHT_PX, 0, 0,
                                              PW_FIELD_ROW_GAP_PX);
    if (!gui->auth_buttons) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->auth_buttons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->auth_buttons, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    gui->auth_primary_btn = password_gui_make_button(gui->auth_buttons,
                                                     confirm_btn_width,
                                                     PW_CONFIRM_BUTTON_HEIGHT_PX);
    if (!gui->auth_primary_btn) {
        goto fail;
    }
    gui->auth_primary_label = password_gui_make_label(gui->auth_primary_btn,
                                                       &lv_font_montserrat_10,
                                                       PW_COLOR_TEXT,
                                                       confirm_btn_width - 2, 11);
    if (!gui->auth_primary_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->auth_primary_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->auth_primary_label, "Unlock");

    gui->auth_cancel_btn = password_gui_make_button(gui->auth_buttons,
                                                    confirm_btn_width,
                                                    PW_CONFIRM_BUTTON_HEIGHT_PX);
    if (!gui->auth_cancel_btn) {
        goto fail;
    }
    gui->auth_cancel_label = password_gui_make_label(gui->auth_cancel_btn,
                                                      &lv_font_montserrat_10,
                                                      PW_COLOR_TEXT,
                                                      confirm_btn_width - 2, 11);
    if (!gui->auth_cancel_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->auth_cancel_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->auth_cancel_label, "Cancel");

    /* Single message/status card. */
    gui->message_row = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                             PW_MESSAGE_ROW_HEIGHT_PX, 1, 0, 0);
    if (!gui->message_row) {
        goto fail;
    }
    lv_obj_set_style_border_width(gui->message_row, 1, 0);
    lv_obj_set_style_border_color(gui->message_row, lv_color_hex(PW_COLOR_BORDER), 0);
    lv_obj_set_style_bg_opa(gui->message_row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(gui->message_row, lv_color_hex(PW_COLOR_CARD), 0);
    lv_obj_set_flex_flow(gui->message_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->message_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    gui->message_label = password_gui_make_label(gui->message_row,
                                                 &lv_font_montserrat_10,
                                                 PW_COLOR_TEXT,
                                                 PW_CONTENT_WIDTH_PX - 4, 11);
    if (!gui->message_label) {
        goto fail;
    }

    /* Combined Add Password form. */
    gui->form_panel = password_gui_make_box(gui->content, PW_CONTENT_WIDTH_PX,
                                            PW_FORM_HEIGHT_PX, 0, 0, 0);
    if (!gui->form_panel) {
        goto fail;
    }

    gui->form_name_row = password_gui_make_box(gui->form_panel, PW_CONTENT_WIDTH_PX,
                                               PW_FORM_NAME_ROW_HEIGHT_PX, 0, 0, 0);
    if (!gui->form_name_row) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->form_name_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->form_name_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    gui->form_name_label = password_gui_make_label(gui->form_name_row,
                                                   &lv_font_montserrat_10,
                                                   PW_COLOR_TEXT,
                                                   PW_FORM_NAME_LABEL_WIDTH_PX, 11);
    if (!gui->form_name_label) {
        goto fail;
    }
    lv_label_set_text(gui->form_name_label, "Name:");
    gui->form_name_value = password_gui_make_textarea(gui->form_name_row,
                                                      PW_FORM_NAME_VALUE_WIDTH_PX,
                                                      11, false);
    if (!gui->form_name_value) {
        goto fail;
    }

    gui->form_mode_row = password_gui_make_box(gui->form_panel, PW_CONTENT_WIDTH_PX,
                                               PW_FORM_MODE_ROW_HEIGHT_PX, 0, 0, 0);
    if (!gui->form_mode_row) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->form_mode_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->form_mode_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    const int mode_seg_width = (int)(PW_CONTENT_WIDTH_PX / 2u);
    gui->form_gen_btn = password_gui_make_button(gui->form_mode_row, mode_seg_width, 12);
    if (!gui->form_gen_btn) {
        goto fail;
    }
    gui->form_gen_seg_label = password_gui_make_label(gui->form_gen_btn,
                                                      &lv_font_montserrat_10,
                                                      PW_COLOR_TEXT,
                                                      mode_seg_width, 11);
    if (!gui->form_gen_seg_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->form_gen_seg_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->form_gen_seg_label, "Generate");

    gui->form_manual_btn = password_gui_make_button(gui->form_mode_row, mode_seg_width, 12);
    if (!gui->form_manual_btn) {
        goto fail;
    }
    gui->form_manual_seg_label = password_gui_make_label(gui->form_manual_btn,
                                                         &lv_font_montserrat_10,
                                                         PW_COLOR_TEXT,
                                                         mode_seg_width, 11);
    if (!gui->form_manual_seg_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->form_manual_seg_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->form_manual_seg_label, "Manual");

    gui->form_gen_panel = password_gui_make_box(gui->form_panel, PW_CONTENT_WIDTH_PX,
                                                PW_FORM_OPTIONS_HEIGHT_PX, 0, 0, 0);
    if (!gui->form_gen_panel) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->form_gen_panel, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->form_gen_panel, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *charset_panel = password_gui_make_box(gui->form_gen_panel,
                                                    PW_FORM_CHARSET_WIDTH_PX,
                                                    PW_FORM_OPTIONS_HEIGHT_PX, 0, 0, 0);
    if (!charset_panel) {
        goto fail;
    }
    lv_obj_set_flex_flow(charset_panel, LV_FLEX_FLOW_ROW);
    lv_obj_t *charset_cols[2];
    for (size_t c = 0; c < 2u; c++) {
        charset_cols[c] = password_gui_make_box(charset_panel,
                                                PW_FORM_CHECKBOX_WIDTH_PX,
                                                PW_FORM_OPTIONS_HEIGHT_PX, 0, 0, 0);
        if (!charset_cols[c]) {
            goto fail;
        }
    }
    static const char *checkbox_names[PM_SETUP_CHECKBOX_COUNT] = {
        "Upper", "Lower", "Digit", "Symbol"
    };
    for (size_t i = 0; i < PM_SETUP_CHECKBOX_COUNT; i++) {
        lv_obj_t *row = password_gui_make_checkbox(charset_cols[i / 2u],
                                                   PW_FORM_CHECKBOX_WIDTH_PX,
                                                   PW_FORM_CHECKBOX_HEIGHT_PX,
                                                   checkbox_names[i]);
        if (!row) {
            goto fail;
        }
        gui->form_checkbox_rows[i] = row;
    }

    lv_obj_t *gen_right = password_gui_make_box(gui->form_gen_panel,
                                                PW_FORM_OPTIONS_WIDTH_PX,
                                                PW_FORM_OPTIONS_HEIGHT_PX, 0, 0, 0);
    if (!gen_right) {
        goto fail;
    }
    gui->form_length_row = password_gui_make_box(gen_right, PW_FORM_OPTIONS_WIDTH_PX,
                                                 11, 0, 0, 0);
    if (!gui->form_length_row) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->form_length_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->form_length_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    gui->form_length_label = password_gui_make_label(gui->form_length_row,
                                                     &lv_font_montserrat_10,
                                                     PW_COLOR_TEXT,
                                                     PW_FORM_OPTIONS_WIDTH_PX, 11);
    if (!gui->form_length_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->form_length_label, LV_TEXT_ALIGN_CENTER, 0);

    gui->form_add_row = password_gui_make_button(gen_right, PW_FORM_OPTIONS_WIDTH_PX, 11);
    if (!gui->form_add_row) {
        goto fail;
    }
    gui->form_add_label = password_gui_make_label(gui->form_add_row,
                                                  &lv_font_montserrat_10,
                                                  PW_COLOR_TEXT,
                                                  PW_FORM_OPTIONS_WIDTH_PX, 11);
    if (!gui->form_add_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->form_add_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->form_add_label, "Add password");

    gui->form_manual_panel = password_gui_make_box(gui->form_panel, PW_CONTENT_WIDTH_PX,
                                                   PW_FORM_OPTIONS_HEIGHT_PX, 0, 0, 0);
    if (!gui->form_manual_panel) {
        goto fail;
    }
    gui->form_manual_row = password_gui_make_box(gui->form_manual_panel,
                                                 PW_CONTENT_WIDTH_PX, 11, 0, 0, 0);
    if (!gui->form_manual_row) {
        goto fail;
    }
    lv_obj_set_flex_flow(gui->form_manual_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->form_manual_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    gui->form_manual_field_label = password_gui_make_label(gui->form_manual_row,
                                                           &lv_font_montserrat_10,
                                                           PW_COLOR_TEXT,
                                                           PW_FORM_MANUAL_LABEL_WIDTH_PX, 11);
    if (!gui->form_manual_field_label) {
        goto fail;
    }
    lv_label_set_text(gui->form_manual_field_label, "Password");
    gui->form_manual_field_value = password_gui_make_textarea(
        gui->form_manual_row, PW_FORM_MANUAL_VALUE_WIDTH_PX, 11, true);
    if (!gui->form_manual_field_value) {
        goto fail;
    }

    gui->form_manual_add_row = password_gui_make_button(gui->form_manual_panel,
                                                        PW_CONTENT_WIDTH_PX, 11);
    if (!gui->form_manual_add_row) {
        goto fail;
    }
    gui->form_manual_add_label = password_gui_make_label(gui->form_manual_add_row,
                                                         &lv_font_montserrat_10,
                                                         PW_COLOR_TEXT,
                                                         PW_CONTENT_WIDTH_PX, 11);
    if (!gui->form_manual_add_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->form_manual_add_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(gui->form_manual_add_label, "Add password");

    password_gui_hide_content(gui);
    password_gui_set_hidden(gui->form_gen_panel, false);
    password_gui_set_hidden(gui->form_manual_panel, true);
    return gui;

fail:
    if (gui->container) {
        lv_obj_delete(gui->container);
        gui->container = NULL;
    }
    free(gui);
    return NULL;
}

static void password_gui_release_entries(password_gui_t *gui)
{
    if (!gui) {
        return;
    }
    if (gui->entries) {
        if (gui->entry_capacity > 0) {
            pm_secure_zero(gui->entries, gui->entry_capacity * sizeof(pm_entry_t));
        }
        free(gui->entries);
    }
    gui->entries = NULL;
    gui->entry_capacity = 0;
    gui->entry_count = 0;
    gui->list_loaded = false;
}

static void password_gui_wipe_secrets(password_gui_t *gui)
{
    if (!gui) {
        return;
    }
    pm_secure_zero(gui->input, sizeof(gui->input));
    gui->input_len = 0;
    pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
    gui->pending_local_len = 0;
    pm_secure_zero(gui->auth_input, sizeof(gui->auth_input));
    gui->auth_input_len = 0;
    pm_secure_zero(gui->name, sizeof(gui->name));
    gui->name_len = 0;
    pm_secure_zero(gui->form_name, sizeof(gui->form_name));
    gui->form_name_len = 0;
    gui->setup_focus = 0;
    gui->auth_focus = 0;
    gui->delete_confirm_cancel = false;
    password_gui_release_entries(gui);
    gui->status[0] = '\0';
}

static void password_gui_set_error(password_gui_t *gui, pm_status_t status)
{
    const char *msg = "Error";
    switch (status) {
    case PM_ERR_NAME:
        msg = "Name 1-15 printable";
        break;
    case PM_ERR_DUPLICATE_NAME:
        msg = "Name already exists";
        break;
    case PM_ERR_RESERVED_NAME:
        msg = "Name meta is reserved";
        break;
    case PM_ERR_PASSWORD:
    case PM_ERR_LOCAL_PASSWORD:
        msg = "Use 8-64 chars, no spaces";
        break;
    case PM_ERR_NOT_INITIALIZED:
        msg = "Vault not set up";
        break;
    case PM_ERR_ALREADY_INITIALIZED:
        msg = "Vault already set up";
        break;
    case PM_ERR_NOT_FOUND:
        msg = "Password not found";
        break;
    case PM_ERR_FULL:
        msg = "Vault storage full";
        break;
    case PM_ERR_LOCKED:
        msg = "";
        break;
    case PM_ERR_AUTH:
        msg = "Wrong password";
        break;
    case PM_ERR_CORRUPT:
        msg = "Vault data corrupt";
        break;
    case PM_ERR_CRYPTO:
        msg = "Crypto error";
        break;
    case PM_ERR_STORAGE:
        msg = "Storage error";
        break;
    case PM_ERR_NOT_UNLOCKED:
        msg = "Vault locked";
        break;
    case PM_ERR_BUFFER_TOO_SMALL:
        msg = "Data too large";
        break;
    case PM_ERR_BUSY:
        msg = "Output busy";
        break;
    case PM_ERR_OUTPUT:
        msg = "Target not ready";
        break;
    default:
        msg = "Error";
        break;
    }
    snprintf(gui->status, sizeof(gui->status), "%s", msg);
}

static void password_gui_reset_flow(password_gui_t *gui)
{
    password_gui_wipe_secrets(gui);
    gui->typing_started_us = 0;
    pm_setup_reset(&gui->setup);

    switch (gui->mode) {
    case PW_GUI_ADD:
        /* Browsing/editing the form never prompts; auth happens on Save. */
        gui->state = ADD_STATE_FORM;
        break;
    case PW_GUI_LIST:
        gui->state = LIST_STATE_ENTRIES;
        break;
    case PW_GUI_INPUT:
        gui->state = INPUT_STATE_SELECT;
        pm_picker_init(&gui->picker, 0, PW_LIST_VISIBLE_ITEMS);
        break;
    case PW_GUI_PICKER:
        gui->state = PICKER_STATE_LIST;
        pm_picker_init(&gui->picker, 0, PW_LIST_VISIBLE_ITEMS);
        break;
    case PW_GUI_DELETE:
        /* Selection list opens without auth; auth is requested only if the
         * confirmed delete needs the vault key. */
        gui->state = DELETE_STATE_SELECT;
        break;
    default:
        gui->state = 0;
        break;
    }
}

static bool password_gui_format_password_footer(const password_gui_t *gui, char *buf,
                                                size_t cap, const char *hint)
{
    uint32_t remaining = password_manager_lockout_remaining_s();
    if (remaining > 0) {
        if (gui->status[0] != '\0') {
            snprintf(buf, cap, "%s  Locked %us", gui->status, (unsigned)remaining);
        } else {
            snprintf(buf, cap, "Locked %us", (unsigned)remaining);
        }
        return true;
    }
    if (gui->status[0] != '\0') {
        snprintf(buf, cap, "%s", gui->status);
        return true;
    }
    snprintf(buf, cap, "%s", hint);
    return false;
}

static bool password_gui_format_setup_footer(const password_gui_t *gui, char *buf,
                                             size_t cap)
{
    if (gui->status[0] != '\0') {
        snprintf(buf, cap, "%s", gui->status);
        return true;
    }
    if (gui->auth_input_len > 0) {
        bool match = gui->auth_input_len == gui->pending_local_len &&
                     memcmp(gui->auth_input, gui->pending_local, gui->auth_input_len) == 0;
        snprintf(buf, cap, "%s", match ? "Match" : "Mismatch");
        return true;
    }
    snprintf(buf, cap, "Tab: switch  Enter: continue");
    return false;
}

static bool password_gui_format_list_footer(const password_gui_t *gui, char *buf,
                                            size_t cap, bool is_list)
{
    if (gui->status[0] != '\0') {
        snprintf(buf, cap, "%s", gui->status);
        return true;
    }
    if (!gui->list_loaded) {
        snprintf(buf, cap, "List unavailable");
        return true;
    }
    if (gui->entry_count == 0) {
        snprintf(buf, cap, "Esc: exit");
        return false;
    }
    size_t start = pm_picker_visible_start(&gui->picker);
    size_t visible = pm_picker_visible_count(&gui->picker);
    const char *action = is_list ? "Enter: refresh" : "Enter: select";
    if (gui->entry_count <= visible) {
        snprintf(buf, cap, "%u/%u  Up/Dn  %s",
                 (unsigned)(gui->picker.selected + 1u),
                 (unsigned)gui->entry_count, action);
    } else {
        snprintf(buf, cap, "%u-%u/%u  Up/Dn  %s",
                 (unsigned)(start + 1u), (unsigned)(start + visible),
                 (unsigned)gui->entry_count, action);
    }
    return false;
}

static void password_gui_render_field_row(lv_obj_t *row, lv_obj_t *label,
                                          lv_obj_t *value, const char *label_text,
                                          size_t len, bool focused)
{
    char masked[PW_MASK_MAX_STARS + 2];
    password_gui_mask_text(masked, sizeof(masked), len);
    lv_label_set_text(label, label_text);
    lv_textarea_set_text(value, masked);
    password_gui_field_focus(row, focused);
}

static void password_gui_render_auth_buttons(password_gui_t *gui, bool visible,
                                             const char *primary_text)
{
    password_gui_set_hidden(gui->auth_buttons, !visible);
    if (!visible) {
        return;
    }
    lv_label_set_text(gui->auth_primary_label, primary_text);
    password_gui_row_fill(gui->auth_primary_btn, PW_COLOR_CARD_ALT,
                          gui->auth_focus == 1u);
    password_gui_row_fill(gui->auth_cancel_btn, PW_COLOR_CARD_ALT,
                          gui->auth_focus == 2u);
    lv_obj_set_style_border_width(gui->auth_primary_btn,
                                  gui->auth_focus == 1u ? 1 : 0, 0);
    lv_obj_set_style_border_color(gui->auth_primary_btn,
                                  lv_color_hex(PW_COLOR_TEXT), 0);
    lv_obj_set_style_border_width(gui->auth_cancel_btn,
                                  gui->auth_focus == 2u ? 1 : 0, 0);
    lv_obj_set_style_border_color(gui->auth_cancel_btn,
                                  lv_color_hex(PW_COLOR_TEXT), 0);
    password_gui_label_color(gui->auth_primary_label, PW_COLOR_TEXT);
    password_gui_label_color(gui->auth_cancel_label, PW_COLOR_TEXT);
}

static void password_gui_render_list(password_gui_t *gui)
{
    password_gui_set_hidden(gui->list_panel, false);
    if (!gui->list_loaded) {
        password_gui_set_hidden(gui->list_rows[0], false);
        password_gui_row_fill(gui->list_rows[0], PW_COLOR_CARD, false);
        password_gui_label_color(gui->list_row_labels[0], PW_COLOR_MUTED);
        lv_label_set_text(gui->list_row_labels[0], "Load failed");
        for (size_t i = 1; i < PW_LIST_VISIBLE_ITEMS; i++) {
            password_gui_set_hidden(gui->list_rows[i], true);
        }
        return;
    }
    if (gui->entry_count == 0) {
        password_gui_set_hidden(gui->list_rows[0], false);
        password_gui_row_fill(gui->list_rows[0], PW_COLOR_CARD, false);
        password_gui_label_color(gui->list_row_labels[0], PW_COLOR_MUTED);
        lv_label_set_text(gui->list_row_labels[0], "No saved passwords");
        for (size_t i = 1; i < PW_LIST_VISIBLE_ITEMS; i++) {
            password_gui_set_hidden(gui->list_rows[i], true);
        }
        return;
    }

    size_t start = pm_picker_visible_start(&gui->picker);
    size_t visible = pm_picker_visible_count(&gui->picker);
    for (size_t i = 0; i < PW_LIST_VISIBLE_ITEMS; i++) {
        if (i < visible && start + i < gui->entry_count) {
            size_t index = start + i;
            bool selected = index == gui->picker.selected;
            password_gui_set_hidden(gui->list_rows[i], false);
            password_gui_row_fill(gui->list_rows[i], PW_COLOR_CARD, selected);
            password_gui_label_color(gui->list_row_labels[i], PW_COLOR_TEXT);
            lv_label_set_text(gui->list_row_labels[i], gui->entries[index].name);
        } else {
            password_gui_set_hidden(gui->list_rows[i], true);
        }
    }
}

static void password_gui_render_form(password_gui_t *gui)
{
    password_gui_set_hidden(gui->form_panel, false);
    uint8_t focus = gui->setup.focus;

    char name_text[PM_NAME_MAX_LEN + 2];
    snprintf(name_text, sizeof(name_text), "%s%s", gui->form_name,
             focus == PM_SETUP_FOCUS_NAME ? "|" : "");
    lv_label_set_text(gui->form_name_label, "Name:");
    lv_textarea_set_text(gui->form_name_value, name_text);
    password_gui_row_fill(gui->form_name_row, PW_COLOR_CARD,
                          focus == PM_SETUP_FOCUS_NAME);
    password_gui_label_color(gui->form_name_label, PW_COLOR_TEXT);
    password_gui_label_color(gui->form_name_value, PW_COLOR_TEXT);

    bool manual = gui->setup.manual_mode;
    bool mode_focus = focus == PM_SETUP_FOCUS_MODE;
    password_gui_row_fill(gui->form_mode_row, PW_COLOR_CARD, mode_focus);
    /* The opaque segment buttons cover the mode row background, so focus is
     * drawn on the selected segment itself (border) while selection is shown
     * by the accent background. */
    password_gui_mode_segment_style(gui->form_gen_btn, !manual,
                                    mode_focus && !manual);
    password_gui_mode_segment_style(gui->form_manual_btn, manual,
                                    mode_focus && manual);
    password_gui_label_color(gui->form_gen_seg_label,
                             !manual ? PW_COLOR_TEXT : PW_COLOR_MUTED);
    password_gui_label_color(gui->form_manual_seg_label,
                             manual ? PW_COLOR_TEXT : PW_COLOR_MUTED);

    static const uint8_t checkbox_bits[PM_SETUP_CHECKBOX_COUNT] = {
        PM_CHARSET_UPPER, PM_CHARSET_LOWER, PM_CHARSET_DIGITS, PM_CHARSET_SYMBOLS
    };
    for (size_t i = 0; i < PM_SETUP_CHECKBOX_COUNT; i++) {
        bool checked = (gui->setup.enabled_mask & checkbox_bits[i]) != 0u;
        bool focused = focus == (uint8_t)(PM_SETUP_FOCUS_UPPER + i);
        if (checked) {
            lv_obj_add_state(gui->form_checkbox_rows[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(gui->form_checkbox_rows[i], LV_STATE_CHECKED);
        }
        password_gui_row_fill(gui->form_checkbox_rows[i], PW_COLOR_CARD, focused);
        password_gui_label_color(gui->form_checkbox_rows[i],
                                 (focused || checked) ? PW_COLOR_TEXT : PW_COLOR_MUTED);
    }

    char length_text[24];
    snprintf(length_text, sizeof(length_text), "Length %u  - +",
             (unsigned)gui->setup.gen_len);
    lv_label_set_text(gui->form_length_label, length_text);
    password_gui_row_fill(gui->form_length_row, PW_COLOR_CARD,
                          focus == PM_SETUP_FOCUS_LENGTH);
    password_gui_label_color(gui->form_length_label, PW_COLOR_TEXT);

    bool add_focus = focus == PM_SETUP_FOCUS_ADD;
    password_gui_row_fill(gui->form_add_row, PW_COLOR_CARD_ALT, add_focus);
    password_gui_label_color(gui->form_add_label, PW_COLOR_TEXT);
    password_gui_row_fill(gui->form_manual_add_row, PW_COLOR_CARD_ALT, add_focus);
    password_gui_label_color(gui->form_manual_add_label, PW_COLOR_TEXT);

    password_gui_set_hidden(gui->form_gen_panel, manual);
    password_gui_set_hidden(gui->form_manual_panel, !manual);

    bool manual_focus = focus == PM_SETUP_FOCUS_MANUAL;
    char masked[PW_MASK_MAX_STARS + 2];
    password_gui_mask_text(masked, sizeof(masked), gui->input_len);
    lv_label_set_text(gui->form_manual_field_label, "Password");
    lv_textarea_set_text(gui->form_manual_field_value, masked);
    password_gui_row_fill(gui->form_manual_row, PW_COLOR_CARD, manual_focus);
    password_gui_label_color(gui->form_manual_field_label, PW_COLOR_TEXT);
    password_gui_label_color(gui->form_manual_field_value, PW_COLOR_TEXT);
}

static void password_gui_render_message(password_gui_t *gui, const char *message)
{
    password_gui_set_hidden(gui->message_row, false);
    lv_label_set_text(gui->message_label, message);
}

static void password_gui_render_selected_local(password_gui_t *gui)
{
    password_gui_set_hidden(gui->name_card, false);
    char name_text[PM_NAME_MAX_LEN + 16];
    snprintf(name_text, sizeof(name_text), "Name: %s", gui->name);
    lv_label_set_text(gui->name_card_label, name_text);
    password_gui_set_hidden(gui->field_a_row, false);
    password_gui_render_field_row(gui->field_a_row, gui->field_a_label,
                                  gui->field_a_value, "Local password",
                                  gui->auth_input_len, true);
}

static void password_gui_render(password_gui_t *gui)
{
    if (!gui || !gui->title_label || !gui->footer_label) {
        return;
    }

    char footer[PW_FOOTER_BUF_SIZE];
    footer[0] = '\0';
    bool footer_status = false;
    const char *title = "Passwords";

    password_gui_hide_content(gui);

    switch (gui->mode) {
    case PW_GUI_ADD:
        title = "Add Password";
        switch (gui->state) {
        case ADD_STATE_SETUP: {
            password_gui_set_hidden(gui->field_a_row, false);
            password_gui_set_hidden(gui->field_b_row, false);
            bool focus_local = gui->setup_focus == 0u;
            password_gui_render_field_row(gui->field_a_row, gui->field_a_label,
                                          gui->field_a_value, "Local password",
                                          gui->pending_local_len, focus_local);
            password_gui_render_field_row(gui->field_b_row, gui->field_b_label,
                                          gui->field_b_value, "Confirm password",
                                          gui->auth_input_len, !focus_local);
            footer_status = password_gui_format_setup_footer(gui, footer, sizeof(footer));
            break;
        }
        case ADD_STATE_UNLOCK:
            password_gui_set_hidden(gui->field_a_row, false);
            password_gui_render_field_row(gui->field_a_row, gui->field_a_label,
                                          gui->field_a_value, "Local password",
                                          gui->auth_input_len, gui->auth_focus == 0u);
            password_gui_render_auth_buttons(gui, true, "Unlock");
            footer_status = password_gui_format_password_footer(
                gui, footer, sizeof(footer),
                gui->auth_focus == 2u ? "Enter: cancel" : "Enter: unlock");
            break;
        case ADD_STATE_FORM:
            password_gui_render_form(gui);
            if (gui->status[0] != '\0') {
                snprintf(footer, sizeof(footer), "%s", gui->status);
                footer_status = true;
            } else {
                snprintf(footer, sizeof(footer), "Up/Dn: focus  Enter: ok  Esc: exit");
            }
            break;
        case ADD_STATE_DONE: {
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Saved: %s", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Enter: new  Esc: exit");
            break;
        }
        default:
            break;
        }
        break;

    case PW_GUI_LIST:
        title = "List Passwords";
        password_gui_render_list(gui);
        footer_status = password_gui_format_list_footer(gui, footer, sizeof(footer), true);
        break;

    case PW_GUI_INPUT:
        title = "Input Password";
        switch (gui->state) {
        case INPUT_STATE_SELECT:
            password_gui_render_list(gui);
            footer_status = password_gui_format_list_footer(gui, footer, sizeof(footer), false);
            break;
        case INPUT_STATE_LOCAL:
            password_gui_render_selected_local(gui);
            footer_status = password_gui_format_password_footer(gui, footer,
                                                                sizeof(footer),
                                                                "Enter: type  Esc: cancel");
            break;
        case INPUT_STATE_TYPING: {
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Typing %s to host...", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Please wait");
            break;
        }
        case INPUT_STATE_DONE: {
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Typed %s to host", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Enter: new  Esc: exit");
            break;
        }
        case INPUT_STATE_FAILED: {
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Typing %s failed", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Enter: new  Esc: exit");
            break;
        }
        default:
            break;
        }
        break;

    case PW_GUI_PICKER:
        switch (gui->state) {
        case PICKER_STATE_LIST:
            title = "Select Password";
            password_gui_render_list(gui);
            footer_status = password_gui_format_list_footer(gui, footer, sizeof(footer), false);
            break;
        case PICKER_STATE_LOCAL:
            title = "Input Password";
            password_gui_render_selected_local(gui);
            footer_status = password_gui_format_password_footer(gui, footer,
                                                                sizeof(footer),
                                                                "Enter: type  Esc: cancel");
            break;
        case PICKER_STATE_TYPING: {
            title = "Input Password";
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Typing %s to host...", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Please wait");
            break;
        }
        case PICKER_STATE_DONE: {
            title = "Input Password";
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Typed %s to host", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Enter: new  Esc: exit");
            break;
        }
        case PICKER_STATE_FAILED: {
            title = "Input Password";
            char message[PW_FOOTER_BUF_SIZE];
            snprintf(message, sizeof(message), "Typing %s failed", gui->name);
            password_gui_render_message(gui, message);
            snprintf(footer, sizeof(footer), "Enter: new  Esc: exit");
            break;
        }
        default:
            break;
        }
        break;

    case PW_GUI_DELETE:
        title = "Delete Password";
        switch (gui->state) {
        case DELETE_STATE_UNLOCK:
            password_gui_set_hidden(gui->field_a_row, false);
            password_gui_render_field_row(gui->field_a_row, gui->field_a_label,
                                          gui->field_a_value, "Local password",
                                          gui->auth_input_len, gui->auth_focus == 0u);
            password_gui_render_auth_buttons(gui, true, "Unlock");
            footer_status = password_gui_format_password_footer(
                gui, footer, sizeof(footer),
                gui->auth_focus == 2u ? "Enter: cancel" : "Enter: unlock");
            break;
        case DELETE_STATE_SELECT:
            password_gui_render_list(gui);
            footer_status = password_gui_format_list_footer(gui, footer, sizeof(footer), false);
            break;
        case DELETE_STATE_CONFIRM: {
            password_gui_set_hidden(gui->confirm_prompt, false);
            password_gui_set_hidden(gui->confirm_buttons, false);
            char prompt[PW_STATUS_BUF_SIZE];
            snprintf(prompt, sizeof(prompt), "Delete %s?", gui->name);
            lv_label_set_text(gui->confirm_prompt_label, prompt);
            bool cancel_selected = gui->delete_confirm_cancel;
            password_gui_row_fill(gui->confirm_delete_btn, PW_COLOR_CARD_ALT,
                                  !cancel_selected);
            password_gui_row_fill(gui->confirm_cancel_btn, PW_COLOR_CARD_ALT,
                                  cancel_selected);
            if (gui->status[0] != '\0') {
                snprintf(footer, sizeof(footer), "%s", gui->status);
                footer_status = true;
            } else {
                snprintf(footer, sizeof(footer), "Enter: confirm  Backspace: cancel");
            }
            break;
        }
        default:
            break;
        }
        break;

    default:
        break;
    }

    if (gui->status[0] != '\0' && !footer_status) {
        snprintf(footer, sizeof(footer), "%s", gui->status);
        footer_status = true;
    }

    lv_label_set_text(gui->title_label, title);
    lv_label_set_text(gui->footer_label, footer);
    lv_obj_set_style_text_color(gui->footer_label,
                                lv_color_hex(footer_status ? PW_COLOR_ACCENT : PW_COLOR_MUTED), 0);
    /* Every rendered screen starts a fresh inactivity window after all
     * widgets and the status line have been updated. */
    menu_state_touch_activity();
}

static void password_gui_render_timed(password_gui_t *gui, const char *op)
{
    int64_t start_us = esp_timer_get_time();
    password_gui_render(gui);
    ESP_LOGI(TAG, "render %s: %llu ms", op,
             password_gui_elapsed_ms(start_us));
}

static void password_gui_wipe_auth_input(password_gui_t *gui)
{
    pm_secure_zero(gui->auth_input, sizeof(gui->auth_input));
    gui->auth_input_len = 0;
    gui->auth_focus = 0;
}

static void password_gui_cancel_auth(password_gui_t *gui)
{
    if (!gui) {
        return;
    }
    password_gui_wipe_auth_input(gui);
    gui->status[0] = '\0';
    switch (gui->mode) {
    case PW_GUI_ADD:
        if (gui->state == ADD_STATE_UNLOCK || gui->state == ADD_STATE_SETUP) {
            pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
            gui->pending_local_len = 0;
            gui->setup_focus = 0;
            gui->state = ADD_STATE_FORM;
        }
        break;
    case PW_GUI_DELETE:
        if (gui->state == DELETE_STATE_UNLOCK) {
            gui->delete_confirm_cancel = false;
            gui->state = DELETE_STATE_CONFIRM;
        }
        break;
    case PW_GUI_INPUT:
        if (gui->state == INPUT_STATE_LOCAL) {
            pm_secure_zero(gui->name, sizeof(gui->name));
            gui->name_len = 0;
            (void)password_gui_load_select(gui);
        }
        break;
    case PW_GUI_PICKER:
        if (gui->state == PICKER_STATE_LOCAL) {
            pm_secure_zero(gui->name, sizeof(gui->name));
            gui->name_len = 0;
            (void)password_gui_load_picker(gui);
        }
        break;
    default:
        break;
    }
}

static bool password_gui_item_is_password_screen(const struct menu_item *item)
{
    if (!item || !item->prepare_gui_func) {
        return false;
    }
    return item->prepare_gui_func == keyboard_gui_prepare_passwords_add ||
           item->prepare_gui_func == keyboard_gui_prepare_passwords_list ||
           item->prepare_gui_func == keyboard_gui_prepare_passwords_input ||
           item->prepare_gui_func == keyboard_gui_prepare_passwords_delete ||
           item->prepare_gui_func == keyboard_gui_passwords_prepare_picker;
}

static bool password_gui_item_is_password_group(const struct menu_item *item)
{
    if (!item) {
        return false;
    }
    struct menu_item *child;
    LIST_FOREACH(child, &item->children, entry) {
        if (password_gui_item_is_password_screen(child)) {
            return true;
        }
    }
    return false;
}

static bool password_gui_item_in_visit(const struct menu_item *item)
{
    return password_gui_item_is_password_screen(item) ||
           password_gui_item_is_password_group(item);
}

void keyboard_gui_passwords_on_menu_navigate(struct menu_item *from,
                                             struct menu_item *to)
{
    bool from_in = password_gui_item_in_visit(from);
    bool to_in = password_gui_item_in_visit(to);
    if (to_in) {
        if (!from_in) {
            /* Entering a Password visit always starts unauthenticated. */
            if (password_manager_is_unlocked()) {
                password_manager_lock();
            }
        }
        s_password_visit_active = true;
        return;
    }
    if (from_in && s_password_visit_active) {
        password_manager_lock();
    }
    s_password_visit_active = false;
}

bool keyboard_gui_passwords_handle_escape(void *user_ctx)
{
    password_gui_t *gui = (password_gui_t *)user_ctx;
    if (!gui) {
        return false;
    }
    bool cancellable = false;
    if (gui->mode == PW_GUI_ADD &&
        (gui->state == ADD_STATE_UNLOCK || gui->state == ADD_STATE_SETUP)) {
        cancellable = true;
    } else if (gui->mode == PW_GUI_DELETE &&
               gui->state == DELETE_STATE_UNLOCK) {
        cancellable = true;
    } else if ((gui->mode == PW_GUI_INPUT && gui->state == INPUT_STATE_LOCAL) ||
               (gui->mode == PW_GUI_PICKER && gui->state == PICKER_STATE_LOCAL)) {
        cancellable = true;
    }
    if (!cancellable) {
        return false;
    }
    password_gui_cancel_auth(gui);
    password_gui_render(gui);
    return true;
}

static void password_gui_destroy_active(void)
{
    password_gui_t *gui = s_active_gui;
    if (!gui) {
        return;
    }
    if (s_active_input_gui == gui) {
        s_active_input_gui = NULL;
    }
    s_active_gui = NULL;
    if (gui->owner && gui->owner->user_ctx == gui) {
        gui->owner->user_ctx = NULL;
    }
    password_gui_wipe_secrets(gui);
    pm_setup_reset(&gui->setup);
    if (gui->container) {
        lv_obj_delete(gui->container);
        gui->container = NULL;
    }
    free(gui);
}

static esp_err_t password_gui_prepare(struct menu_item *self, password_gui_mode_t mode)
{
    if (!self) {
        return ESP_ERR_INVALID_ARG;
    }
    password_manager_init();

    if (!self->user_ctx) {
        /* Defensive: never leave a previous password tree alive if navigation
         * somehow skipped its post callback. */
        if (s_active_gui) {
            password_gui_destroy_active();
        }
        password_gui_t *created = password_gui_create();
        if (!created) {
            s_active_input_gui = NULL;
            self->user_ctx = NULL;
            return ESP_ERR_NO_MEM;
        }
        created->owner = self;
        s_active_gui = created;
        self->user_ctx = created;
    }
    password_gui_t *gui = (password_gui_t *)self->user_ctx;
    if (s_active_gui != gui) {
        if (s_active_gui) {
            password_gui_destroy_active();
        }
        s_active_gui = gui;
        gui->owner = self;
    }
    gui->mode = mode;
    s_active_input_gui = (mode == PW_GUI_INPUT || mode == PW_GUI_PICKER) ? gui : NULL;

    password_gui_reset_flow(gui);
    if (mode == PW_GUI_LIST) {
        password_gui_load_list(gui);
    } else if (mode == PW_GUI_PICKER) {
        (void)password_gui_load_picker(gui);
    } else if (mode == PW_GUI_INPUT || mode == PW_GUI_DELETE) {
        (void)password_gui_load_select(gui);
    }
    password_gui_set_hidden(gui->container, false);
    password_gui_render_timed(gui, "prepare");
    return ESP_OK;
}

static esp_err_t password_gui_post(struct menu_item *self)
{
    /* Leaving a screen never locks directly: submenu transitions preserve
     * the visit auth, and keyboard_gui_passwords_on_menu_navigate() locks
     * when the whole Password visit (or direct picker) is left. */
    if (!self) {
        return ESP_OK;
    }
    password_gui_t *gui = (password_gui_t *)self->user_ctx;
    self->user_ctx = NULL;
    if (!gui) {
        return ESP_OK;
    }
    if (gui->owner == self) {
        gui->owner = NULL;
    }
    if (s_active_input_gui == gui) {
        s_active_input_gui = NULL;
    }
    if (s_active_gui == gui) {
        s_active_gui = NULL;
    }
    password_gui_wipe_secrets(gui);
    pm_setup_reset(&gui->setup);
    if (gui->container) {
        lv_obj_delete(gui->container);
        gui->container = NULL;
    }
    free(gui);
    return ESP_OK;
}

static bool password_gui_input_char(char *buf, size_t *len, size_t max_len,
                                    char ch, bool allow_space)
{
    uint8_t c = (uint8_t)ch;
    bool valid = allow_space ? pm_is_printable_ascii(c) : pm_is_printable_nonspace(c);
    if (!valid || *len >= max_len) {
        return false;
    }
    buf[*len] = (char)c;
    (*len)++;
    buf[*len] = '\0';
    return true;
}

static bool password_gui_input_backspace(char *buf, size_t *len)
{
    if (*len == 0) {
        return false;
    }
    (*len)--;
    buf[*len] = '\0';
    return true;
}

static bool password_gui_handle_auth_prompt_input(password_gui_t *gui,
                                                  input_event_e input_event,
                                                  char key_code)
{
    if (input_event == INPUT_EVENT_KEYCODE || input_event == INPUT_EVENT_BACKSPACE) {
        if (gui->auth_focus == 0u) {
            return password_gui_handle_password_input(gui, input_event, key_code);
        }
        if (input_event == INPUT_EVENT_BACKSPACE) {
            gui->auth_focus = 0u;
            gui->status[0] = '\0';
            password_gui_render(gui);
        }
        return true;
    }
    int direction = 0;
    if (input_event == INPUT_EVENT_UP_ARROW || input_event == INPUT_EVENT_LEFT_ARROW ||
        input_event == INPUT_EVENT_ENCODER_CCW) {
        direction = -1;
    } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
               input_event == INPUT_EVENT_RIGHT_ARROW ||
               input_event == INPUT_EVENT_ENCODER_CW ||
               input_event == INPUT_EVENT_TAB) {
        direction = 1;
    }
    if (direction != 0) {
        uint8_t next = (uint8_t)((gui->auth_focus + 3u + (direction < 0 ? 2u : 1u)) % 3u);
        if (next != gui->auth_focus) {
            gui->auth_focus = next;
            gui->status[0] = '\0';
            password_gui_render(gui);
        }
        return true;
    }
    return true;
}

static bool password_gui_handle_password_input(password_gui_t *gui,
                                               input_event_e input_event,
                                               char key_code)
{
    if (input_event == INPUT_EVENT_KEYCODE) {
        if (password_gui_input_char(gui->auth_input, &gui->auth_input_len,
                                    PM_LOCAL_MAX_LEN, key_code, false)) {
            gui->status[0] = '\0';
            password_gui_render(gui);
        }
        return true;
    }
    if (input_event == INPUT_EVENT_BACKSPACE) {
        if (password_gui_input_backspace(gui->auth_input, &gui->auth_input_len)) {
            gui->status[0] = '\0';
            password_gui_render(gui);
        } else {
            password_gui_cancel_auth(gui);
            password_gui_render(gui);
        }
        return true;
    }
    return true;
}

static bool password_gui_handle_select_key(password_gui_t *gui, input_event_e event)
{
    int direction = 0;
    if (event == INPUT_EVENT_UP_ARROW || event == INPUT_EVENT_LEFT_ARROW ||
        event == INPUT_EVENT_ENCODER_CCW) {
        direction = -1;
    } else if (event == INPUT_EVENT_DOWN_ARROW || event == INPUT_EVENT_RIGHT_ARROW ||
               event == INPUT_EVENT_ENCODER_CW || event == INPUT_EVENT_TAB) {
        direction = 1;
    }
    if (direction == 0) {
        return false;
    }
    if (pm_picker_move(&gui->picker, direction)) {
        gui->status[0] = '\0';
        password_gui_render(gui);
    }
    return true;
}

static bool password_gui_handle_form_input(password_gui_t *gui,
                                           input_event_e input_event,
                                           char key_code)
{
    uint8_t focus = gui->setup.focus;

    if (focus == PM_SETUP_FOCUS_NAME) {
        if (input_event == INPUT_EVENT_KEYCODE) {
            if (password_gui_input_char(gui->form_name, &gui->form_name_len,
                                        PM_NAME_MAX_LEN, key_code, true)) {
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
        if (input_event == INPUT_EVENT_BACKSPACE) {
            if (password_gui_input_backspace(gui->form_name, &gui->form_name_len)) {
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
    } else if (focus == PM_SETUP_FOCUS_MANUAL) {
        if (input_event == INPUT_EVENT_KEYCODE) {
            if (password_gui_input_char(gui->input, &gui->input_len,
                                        PM_PASSWORD_MAX_LEN, key_code, false)) {
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
        if (input_event == INPUT_EVENT_BACKSPACE) {
            if (password_gui_input_backspace(gui->input, &gui->input_len)) {
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
    } else if (focus == PM_SETUP_FOCUS_MODE) {
        if (input_event == INPUT_EVENT_LEFT_ARROW ||
            input_event == INPUT_EVENT_RIGHT_ARROW) {
            bool want_manual = input_event == INPUT_EVENT_RIGHT_ARROW;
            if (gui->setup.manual_mode != want_manual) {
                pm_setup_set_manual(&gui->setup, want_manual);
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
    } else if (focus == PM_SETUP_FOCUS_LENGTH) {
        if (input_event == INPUT_EVENT_LEFT_ARROW ||
            input_event == INPUT_EVENT_RIGHT_ARROW) {
            int delta = input_event == INPUT_EVENT_RIGHT_ARROW ? 1 : -1;
            if (pm_setup_adjust_length(&gui->setup, delta)) {
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
    }

    int direction = 0;
    if (input_event == INPUT_EVENT_UP_ARROW || input_event == INPUT_EVENT_LEFT_ARROW ||
        input_event == INPUT_EVENT_ENCODER_CCW) {
        direction = -1;
    } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
               input_event == INPUT_EVENT_RIGHT_ARROW ||
               input_event == INPUT_EVENT_ENCODER_CW ||
               input_event == INPUT_EVENT_TAB) {
        direction = 1;
    }
    if (direction != 0) {
        if (pm_setup_move_focus(&gui->setup, direction)) {
            gui->status[0] = '\0';
            password_gui_render(gui);
        }
        return true;
    }
    return true;
}

bool keyboard_gui_passwords_handle_input(void *user_ctx, input_event_e input_event, char key_code)
{
    password_gui_t *gui = (password_gui_t *)user_ctx;
    if (!gui) {
        return false;
    }
    if (input_event == INPUT_EVENT_ESC) {
        if (keyboard_gui_passwords_handle_escape(gui)) {
            return true;
        }
        return false;
    }

    switch (gui->mode) {
    case PW_GUI_ADD:
        switch (gui->state) {
        case ADD_STATE_SETUP: {
            char *buf = gui->setup_focus == 0u ? gui->pending_local : gui->auth_input;
            size_t *len = gui->setup_focus == 0u ? &gui->pending_local_len
                                                 : &gui->auth_input_len;
            if (input_event == INPUT_EVENT_KEYCODE) {
                if (password_gui_input_char(buf, len, PM_LOCAL_MAX_LEN, key_code, false)) {
                    gui->status[0] = '\0';
                    password_gui_render(gui);
                }
                return true;
            }
            if (input_event == INPUT_EVENT_BACKSPACE) {
                if (password_gui_input_backspace(buf, len)) {
                    gui->status[0] = '\0';
                    password_gui_render(gui);
                } else {
                    password_gui_cancel_auth(gui);
                    password_gui_render(gui);
                }
                return true;
            }
            uint8_t next_focus = gui->setup_focus;
            if (input_event == INPUT_EVENT_TAB) {
                next_focus = gui->setup_focus == 0u ? 1u : 0u;
            } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
                       input_event == INPUT_EVENT_RIGHT_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CW) {
                next_focus = 1u;
            } else if (input_event == INPUT_EVENT_UP_ARROW ||
                       input_event == INPUT_EVENT_LEFT_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CCW) {
                next_focus = 0u;
            } else {
                return true;
            }
            if (next_focus != gui->setup_focus) {
                gui->setup_focus = next_focus;
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
        case ADD_STATE_UNLOCK:
            return password_gui_handle_auth_prompt_input(gui, input_event, key_code);
        case ADD_STATE_FORM:
            return password_gui_handle_form_input(gui, input_event, key_code);
        case ADD_STATE_DONE:
        default:
            return true;
        }

    case PW_GUI_LIST:
        if (gui->state == LIST_STATE_ENTRIES) {
            (void)password_gui_handle_select_key(gui, input_event);
            return true;
        }
        return true;

    case PW_GUI_INPUT:
        switch (gui->state) {
        case INPUT_STATE_SELECT:
            (void)password_gui_handle_select_key(gui, input_event);
            return true;
        case INPUT_STATE_LOCAL:
            return password_gui_handle_password_input(gui, input_event, key_code);
        case INPUT_STATE_TYPING:
        case INPUT_STATE_DONE:
        case INPUT_STATE_FAILED:
        default:
            return true;
        }

    case PW_GUI_PICKER:
        switch (gui->state) {
        case PICKER_STATE_LIST:
            (void)password_gui_handle_select_key(gui, input_event);
            return true;
        case PICKER_STATE_LOCAL:
            return password_gui_handle_password_input(gui, input_event, key_code);
        case PICKER_STATE_TYPING:
        case PICKER_STATE_DONE:
        case PICKER_STATE_FAILED:
        default:
            return true;
        }

    case PW_GUI_DELETE:
        switch (gui->state) {
        case DELETE_STATE_UNLOCK:
            return password_gui_handle_auth_prompt_input(gui, input_event, key_code);
        case DELETE_STATE_SELECT:
            (void)password_gui_handle_select_key(gui, input_event);
            return true;
        case DELETE_STATE_CONFIRM: {
            if (input_event == INPUT_EVENT_BACKSPACE) {
                (void)password_gui_delete_cancel(gui);
                password_gui_render(gui);
                return true;
            }
            bool next_cancel = gui->delete_confirm_cancel;
            if (input_event == INPUT_EVENT_TAB) {
                next_cancel = !gui->delete_confirm_cancel;
            } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
                       input_event == INPUT_EVENT_RIGHT_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CW) {
                next_cancel = true;
            } else if (input_event == INPUT_EVENT_UP_ARROW ||
                       input_event == INPUT_EVENT_LEFT_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CCW) {
                next_cancel = false;
            } else {
                return true;
            }
            if (next_cancel != gui->delete_confirm_cancel) {
                gui->delete_confirm_cancel = next_cancel;
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        }
        default:
            return true;
        }

    default:
        return false;
    }
}

static bool password_gui_delete_cancel(password_gui_t *gui)
{
    pm_secure_zero(gui->name, sizeof(gui->name));
    gui->name_len = 0;
    gui->delete_confirm_cancel = false;
    gui->status[0] = '\0';
    return password_gui_load_select(gui);
}

static bool password_gui_prepare_name(password_gui_t *gui, bool check_exists,
                                      char *out, size_t *out_len)
{
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    if (pm_validate_name(gui->form_name, gui->form_name_len) != PM_OK) {
        snprintf(gui->status, sizeof(gui->status), "Name 1-15 printable");
        return false;
    }
    pm_trim_name(gui->form_name, gui->form_name_len, &trimmed, &trimmed_len);
    if (pm_name_is_reserved(trimmed, trimmed_len)) {
        snprintf(gui->status, sizeof(gui->status), "Name meta is reserved");
        return false;
    }
    if (check_exists) {
        bool exists = false;
        pm_status_t st = password_manager_exists(trimmed, trimmed_len, &exists);
        if (st != PM_OK) {
            password_gui_set_error(gui, st);
            return false;
        }
        if (exists) {
            snprintf(gui->status, sizeof(gui->status), "Name already exists");
            return false;
        }
    }
    if (out) {
        memcpy(out, trimmed, trimmed_len);
        out[trimmed_len] = '\0';
    }
    if (out_len) {
        *out_len = trimmed_len;
    }
    return true;
}

static bool password_gui_try_add(password_gui_t *gui, const char *password,
                                 size_t password_len)
{
    int64_t start_us = esp_timer_get_time();
    pm_status_t st = password_manager_add(gui->name, gui->name_len,
                                          password, password_len);
    ESP_LOGI(TAG, "add save: %llu ms status=%d",
             password_gui_elapsed_ms(start_us), (int)st);
    if (st == PM_OK) {
        gui->state = ADD_STATE_DONE;
        gui->status[0] = '\0';
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
        gui->pending_local_len = 0;
        pm_secure_zero(gui->form_name, sizeof(gui->form_name));
        gui->form_name_len = 0;
        password_gui_wipe_auth_input(gui);
        return true;
    }
    if (st == PM_ERR_DUPLICATE_NAME || st == PM_ERR_RESERVED_NAME ||
        st == PM_ERR_NAME) {
        gui->setup.focus = PM_SETUP_FOCUS_NAME;
    }
    password_gui_set_error(gui, st);
    return false;
}

static bool password_gui_commit_add(password_gui_t *gui)
{
    if (gui->setup.manual_mode) {
        return password_gui_try_add(gui, gui->input, gui->input_len);
    }
    if (gui->setup.enabled_mask == 0u) {
        snprintf(gui->status, sizeof(gui->status), "Keep at least one set");
        return false;
    }
    if (gui->setup.gen_len < PM_GEN_MIN_LEN ||
        gui->setup.gen_len > PM_GEN_MAX_LEN) {
        snprintf(gui->status, sizeof(gui->status), "Length 8-64");
        return false;
    }
    char generated[PM_PASSWORD_MAX_LEN + 1];
    memset(generated, 0, sizeof(generated));
    bool ok = password_manager_generate_password(generated, sizeof(generated),
                                                 gui->setup.gen_len,
                                                 gui->setup.enabled_mask);
    bool added = false;
    if (!ok) {
        snprintf(gui->status, sizeof(gui->status), "Generate failed");
    } else {
        added = password_gui_try_add(gui, generated, gui->setup.gen_len);
    }
    pm_secure_zero(generated, sizeof(generated));
    return added;
}

static bool password_gui_action_form(password_gui_t *gui)
{
    switch (gui->setup.focus) {
    case PM_SETUP_FOCUS_NAME:
        if (!password_gui_prepare_name(gui, true, NULL, NULL)) {
            return false;
        }
        gui->setup.focus = PM_SETUP_FOCUS_MODE;
        gui->status[0] = '\0';
        return true;
    case PM_SETUP_FOCUS_MODE:
        pm_setup_set_manual(&gui->setup, !gui->setup.manual_mode);
        gui->status[0] = '\0';
        return true;
    case PM_SETUP_FOCUS_UPPER:
    case PM_SETUP_FOCUS_LOWER:
    case PM_SETUP_FOCUS_DIGITS:
    case PM_SETUP_FOCUS_SYMBOLS: {
        pm_setup_toggle_result_t result = pm_setup_toggle_focus(&gui->setup);
        if (result == PM_SETUP_TOGGLE_REJECTED_LAST) {
            snprintf(gui->status, sizeof(gui->status), "Keep at least one set");
            return false;
        }
        if (result == PM_SETUP_TOGGLE_CHANGED) {
            gui->status[0] = '\0';
            return true;
        }
        return false;
    }
    case PM_SETUP_FOCUS_LENGTH: {
        bool changed = pm_setup_adjust_length(&gui->setup, 1);
        gui->status[0] = '\0';
        return changed;
    }
    case PM_SETUP_FOCUS_MANUAL:
        if (pm_validate_password(gui->input, gui->input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Password 8-64 no spaces");
            return false;
        }
        gui->setup.focus = PM_SETUP_FOCUS_ADD;
        gui->status[0] = '\0';
        return true;
    case PM_SETUP_FOCUS_ADD: {
        /* The name was already validated/looked up when leaving the name
         * field; add performs its own duplicate-name check under the vault
         * lock, so an immediate second NVS scan here is redundant. */
        if (!password_gui_prepare_name(gui, false, gui->name, &gui->name_len)) {
            return false;
        }
        if (gui->setup.manual_mode) {
            if (pm_validate_password(gui->input, gui->input_len) != PM_OK) {
                snprintf(gui->status, sizeof(gui->status), "Password 8-64 no spaces");
                gui->setup.focus = PM_SETUP_FOCUS_MANUAL;
                return false;
            }
        } else {
            if (gui->setup.enabled_mask == 0u) {
                snprintf(gui->status, sizeof(gui->status), "Keep at least one set");
                return false;
            }
            if (gui->setup.gen_len < PM_GEN_MIN_LEN ||
                gui->setup.gen_len > PM_GEN_MAX_LEN) {
                snprintf(gui->status, sizeof(gui->status), "Length 8-64");
                return false;
            }
        }

        bool initialized = false;
        pm_status_t st = password_manager_vault_probe(&initialized);
        if (st != PM_OK) {
            password_gui_set_error(gui, st);
            return false;
        }
        if (!initialized) {
            password_gui_wipe_auth_input(gui);
            pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
            gui->pending_local_len = 0;
            gui->setup_focus = 0;
            gui->status[0] = '\0';
            gui->state = ADD_STATE_SETUP;
            return true;
        }
        if (!password_manager_is_unlocked()) {
            password_gui_wipe_auth_input(gui);
            gui->status[0] = '\0';
            gui->state = ADD_STATE_UNLOCK;
            return true;
        }
        return password_gui_commit_add(gui);
    }
    default:
        return false;
    }
}

static bool password_gui_action_add(password_gui_t *gui)
{
    switch (gui->state) {
    case ADD_STATE_SETUP: {
        if (gui->setup_focus == 0u) {
            if (pm_validate_local_password(gui->pending_local,
                                           gui->pending_local_len) != PM_OK) {
                snprintf(gui->status, sizeof(gui->status),
                         "Use 8-64 chars, no spaces");
                return false;
            }
            gui->setup_focus = 1u;
            gui->status[0] = '\0';
            return true;
        }
        if (pm_validate_local_password(gui->pending_local,
                                       gui->pending_local_len) != PM_OK) {
            gui->setup_focus = 0u;
            snprintf(gui->status, sizeof(gui->status),
                     "Use 8-64 chars, no spaces");
            return false;
        }
        bool matches = gui->auth_input_len == gui->pending_local_len &&
                       memcmp(gui->auth_input, gui->pending_local,
                              gui->auth_input_len) == 0;
        if (!matches) {
            snprintf(gui->status, sizeof(gui->status), "Passwords do not match");
            return false;
        }
        int64_t setup_start_us = esp_timer_get_time();
        pm_status_t st = password_manager_setup_local(gui->pending_local,
                                                      gui->pending_local_len);
        ESP_LOGI(TAG, "setup local password: %llu ms status=%d",
                 password_gui_elapsed_ms(setup_start_us), (int)st);
        if (st == PM_OK) {
            pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
            gui->pending_local_len = 0;
            password_gui_wipe_auth_input(gui);
            gui->status[0] = '\0';
            gui->state = ADD_STATE_FORM;
            return password_gui_commit_add(gui);
        }
        if (st == PM_ERR_ALREADY_INITIALIZED) {
            password_gui_wipe_auth_input(gui);
            pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
            gui->pending_local_len = 0;
            gui->auth_focus = 0;
            gui->state = ADD_STATE_UNLOCK;
            gui->status[0] = '\0';
            return true;
        }
        password_gui_set_error(gui, st);
        return false;
    }

    case ADD_STATE_UNLOCK:
        if (gui->auth_focus == 2u) {
            password_gui_cancel_auth(gui);
            return true;
        }
        if (pm_validate_local_password(gui->auth_input, gui->auth_input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
            return false;
        }
        {
            int64_t unlock_start_us = esp_timer_get_time();
            pm_status_t st = password_manager_unlock(gui->auth_input,
                                                     gui->auth_input_len);
            ESP_LOGI(TAG, "unlock: %llu ms status=%d",
                     password_gui_elapsed_ms(unlock_start_us), (int)st);
            password_gui_wipe_auth_input(gui);
            if (st == PM_OK) {
                gui->status[0] = '\0';
                gui->state = ADD_STATE_FORM;
                return password_gui_commit_add(gui);
            }
            password_gui_set_error(gui, st);
            return false;
        }

    case ADD_STATE_FORM:
        return password_gui_action_form(gui);

    case ADD_STATE_DONE:
        password_gui_reset_flow(gui);
        return true;

    default:
        return false;
    }
}

/* Count + allocate the current plaintext name list dynamically. Retries when
 * the record count changes between count and list; never uses a fixed cap. */
static bool password_gui_load_entries(password_gui_t *gui)
{
    password_gui_release_entries(gui);

    size_t count = 0;
    pm_status_t st = password_manager_count(&count);
    if (st != PM_OK) {
        password_gui_set_error(gui, st);
        return false;
    }
    if (count == 0) {
        gui->status[0] = '\0';
        gui->list_loaded = true;
        return true;
    }

    for (int attempt = 0; attempt < PW_LIST_RETRY_LIMIT; attempt++) {
        if (count > ((size_t)-1) / sizeof(pm_entry_t)) {
            snprintf(gui->status, sizeof(gui->status), "No memory");
            return false;
        }
        pm_entry_t *buffer = calloc(count, sizeof(pm_entry_t));
        if (!buffer) {
            snprintf(gui->status, sizeof(gui->status), "No memory");
            return false;
        }
        size_t actual = 0;
        st = password_manager_list(buffer, count, &actual);
        if (st == PM_OK) {
            pm_picker_sort_entries(buffer, actual);
            gui->entries = buffer;
            gui->entry_capacity = count;
            gui->entry_count = actual;
            gui->list_loaded = true;
            gui->status[0] = '\0';
            return true;
        }
        pm_secure_zero(buffer, count * sizeof(pm_entry_t));
        free(buffer);
        if (st != PM_ERR_BUFFER_TOO_SMALL) {
            password_gui_set_error(gui, st);
            return false;
        }
        size_t next = 0;
        st = password_manager_count(&next);
        if (st != PM_OK) {
            password_gui_set_error(gui, st);
            return false;
        }
        if (next == 0) {
            gui->status[0] = '\0';
            gui->list_loaded = true;
            return true;
        }
        count = next;
    }
    snprintf(gui->status, sizeof(gui->status), "List busy, retry");
    return false;
}

static bool password_gui_load_entries_timed(password_gui_t *gui)
{
    int64_t start_us = esp_timer_get_time();
    bool ok = password_gui_load_entries(gui);
    ESP_LOGI(TAG, "list load: %llu ms entries=%u ok=%d",
             password_gui_elapsed_ms(start_us), (unsigned)gui->entry_count,
             ok ? 1 : 0);
    return ok;
}

static bool password_gui_load_list(password_gui_t *gui)
{
    gui->state = LIST_STATE_ENTRIES;
    bool ok = password_gui_load_entries_timed(gui);
    pm_picker_init(&gui->picker, gui->entry_count, PW_LIST_VISIBLE_ITEMS);
    return ok;
}

static bool password_gui_load_select(password_gui_t *gui)
{
    if (gui->mode == PW_GUI_DELETE) {
        gui->state = DELETE_STATE_SELECT;
    } else {
        gui->state = INPUT_STATE_SELECT;
    }
    pm_picker_init(&gui->picker, 0, PW_LIST_VISIBLE_ITEMS);
    if (!password_gui_load_entries_timed(gui)) {
        return false;
    }
    pm_picker_init(&gui->picker, gui->entry_count, PW_LIST_VISIBLE_ITEMS);
    return true;
}

static bool password_gui_load_picker(password_gui_t *gui)
{
    gui->state = PICKER_STATE_LIST;
    pm_picker_init(&gui->picker, 0, PW_LIST_VISIBLE_ITEMS);
    if (!password_gui_load_entries_timed(gui)) {
        return false;
    }
    pm_picker_init(&gui->picker, gui->entry_count, PW_LIST_VISIBLE_ITEMS);
    return true;
}

static bool password_gui_action_list(password_gui_t *gui)
{
    return password_gui_load_list(gui) && gui->entry_count > 0;
}

static void password_gui_set_typing_state(password_gui_t *gui)
{
    gui->state = gui->mode == PW_GUI_PICKER ? PICKER_STATE_TYPING
                                            : INPUT_STATE_TYPING;
}

static void password_gui_set_result_state(password_gui_t *gui, bool success)
{
    if (gui->mode == PW_GUI_PICKER) {
        gui->state = success ? PICKER_STATE_DONE : PICKER_STATE_FAILED;
    } else {
        gui->state = success ? INPUT_STATE_DONE : INPUT_STATE_FAILED;
    }
}

static bool password_gui_decrypt_and_type(password_gui_t *gui)
{
    if (gui->name_len == 0) {
        snprintf(gui->status, sizeof(gui->status), "No password selected");
        return false;
    }

    char password[PM_PASSWORD_MAX_LEN + 1];
    memset(password, 0, sizeof(password));
    size_t password_len = 0;
    int64_t decrypt_start_us = esp_timer_get_time();
    pm_status_t get_status = password_manager_get_password(
        gui->name, gui->name_len, password, sizeof(password), &password_len);
    ESP_LOGI(TAG, "record decrypt: %llu ms status=%d",
             password_gui_elapsed_ms(decrypt_start_us), (int)get_status);
    if (get_status != PM_OK) {
        password_gui_set_error(gui, get_status);
        pm_secure_zero(password, sizeof(password));
        return false;
    }

    bool valid = password_len >= PM_PASSWORD_MIN_LEN &&
                 password_len <= PM_PASSWORD_MAX_LEN &&
                 password[password_len] == '\0' &&
                 pm_validate_password(password, password_len) == PM_OK;
    bool started = false;
    if (!valid) {
        snprintf(gui->status, sizeof(gui->status), "Record error");
    } else {
        int64_t typing_start_us = esp_timer_get_time();
        pm_status_t out_status = password_manager_type_password_async(
            password, password_len);
        ESP_LOGI(TAG, "output queue: %llu ms status=%d",
                 password_gui_elapsed_ms(typing_start_us), (int)out_status);
        if (out_status == PM_OK) {
            gui->typing_started_us = typing_start_us;
            password_gui_set_typing_state(gui);
            gui->status[0] = '\0';
            started = true;
        } else if (out_status == PM_ERR_BUSY) {
            snprintf(gui->status, sizeof(gui->status), "Output busy");
        } else if (out_status == PM_ERR_OUTPUT) {
            snprintf(gui->status, sizeof(gui->status), "Target not ready");
        } else {
            password_gui_set_error(gui, out_status);
        }
    }
    pm_secure_zero(password, sizeof(password));
    return started;
}

static bool password_gui_verify_and_type(password_gui_t *gui)
{
    if (gui->name_len == 0) {
        snprintf(gui->status, sizeof(gui->status), "No password selected");
        return false;
    }
    if (password_manager_is_unlocked()) {
        password_gui_wipe_auth_input(gui);
        return password_gui_decrypt_and_type(gui);
    }
    if (pm_validate_local_password(gui->auth_input, gui->auth_input_len) != PM_OK) {
        snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
        return false;
    }

    int64_t unlock_start_us = esp_timer_get_time();
    pm_status_t st = password_manager_unlock(gui->auth_input, gui->auth_input_len);
    ESP_LOGI(TAG, "unlock: %llu ms status=%d",
             password_gui_elapsed_ms(unlock_start_us), (int)st);
    password_gui_wipe_auth_input(gui);
    if (st != PM_OK) {
        password_gui_set_error(gui, st);
        return false;
    }
    return password_gui_decrypt_and_type(gui);
}

static bool password_gui_take_selected_name(password_gui_t *gui)
{
    const pm_entry_t *entry = NULL;
    if (!pm_picker_confirm(&gui->picker, gui->entries, gui->entry_count, &entry)) {
        return false;
    }
    if (!entry || entry->name_len == 0 || entry->name_len > PM_NAME_MAX_LEN) {
        return false;
    }
    memcpy(gui->name, entry->name, entry->name_len);
    gui->name[entry->name_len] = '\0';
    gui->name_len = entry->name_len;
    password_gui_release_entries(gui);
    gui->status[0] = '\0';
    password_gui_wipe_auth_input(gui);
    return true;
}

/* Enter on a name-list screen with nothing selectable: show the empty-state
 * hint only if the list actually loaded. If loading failed (corrupt/storage/
 * full/etc.), keep the load error status intact instead of overwriting it. */
static void password_gui_handle_unselected_list(password_gui_t *gui)
{
    if (gui->list_loaded && gui->entry_count == 0 && gui->status[0] == '\0') {
        snprintf(gui->status, sizeof(gui->status), "No saved passwords");
    }
}

static bool password_gui_action_input(password_gui_t *gui)
{
    switch (gui->state) {
    case INPUT_STATE_SELECT:
        if (!password_gui_take_selected_name(gui)) {
            password_gui_handle_unselected_list(gui);
            return false;
        }
        gui->state = INPUT_STATE_LOCAL;
        gui->status[0] = '\0';
        if (password_manager_is_unlocked()) {
            return password_gui_decrypt_and_type(gui);
        }
        return true;

    case INPUT_STATE_LOCAL:
        return password_gui_verify_and_type(gui);

    case INPUT_STATE_TYPING:
        /* Keep the screen in the typing state until the worker reports back;
         * Enter/Backspace/Esc/encoder are ignored while the job is active. */
        return false;

    case INPUT_STATE_FAILED:
    case INPUT_STATE_DONE:
        password_gui_reset_flow(gui);
        return password_gui_load_select(gui);

    default:
        return false;
    }
}

static bool password_gui_is_typing_state(const password_gui_t *gui)
{
    if (!gui) {
        return false;
    }
    if (gui->mode == PW_GUI_INPUT) {
        return gui->state == INPUT_STATE_TYPING;
    }
    if (gui->mode == PW_GUI_PICKER) {
        return gui->state == PICKER_STATE_TYPING;
    }
    return false;
}

void keyboard_gui_passwords_poll(void)
{
    password_gui_t *gui = s_active_input_gui;
    if (!password_gui_is_typing_state(gui)) {
        return;
    }

    pm_output_state_t state = password_manager_output_state(NULL);
    if (state == PM_OUTPUT_TYPING || state == PM_OUTPUT_IDLE) {
        return;
    }

    password_gui_set_result_state(gui, state == PM_OUTPUT_SUCCESS);
    gui->status[0] = '\0';
    if (gui->typing_started_us > 0) {
        ESP_LOGI(TAG, "typing job: %llu ms ok=%d",
                 password_gui_elapsed_ms(gui->typing_started_us),
                 state == PM_OUTPUT_SUCCESS ? 1 : 0);
        gui->typing_started_us = 0;
    }
    menu_state_touch_activity();
    password_gui_render_timed(gui, "typing");
}

bool keyboard_gui_passwords_is_typing(void)
{
    return password_gui_is_typing_state(s_active_input_gui);
}

static bool password_gui_action_picker(password_gui_t *gui)
{
    switch (gui->state) {
    case PICKER_STATE_LIST:
        if (!password_gui_take_selected_name(gui)) {
            password_gui_handle_unselected_list(gui);
            return false;
        }
        gui->state = PICKER_STATE_LOCAL;
        gui->status[0] = '\0';
        if (password_manager_is_unlocked()) {
            return password_gui_decrypt_and_type(gui);
        }
        return true;

    case PICKER_STATE_LOCAL:
        return password_gui_verify_and_type(gui);

    case PICKER_STATE_TYPING:
        return false;

    case PICKER_STATE_DONE:
    case PICKER_STATE_FAILED:
        password_gui_reset_flow(gui);
        return password_gui_load_picker(gui);

    default:
        return false;
    }
}

static bool password_gui_perform_delete(password_gui_t *gui)
{
    char deleted[PM_NAME_MAX_LEN + 1];
    memset(deleted, 0, sizeof(deleted));
    size_t deleted_len = gui->name_len < PM_NAME_MAX_LEN
                             ? gui->name_len
                             : PM_NAME_MAX_LEN;
    memcpy(deleted, gui->name, deleted_len);
    deleted[deleted_len] = '\0';

    int64_t delete_start_us = esp_timer_get_time();
    pm_status_t st = password_manager_delete(gui->name, gui->name_len);
    ESP_LOGI(TAG, "delete save: %llu ms status=%d",
             password_gui_elapsed_ms(delete_start_us), (int)st);
    if (st == PM_OK) {
        /* Stay unlocked for the rest of the Password-menu visit so several
         * records can be deleted without re-entering the local password. */
        pm_secure_zero(gui->name, sizeof(gui->name));
        gui->name_len = 0;
        gui->delete_confirm_cancel = false;
        bool reload_ok = password_gui_load_select(gui);
        if (reload_ok && gui->list_loaded) {
            if (deleted[0] != '\0') {
                snprintf(gui->status, sizeof(gui->status), "Deleted %s", deleted);
            } else {
                snprintf(gui->status, sizeof(gui->status), "Deleted");
            }
        }
        pm_secure_zero(deleted, sizeof(deleted));
        return reload_ok;
    }
    if (st == PM_ERR_NOT_UNLOCKED || st == PM_ERR_LOCKED) {
        password_gui_set_error(gui, st);
        gui->delete_confirm_cancel = false;
        password_gui_wipe_auth_input(gui);
        gui->state = DELETE_STATE_UNLOCK;
    } else if (st == PM_ERR_NOT_FOUND) {
        char err[PW_STATUS_BUF_SIZE];
        password_gui_set_error(gui, st);
        snprintf(err, sizeof(err), "%s", gui->status);
        pm_secure_zero(gui->name, sizeof(gui->name));
        gui->name_len = 0;
        gui->delete_confirm_cancel = false;
        (void)password_gui_load_select(gui);
        if (gui->list_loaded) {
            snprintf(gui->status, sizeof(gui->status), "%s", err);
        }
    } else {
        password_gui_set_error(gui, st);
    }
    pm_secure_zero(deleted, sizeof(deleted));
    return false;
}

static bool password_gui_action_delete(password_gui_t *gui)
{
    switch (gui->state) {
    case DELETE_STATE_UNLOCK:
        if (gui->auth_focus == 2u) {
            password_gui_cancel_auth(gui);
            return true;
        }
        if (pm_validate_local_password(gui->auth_input, gui->auth_input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
            return false;
        }
        {
            int64_t unlock_start_us = esp_timer_get_time();
            pm_status_t st = password_manager_unlock(gui->auth_input,
                                                     gui->auth_input_len);
            ESP_LOGI(TAG, "unlock: %llu ms status=%d",
                     password_gui_elapsed_ms(unlock_start_us), (int)st);
            password_gui_wipe_auth_input(gui);
            if (st == PM_OK) {
                gui->status[0] = '\0';
                gui->state = DELETE_STATE_CONFIRM;
                return password_gui_perform_delete(gui);
            }
            password_gui_set_error(gui, st);
            return false;
        }

    case DELETE_STATE_SELECT:
        if (!password_gui_take_selected_name(gui)) {
            password_gui_handle_unselected_list(gui);
            return false;
        }
        gui->state = DELETE_STATE_CONFIRM;
        gui->delete_confirm_cancel = false;
        gui->status[0] = '\0';
        return true;

    case DELETE_STATE_CONFIRM:
        if (gui->delete_confirm_cancel) {
            return password_gui_delete_cancel(gui);
        }
        if (password_manager_is_unlocked()) {
            return password_gui_perform_delete(gui);
        }
        password_gui_wipe_auth_input(gui);
        gui->delete_confirm_cancel = false;
        gui->status[0] = '\0';
        gui->state = DELETE_STATE_UNLOCK;
        return true;

    default:
        return false;
    }
}

esp_err_t keyboard_gui_passwords_action(void *user_ctx)
{
    password_gui_t *gui = (password_gui_t *)user_ctx;
    if (!gui) {
        return ESP_ERR_INVALID_ARG;
    }

    bool handled = false;
    switch (gui->mode) {
    case PW_GUI_ADD:
        handled = password_gui_action_add(gui);
        break;
    case PW_GUI_LIST:
        handled = password_gui_action_list(gui);
        break;
    case PW_GUI_INPUT:
        handled = password_gui_action_input(gui);
        break;
    case PW_GUI_PICKER:
        handled = password_gui_action_picker(gui);
        break;
    case PW_GUI_DELETE:
        handled = password_gui_action_delete(gui);
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    password_gui_render_timed(gui, "action");
    return handled ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t keyboard_gui_prepare_passwords_add(struct menu_item *self)
{
    return password_gui_prepare(self, PW_GUI_ADD);
}

esp_err_t keyboard_gui_prepare_passwords_list(struct menu_item *self)
{
    return password_gui_prepare(self, PW_GUI_LIST);
}

esp_err_t keyboard_gui_prepare_passwords_input(struct menu_item *self)
{
    return password_gui_prepare(self, PW_GUI_INPUT);
}

esp_err_t keyboard_gui_prepare_passwords_delete(struct menu_item *self)
{
    return password_gui_prepare(self, PW_GUI_DELETE);
}

esp_err_t keyboard_gui_post_passwords(struct menu_item *self)
{
    return password_gui_post(self);
}

esp_err_t keyboard_gui_passwords_prepare_picker(struct menu_item *self)
{
    return password_gui_prepare(self, PW_GUI_PICKER);
}
