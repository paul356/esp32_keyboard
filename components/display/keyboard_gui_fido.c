/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Security Key (FIDO/U2F/SSH) LVGL menu screens and modal confirmation
 * prompt for the 284x76 LCD. The FIDO crypto/USB backend is not part of this
 * file; it integrates through fido_ui.h. Without a registered backend every
 * screen explicitly reports Unsupported / Backend: Unavailable and no
 * enable/reset/PIN action is attempted.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "drv_loop.h"
#include "display_hardware_info.h"
#include "menu_state_machine.h"
#include "menu_enter_feedback.h"
#include "keyboard_gui_widgets.h"
#include "keyboard_gui_internal.h"
#include "password_layout.h"
#include "fido_ui.h"
#include "fido_layout.h"

#define TAG "gui_fido"

#define FIDO_COLOR_BG 0x202020u
#define FIDO_COLOR_CARD 0x202020u
#define FIDO_COLOR_BORDER 0x404040u
#define FIDO_COLOR_MUTED 0x808080u
#define FIDO_COLOR_FOCUS 0x0080FFu
#define FIDO_COLOR_ACCENT 0x00AAFFu
#define FIDO_COLOR_TEXT 0xFFFFFFu

enum {
    FIDO_UI_EVENT_PROMPT_REQUEST = 0,
    FIDO_UI_EVENT_PROMPT_CANCEL = 1,
};

ESP_EVENT_DEFINE_BASE(FIDO_UI_EVENTS);

static const char *fido_action_title(fido_ui_action_t action)
{
    switch (action) {
    case FIDO_UI_ACTION_LOGIN:
    case FIDO_UI_ACTION_CTAP2_LOGIN:
        return "SSH Login";
    case FIDO_UI_ACTION_CTAP2_REGISTER:
        return "Security Key";
    case FIDO_UI_ACTION_CTAP2_RESET:
        return "Reset Key?";
    case FIDO_UI_ACTION_REGISTER:
    default:
        return "SSH Register";
    }
}

static const char *fido_result_text(fido_ui_prompt_result_t result)
{
    switch (result) {
    case FIDO_UI_PROMPT_CONFIRMED:
        return "Confirmed";
    case FIDO_UI_PROMPT_CANCELLED:
        return "Cancelled";
    case FIDO_UI_PROMPT_TIMED_OUT:
        return "Timed out";
    case FIDO_UI_PROMPT_BUSY:
        return "Busy";
    case FIDO_UI_PROMPT_ERROR:
    default:
        return "Failed";
    }
}

static const char *fido_result_header(fido_ui_prompt_result_t result)
{
    switch (result) {
    case FIDO_UI_PROMPT_CONFIRMED:
        return "Done";
    case FIDO_UI_PROMPT_CANCELLED:
        return "Cancelled";
    case FIDO_UI_PROMPT_TIMED_OUT:
        return "Timed out";
    case FIDO_UI_PROMPT_BUSY:
        return "Busy";
    case FIDO_UI_PROMPT_ERROR:
    default:
        return "Error";
    }
}

static void fido_set_hidden(lv_obj_t *obj, bool hidden)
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

static lv_obj_t *fido_make_box(lv_obj_t *parent, int width, int height,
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

static lv_obj_t *fido_make_label(lv_obj_t *parent, const lv_font_t *font,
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

/* ------------------------------------------------------------------------- */
/* Security Key menu screens: Status, Enable/Disable, Reset, PIN Settings.   */
/* ------------------------------------------------------------------------- */

typedef enum {
    FIDO_SCREEN_STATUS = 0,
    FIDO_SCREEN_TOGGLE,
    FIDO_SCREEN_RESET,
    FIDO_SCREEN_PIN,
} fido_screen_kind_t;

typedef enum {
    FIDO_RESET_UNAVAILABLE = 0,
    FIDO_RESET_CONFIRM,
    FIDO_RESET_RUNNING,
    FIDO_RESET_DONE_OK,
    FIDO_RESET_DONE_FAIL,
} fido_reset_state_t;

typedef struct fido_screen {
    struct menu_item *owner;
    fido_screen_kind_t kind;
    lv_obj_t *container;
    lv_obj_t *header;
    lv_obj_t *title_label;
    lv_obj_t *status_label;
    lv_obj_t *content;
    lv_obj_t *line_labels[FIDO_SCREEN_LINE_COUNT];
    lv_obj_t *reset_card;
    lv_obj_t *reset_card_label;
    lv_obj_t *reset_warning_label;
    lv_obj_t *reset_hint_label;
    char toggle_feedback[24];
    fido_reset_state_t reset_state;
    bool reset_timer_active;
    int64_t reset_last_poll_us;
    uint32_t reset_elapsed_ms;
    fido_ui_status_t status;
    bool status_ok;
} fido_screen_t;

static fido_screen_t *s_active_screen = NULL;
static fido_screen_t *s_reset_screen = NULL;

static void fido_screen_destroy_active(void)
{
    fido_screen_t *gui = s_active_screen;
    if (!gui) {
        return;
    }
    if (s_reset_screen == gui) {
        s_reset_screen = NULL;
    }
    s_active_screen = NULL;
    if (gui->owner && gui->owner->user_ctx == gui) {
        gui->owner->user_ctx = NULL;
    }
    if (gui->container) {
        lv_obj_delete(gui->container);
    }
    free(gui);
}

static bool fido_screen_refresh_status(fido_screen_t *gui)
{
    if (!gui) {
        return false;
    }
    fido_ui_status_t status;
    if (!fido_ui_backend_registered() ||
        fido_ui_get_status(&status) != ESP_OK || !status.available) {
        memset(&gui->status, 0, sizeof(gui->status));
        gui->status_ok = false;
        return false;
    }
    gui->status = status;
    gui->status_ok = true;
    return true;
}

static fido_screen_t *fido_screen_create(fido_screen_kind_t kind)
{
    fido_screen_t *gui = calloc(1, sizeof(fido_screen_t));
    if (!gui) {
        ESP_LOGE(TAG, "Failed to allocate FIDO screen context");
        return NULL;
    }
    gui->kind = kind;
    gui->reset_state = FIDO_RESET_UNAVAILABLE;

    gui->container = lv_obj_create(lv_screen_active());
    if (!gui->container) {
        free(gui);
        return NULL;
    }
    lv_obj_set_size(gui->container, LCD_WIDTH, LCD_HEIGHT);
    lv_obj_set_pos(gui->container, 0, 0);
    lv_obj_set_style_bg_color(gui->container, lv_color_hex(FIDO_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(gui->container, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(gui->container, 0, 0);
    lv_obj_set_style_pad_all(gui->container, FIDO_SCREEN_PAD_PX, 0);
    lv_obj_set_style_pad_row(gui->container, 0, 0);
    lv_obj_set_style_pad_column(gui->container, 0, 0);
    lv_obj_remove_flag(gui->container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(gui->container, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flex_flow(gui->container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(gui->container, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    gui->header = fido_make_box(gui->container, FIDO_CONTENT_WIDTH_PX,
                                FIDO_HEADER_HEIGHT_PX, 0, 0, 0);
    if (!gui->header) {
        goto fail;
    }
    lv_obj_set_style_bg_opa(gui->header, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(gui->header, lv_color_hex(FIDO_COLOR_BG), 0);
    lv_obj_set_flex_flow(gui->header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->header, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *header_inner = fido_make_box(
        gui->header, FIDO_CONTENT_WIDTH_PX - 2 * PW_HEADER_PAD_X_PX,
        FIDO_HEADER_HEIGHT_PX, 0, 0, PW_HEADER_GAP_PX);
    if (!header_inner) {
        goto fail;
    }
    lv_obj_set_flex_flow(header_inner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header_inner, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    gui->title_label = fido_make_label(
        header_inner, &lv_font_montserrat_10, FIDO_COLOR_TEXT,
        PW_HEADER_TITLE_WIDTH_PX, PW_HEADER_TITLE_LINE_HEIGHT_PX);
    if (!gui->title_label) {
        goto fail;
    }
    lv_label_set_text(gui->title_label, "Security Key");

    gui->status_label = fido_make_label(
        header_inner, &lv_font_montserrat_8, FIDO_COLOR_MUTED,
        PW_HEADER_STATUS_WIDTH_PX, PW_HEADER_STATUS_LINE_HEIGHT_PX);
    if (!gui->status_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->status_label, LV_TEXT_ALIGN_RIGHT, 0);

    gui->content = fido_make_box(gui->container, FIDO_CONTENT_WIDTH_PX,
                                 FIDO_CONTENT_HEIGHT_PX, 0, FIDO_LINE_GAP_PX,
                                 0);
    if (!gui->content) {
        goto fail;
    }
    lv_obj_set_flex_align(gui->content, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (size_t i = 0; i < FIDO_SCREEN_LINE_COUNT; i++) {
        gui->line_labels[i] = fido_make_label(
            gui->content, &lv_font_montserrat_8, FIDO_COLOR_TEXT,
            FIDO_CONTENT_WIDTH_PX, FIDO_SCREEN_LINE_HEIGHT_PX);
        if (!gui->line_labels[i]) {
            goto fail;
        }
        lv_obj_set_style_text_align(gui->line_labels[i],
                                    LV_TEXT_ALIGN_CENTER, 0);
    }

    gui->reset_card = fido_make_box(gui->content,
                                    FIDO_RESET_CARD_WIDTH_PX,
                                    FIDO_RESET_CARD_HEIGHT_PX, 0, 0, 0);
    if (!gui->reset_card) {
        goto fail;
    }
    lv_obj_set_style_bg_opa(gui->reset_card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(gui->reset_card,
                              lv_color_hex(FIDO_COLOR_CARD), 0);
    lv_obj_set_style_border_width(gui->reset_card, PW_CARD_BORDER_PX, 0);
    lv_obj_set_style_border_color(gui->reset_card,
                                  lv_color_hex(FIDO_COLOR_BORDER), 0);
    lv_obj_set_style_radius(gui->reset_card, PW_LIST_ROW_RADIUS_PX, 0);
    lv_obj_set_flex_flow(gui->reset_card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gui->reset_card, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *reset_inner = fido_make_box(
        gui->reset_card,
        FIDO_RESET_CARD_WIDTH_PX - 2 * PW_CARD_PAD_X_PX,
        FIDO_RESET_CARD_HEIGHT_PX - 2 * PW_CARD_BORDER_PX, 0, 0,
        PW_CARD_INNER_GAP_PX);
    if (!reset_inner) {
        goto fail;
    }
    lv_obj_set_flex_flow(reset_inner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(reset_inner, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *reset_accent = fido_make_box(
        reset_inner, PW_CARD_ACCENT_WIDTH_PX, PW_CARD_ACCENT_HEIGHT_PX,
        0, 0, 0);
    if (!reset_accent) {
        goto fail;
    }
    lv_obj_set_style_bg_opa(reset_accent, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(reset_accent,
                              lv_color_hex(FIDO_COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(reset_accent, 0, 0);
    lv_obj_set_style_radius(reset_accent, 1, 0);

    gui->reset_card_label = fido_make_label(
        reset_inner, &lv_font_montserrat_10, FIDO_COLOR_TEXT,
        PW_CARD_LABEL_WIDTH_PX(FIDO_RESET_CARD_WIDTH_PX),
        PW_CARD_LINE_HEIGHT_PX);
    if (!gui->reset_card_label) {
        goto fail;
    }

    gui->reset_warning_label = fido_make_label(
        gui->content, &lv_font_montserrat_8, FIDO_COLOR_TEXT,
        FIDO_CONTENT_WIDTH_PX, FIDO_RESET_WARNING_HEIGHT_PX);
    if (!gui->reset_warning_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->reset_warning_label,
                                LV_TEXT_ALIGN_CENTER, 0);

    gui->reset_hint_label = fido_make_label(
        gui->content, &lv_font_montserrat_8, FIDO_COLOR_TEXT,
        FIDO_CONTENT_WIDTH_PX, FIDO_RESET_HINT_HEIGHT_PX);
    if (!gui->reset_hint_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(gui->reset_hint_label,
                                LV_TEXT_ALIGN_CENTER, 0);
    return gui;

fail:
    if (gui->container) {
        lv_obj_delete(gui->container);
    }
    free(gui);
    return NULL;
}

static void fido_screen_set_lines(fido_screen_t *gui, const char *line0,
                                  const char *line1, const char *line2,
                                  const char *line3)
{
    const char *lines[FIDO_SCREEN_LINE_COUNT] = {line0, line1, line2, line3};
    for (size_t i = 0; i < FIDO_SCREEN_LINE_COUNT; i++) {
        fido_set_hidden(gui->line_labels[i], false);
        lv_label_set_text(gui->line_labels[i], lines[i] ? lines[i] : "");
        fido_set_hidden(gui->line_labels[i],
                        lines[i] == NULL || lines[i][0] == '\0');
    }
}

static void fido_screen_set_reset_visible(fido_screen_t *gui, bool visible)
{
    fido_set_hidden(gui->reset_card, !visible);
    fido_set_hidden(gui->reset_warning_label, !visible);
    fido_set_hidden(gui->reset_hint_label, !visible);
}

static void fido_screen_render_unavailable(fido_screen_t *gui, bool registered)
{
    fido_screen_set_reset_visible(gui, false);
    lv_label_set_text(gui->title_label, "Security Key");
    if (!registered) {
        lv_label_set_text(gui->status_label, "Unsupported");
        fido_screen_set_lines(gui, "State: Unsupported",
                              "Backend: Unavailable", NULL, NULL);
    } else {
        lv_label_set_text(gui->status_label, "Error");
        fido_screen_set_lines(gui, "State: Error", "Backend: Read failed",
                              NULL, NULL);
    }
}

static void fido_screen_format_pin(const fido_ui_status_t *status, char *out,
                                   size_t cap)
{
    if (!status->pin_supported) {
        snprintf(out, cap, "PIN: Off");
    } else if (status->pin_locked) {
        snprintf(out, cap, "PIN: Locked");
    } else if (status->pin_set) {
        snprintf(out, cap, "PIN: Set");
    } else {
        snprintf(out, cap, "PIN: Not set");
    }
}

static void fido_screen_render(fido_screen_t *gui)
{
    if (!gui || !gui->title_label || !gui->status_label) {
        return;
    }

    char line0[64];
    char line1[64];
    char line2[64];
    bool registered = fido_ui_backend_registered();
    bool status_ok = gui->status_ok;

    if (gui->kind == FIDO_SCREEN_RESET) {
        if (gui->reset_state == FIDO_RESET_UNAVAILABLE) {
            fido_screen_render_unavailable(gui, registered);
            return;
        }
        fido_screen_set_lines(gui, NULL, NULL, NULL, NULL);
        fido_screen_set_reset_visible(gui, true);
        lv_label_set_text(gui->title_label, "Security Key");
        switch (gui->reset_state) {
        case FIDO_RESET_CONFIRM:
            lv_label_set_text(gui->status_label, "Confirm");
            lv_label_set_text(gui->reset_card_label, "Reset SSH keys?");
            lv_label_set_text(gui->reset_warning_label,
                              "Erases all SSH keys");
            lv_label_set_text(gui->reset_hint_label,
                              "Enter=Confirm Esc=Cancel");
            break;
        case FIDO_RESET_RUNNING:
            lv_label_set_text(gui->status_label, "Working");
            lv_label_set_text(gui->reset_card_label, "Resetting...");
            lv_label_set_text(gui->reset_warning_label, "");
            lv_label_set_text(gui->reset_hint_label, "");
            break;
        case FIDO_RESET_DONE_OK:
            lv_label_set_text(gui->status_label, "Done");
            lv_label_set_text(gui->reset_card_label, "Credentials reset");
            if (status_ok) {
                snprintf(line2, sizeof(line2), "State: %s",
                         gui->status.enabled ? "Enabled" : "Disabled");
            } else {
                snprintf(line2, sizeof(line2), "State: Error");
            }
            lv_label_set_text(gui->reset_warning_label, line2);
            lv_label_set_text(gui->reset_hint_label, "Esc=Back");
            break;
        case FIDO_RESET_DONE_FAIL:
        default:
            lv_label_set_text(gui->status_label, "Failed");
            lv_label_set_text(gui->reset_card_label, "Reset failed");
            if (status_ok) {
                snprintf(line2, sizeof(line2), "State: %s",
                         gui->status.enabled ? "Enabled" : "Disabled");
            } else {
                snprintf(line2, sizeof(line2), "State: Error");
            }
            lv_label_set_text(gui->reset_warning_label, line2);
            lv_label_set_text(gui->reset_hint_label, "Esc=Back");
            break;
        }
        return;
    }

    if (!status_ok) {
        fido_screen_render_unavailable(gui, registered);
        return;
    }

    fido_screen_set_reset_visible(gui, false);
    lv_label_set_text(gui->title_label, "Security Key");

    switch (gui->kind) {
    case FIDO_SCREEN_STATUS: {
        char mode[48];
        char keys[48];
        char storage_pin[64];
        char pin[24];
        bool ctap2_on = gui->status.ctap2_supported &&
                        gui->status.ctap2_enabled;
        snprintf(line0, sizeof(line0), "State: %s",
                 gui->status.enabled ? "Enabled" : "Disabled");
        snprintf(mode, sizeof(mode), "Mode: U2F/SSH  CTAP2: %s",
                 ctap2_on ? "On" : "Off");
        snprintf(keys, sizeof(keys), "Counter: %lu  Keys: %s",
                 (unsigned long)gui->status.signature_counter,
                 gui->status.keys_non_resident ? "Non-resident" : "Resident");
        fido_screen_format_pin(&gui->status, pin, sizeof(pin));
        if (gui->status.keys_non_resident) {
            snprintf(line2, sizeof(line2), "%s", keys);
        } else {
            snprintf(line2, sizeof(line2), "Counter: %lu  Keys: %lu resident",
                     (unsigned long)gui->status.signature_counter,
                     (unsigned long)gui->status.resident_key_count);
        }
        if (gui->status.initializing) {
            snprintf(storage_pin, sizeof(storage_pin), "Initializing...  %s",
                     pin);
        } else if (gui->status.storage_ok) {
            snprintf(storage_pin, sizeof(storage_pin), "Storage: OK  %s", pin);
        } else {
            snprintf(storage_pin, sizeof(storage_pin), "Storage error  %s",
                     pin);
        }
        lv_label_set_text(gui->status_label,
                          gui->status.enabled ? "Enabled" : "Disabled");
        fido_screen_set_lines(gui, line0, mode, line2, storage_pin);
        break;
    }
    case FIDO_SCREEN_TOGGLE:
        snprintf(line0, sizeof(line0), "State: %s",
                 gui->status.enabled ? "Enabled" : "Disabled");
        snprintf(line1, sizeof(line1), "Enter: %s",
                 gui->status.enabled ? "Disable" : "Enable");
        lv_label_set_text(gui->status_label,
                          gui->status.enabled ? "Enabled" : "Disabled");
        fido_screen_set_lines(gui, line0, line1,
                              gui->toggle_feedback[0] ? gui->toggle_feedback
                                                      : NULL,
                              NULL);
        break;
    case FIDO_SCREEN_PIN: {
        char pin[24];
        if (!fido_ui_pin_settings_available()) {
            fido_screen_render_unavailable(gui, registered);
            return;
        }
        fido_screen_format_pin(&gui->status, pin, sizeof(pin));
        lv_label_set_text(gui->status_label, "PIN");
        fido_screen_set_lines(gui, pin, "Enter PIN on computer", NULL, NULL);
        break;
    }
    default:
        break;
    }
}

static esp_err_t fido_screen_prepare(struct menu_item *self,
                                     fido_screen_kind_t kind)
{
    if (!self) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_active_screen) {
        fido_screen_destroy_active();
    }

    fido_screen_t *gui = fido_screen_create(kind);
    if (!gui) {
        self->user_ctx = NULL;
        return ESP_ERR_NO_MEM;
    }
    gui->owner = self;
    self->user_ctx = gui;
    s_active_screen = gui;

    bool ok = fido_screen_refresh_status(gui);
    if (kind == FIDO_SCREEN_RESET) {
        if (ok) {
            gui->reset_state = FIDO_RESET_CONFIRM;
            gui->reset_timer_active = true;
            gui->reset_last_poll_us = esp_timer_get_time();
            gui->reset_elapsed_ms = 0;
            s_reset_screen = gui;
        } else {
            gui->reset_state = FIDO_RESET_UNAVAILABLE;
            gui->reset_timer_active = false;
            s_reset_screen = NULL;
        }
    }

    fido_screen_render(gui);
    fido_set_hidden(gui->container, false);
    return ESP_OK;
}

static esp_err_t fido_screen_post(struct menu_item *self)
{
    if (!self) {
        return ESP_OK;
    }
    fido_screen_t *gui = (fido_screen_t *)self->user_ctx;
    self->user_ctx = NULL;
    if (!gui) {
        return ESP_OK;
    }
    if (s_reset_screen == gui) {
        s_reset_screen = NULL;
    }
    if (s_active_screen == gui) {
        s_active_screen = NULL;
    }
    if (gui->container) {
        lv_obj_delete(gui->container);
    }
    free(gui);
    return ESP_OK;
}

static void fido_reset_timeout_navigate(fido_screen_t *gui)
{
    if (!gui) {
        return;
    }
    gui->reset_timer_active = false;
    struct menu_item *parent = gui->owner ? gui->owner->parent : NULL;
    if (parent) {
        menu_navigate_to(parent);
    } else {
        menu_return_to_keyboard_mode();
    }
}

static void fido_reset_screen_tick(int64_t now_us)
{
    fido_screen_t *gui = s_reset_screen;
    if (!gui || !gui->reset_timer_active ||
        gui->reset_state != FIDO_RESET_CONFIRM) {
        return;
    }
    if (fido_ui_prompt_is_active()) {
        gui->reset_last_poll_us = now_us;
        return;
    }
    int64_t delta_us = now_us - gui->reset_last_poll_us;
    gui->reset_last_poll_us = now_us;
    if (delta_us > 0) {
        gui->reset_elapsed_ms += (uint32_t)(delta_us / 1000);
    }
    if (gui->reset_elapsed_ms >= FIDO_UI_RESET_CONFIRM_TIMEOUT_MS) {
        /* Timeout cancels without calling the backend and returns to the
         * Security Key submenu. */
        fido_reset_timeout_navigate(gui);
        return;
    }
    /* Keep the regular 5 s menu inactivity timeout from preempting the
     * reset confirmation's own 10 s window. */
    menu_state_touch_activity();
}

static esp_err_t fido_toggle_action(struct menu_item *self)
{
    if (!self || !self->user_ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    fido_screen_t *gui = (fido_screen_t *)self->user_ctx;
    if (gui->kind != FIDO_SCREEN_TOGGLE) {
        return ESP_ERR_INVALID_STATE;
    }
    fido_ui_status_t before = gui->status;
    bool had_status = gui->status_ok;
    if (!fido_screen_refresh_status(gui)) {
        gui->status = before;
        gui->status_ok = had_status;
        snprintf(gui->toggle_feedback, sizeof(gui->toggle_feedback),
                 "Update failed");
        fido_screen_render(gui);
        return ESP_ERR_INVALID_STATE;
    }
    bool target = !gui->status.enabled;
    esp_err_t err = fido_ui_set_enabled(target);
    bool refresh_ok = fido_screen_refresh_status(gui);
    if (err == ESP_OK && refresh_ok && gui->status.enabled == target) {
        snprintf(gui->toggle_feedback, sizeof(gui->toggle_feedback), "%s",
                 target ? "Enabled" : "Disabled");
        fido_screen_render(gui);
        return ESP_OK;
    }
    if (!refresh_ok) {
        gui->status = before;
        gui->status_ok = had_status;
    }
    snprintf(gui->toggle_feedback, sizeof(gui->toggle_feedback),
             "Update failed");
    fido_screen_render(gui);
    return ESP_ERR_INVALID_STATE;
}

static esp_err_t fido_reset_action(struct menu_item *self)
{
    if (!self || !self->user_ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    fido_screen_t *gui = (fido_screen_t *)self->user_ctx;
    if (gui->kind != FIDO_SCREEN_RESET ||
        gui->reset_state != FIDO_RESET_CONFIRM) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!gui->status_ok || !fido_ui_backend_registered()) {
        /* Unavailable/unknown backend: never issue a reset call. */
        fido_screen_render(gui);
        return ESP_ERR_INVALID_STATE;
    }

    /* Guard against a second confirm while the first reset runs or after it
     * completed: only the CONFIRM state reaches the backend call. */
    gui->reset_state = FIDO_RESET_RUNNING;
    gui->reset_timer_active = false;
    fido_screen_render(gui);

    esp_err_t err = fido_ui_reset_credentials();
    bool refresh_ok = fido_screen_refresh_status(gui);
    if (!refresh_ok) {
        gui->status_ok = false;
    }
    gui->reset_state = (err == ESP_OK) ? FIDO_RESET_DONE_OK
                                       : FIDO_RESET_DONE_FAIL;
    fido_screen_render(gui);
    return (err == ESP_OK) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* ------------------------------------------------------------------------- */
/* Modal confirmation prompt (SSH Register / SSH Login).                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    fido_ui_action_t action;
    char app_line[FIDO_UI_APP_LINE_MAX_LEN];
    fido_ui_prompt_cb_t callback;
    void *ctx;
} fido_prompt_pending_t;

/* All flags below are accessed with GCC/C11 __atomic builtins because
 * fido_ui_prompt_request()/fido_ui_prompt_is_active() may run on a backend
 * task or the keyboard task while the GUI task handles events and timers. */
static fido_prompt_pending_t s_pending;
static fido_prompt_pending_t s_active_prompt;
/* Prompt claim: bits 0-1 state (0 idle, 1 preparing, 2 ready/active),
 * bits 2-31 sequence. The sequence tags request/cancel events and cancel
 * targets so stale events cannot cancel a newer prompt, while the preparing
 * state keeps unpopulated pending data invisible to cancellation. */
#define FIDO_PROMPT_CLAIM_IDLE 0u
#define FIDO_PROMPT_CLAIM_PREPARING 1u
#define FIDO_PROMPT_CLAIM_READY 2u
#define FIDO_PROMPT_CLAIM_STATE_MASK 3u
#define FIDO_PROMPT_SEQ_MASK 0x3FFFFFFFu
static uint64_t s_prompt_claim = 0;
static uint32_t s_cancel_target_seq = 0;
static bool s_prompt_active = false;
static bool s_prompt_feedback_active = false;
static bool s_gui_ready = false;
static bool s_handler_registered = false;
static int64_t s_prompt_start_us = 0;
static int64_t s_feedback_start_us = 0;
static fido_ui_prompt_result_t s_prompt_feedback_result =
    FIDO_UI_PROMPT_CANCELLED;
static volatile int s_outcome_state = 0; /* 1 = success, 2 = failed */
static uint32_t s_generation = 0;
static uint32_t s_feedback_generation = 0;

static uint32_t fido_prompt_claim_seq(uint64_t claim)
{
    return (uint32_t)((claim >> 2) & FIDO_PROMPT_SEQ_MASK);
}

static uint32_t fido_prompt_claim_state(uint64_t claim)
{
    return (uint32_t)(claim & FIDO_PROMPT_CLAIM_STATE_MASK);
}

static uint64_t fido_prompt_claim_pack(uint32_t state, uint32_t seq)
{
    return ((uint64_t)(seq & FIDO_PROMPT_SEQ_MASK) << 2) |
           (uint64_t)(state & FIDO_PROMPT_CLAIM_STATE_MASK);
}

static uint64_t fido_prompt_claim_load(void)
{
    return __atomic_load_n(&s_prompt_claim, __ATOMIC_ACQUIRE);
}

static bool fido_prompt_claim_reserved(void)
{
    return fido_prompt_claim_state(fido_prompt_claim_load()) !=
           FIDO_PROMPT_CLAIM_IDLE;
}

static bool fido_prompt_try_reserve(uint32_t *seq_out)
{
    uint64_t old = fido_prompt_claim_load();
    for (;;) {
        if (fido_prompt_claim_state(old) != FIDO_PROMPT_CLAIM_IDLE) {
            return false;
        }
        uint32_t seq = fido_prompt_claim_seq(old) + 1u;
        if (seq == 0u) {
            seq = 1u;
        }
        uint64_t desired =
            fido_prompt_claim_pack(FIDO_PROMPT_CLAIM_PREPARING, seq);
        if (__atomic_compare_exchange_n(&s_prompt_claim, &old, desired, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            *seq_out = seq;
            return true;
        }
    }
}

static void fido_prompt_publish_ready(uint32_t seq)
{
    uint64_t old = fido_prompt_claim_load();
    for (;;) {
        if (fido_prompt_claim_seq(old) != seq ||
            fido_prompt_claim_state(old) != FIDO_PROMPT_CLAIM_PREPARING) {
            return;
        }
        uint64_t desired =
            fido_prompt_claim_pack(FIDO_PROMPT_CLAIM_READY, seq);
        if (__atomic_compare_exchange_n(&s_prompt_claim, &old, desired, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return;
        }
    }
}

static void fido_prompt_release_claim(uint32_t expect_seq)
{
    uint64_t old = fido_prompt_claim_load();
    for (;;) {
        if (fido_prompt_claim_state(old) == FIDO_PROMPT_CLAIM_IDLE) {
            return;
        }
        uint32_t seq = fido_prompt_claim_seq(old);
        if (expect_seq != 0u && seq != expect_seq) {
            return;
        }
        uint64_t desired = fido_prompt_claim_pack(FIDO_PROMPT_CLAIM_IDLE, seq);
        if (__atomic_compare_exchange_n(&s_prompt_claim, &old, desired, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return;
        }
    }
}

static void fido_prompt_set_cancel_target(uint32_t seq)
{
    if (seq != 0u) {
        __atomic_store_n(&s_cancel_target_seq, seq, __ATOMIC_RELEASE);
    }
}

static bool fido_prompt_consume_cancel_target(uint32_t seq)
{
    uint32_t current = __atomic_load_n(&s_cancel_target_seq, __ATOMIC_ACQUIRE);
    if (seq == 0u || current != seq) {
        return false;
    }
    uint32_t expected = seq;
    return __atomic_compare_exchange_n(&s_cancel_target_seq, &expected, 0u,
                                       false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

static lv_obj_t *s_prompt_overlay = NULL;
static lv_obj_t *s_prompt_title_label = NULL;
static lv_obj_t *s_prompt_status_label = NULL;
static lv_obj_t *s_prompt_app_label = NULL;
static lv_obj_t *s_prompt_hint_label = NULL;
static lv_obj_t *s_prompt_feedback_label = NULL;

static void fido_prompt_clear_pointers(void)
{
    s_prompt_overlay = NULL;
    s_prompt_title_label = NULL;
    s_prompt_status_label = NULL;
    s_prompt_app_label = NULL;
    s_prompt_hint_label = NULL;
    s_prompt_feedback_label = NULL;
}

static bool fido_prompt_ensure_overlay(void)
{
    if (s_prompt_overlay) {
        return true;
    }
    lv_obj_t *overlay = lv_obj_create(lv_layer_top());
    if (!overlay) {
        return false;
    }
    lv_obj_set_size(overlay, LCD_WIDTH, LCD_HEIGHT);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_style_bg_color(overlay, lv_color_hex(FIDO_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(overlay, FIDO_PROMPT_CARD_BORDER_PX, 0);
    lv_obj_set_style_border_color(overlay, lv_color_hex(FIDO_COLOR_FOCUS), 0);
    lv_obj_set_style_radius(overlay, 0, 0);
    lv_obj_set_style_pad_all(overlay, FIDO_PROMPT_PAD_PX, 0);
    lv_obj_set_style_pad_row(overlay, 0, 0);
    lv_obj_set_style_pad_column(overlay, 0, 0);
    lv_obj_remove_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flex_flow(overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(overlay, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    lv_obj_t *header = fido_make_box(overlay, FIDO_PROMPT_WIDTH_PX,
                                     FIDO_PROMPT_HEADER_HEIGHT_PX, 0, 0,
                                     PW_HEADER_GAP_PX);
    if (!header) {
        goto fail;
    }
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(FIDO_COLOR_BG), 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header, PW_HEADER_PAD_X_PX, 0);

    lv_obj_t *title = fido_make_label(
        header, &lv_font_montserrat_10, FIDO_COLOR_TEXT,
        PW_HEADER_TITLE_WIDTH_PX, PW_HEADER_TITLE_LINE_HEIGHT_PX);
    if (!title) {
        goto fail;
    }
    lv_obj_t *status = fido_make_label(
        header, &lv_font_montserrat_8, FIDO_COLOR_MUTED,
        PW_HEADER_STATUS_WIDTH_PX, PW_HEADER_STATUS_LINE_HEIGHT_PX);
    if (!status) {
        goto fail;
    }
    lv_obj_set_style_text_align(status, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(status, "Waiting");

    lv_obj_t *content = fido_make_box(overlay, FIDO_PROMPT_WIDTH_PX,
                                      FIDO_PROMPT_CONTENT_HEIGHT_PX, 0,
                                      FIDO_LINE_GAP_PX, 0);
    if (!content) {
        goto fail;
    }
    lv_obj_set_flex_align(content, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *app_label = fido_make_label(
        content, &lv_font_montserrat_10, FIDO_COLOR_TEXT,
        FIDO_PROMPT_WIDTH_PX, FIDO_PROMPT_APP_HEIGHT_PX);
    if (!app_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(app_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *hint_label = fido_make_label(
        content, &lv_font_montserrat_8, FIDO_COLOR_TEXT,
        FIDO_PROMPT_WIDTH_PX, FIDO_PROMPT_HINT_HEIGHT_PX);
    if (!hint_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(hint_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *feedback_label = fido_make_label(
        content, &lv_font_montserrat_8, FIDO_COLOR_ACCENT,
        FIDO_PROMPT_WIDTH_PX, FIDO_PROMPT_FEEDBACK_HEIGHT_PX);
    if (!feedback_label) {
        goto fail;
    }
    lv_obj_set_style_text_align(feedback_label, LV_TEXT_ALIGN_CENTER, 0);

    s_prompt_overlay = overlay;
    s_prompt_title_label = title;
    s_prompt_status_label = status;
    s_prompt_app_label = app_label;
    s_prompt_hint_label = hint_label;
    s_prompt_feedback_label = feedback_label;
    return true;

fail:
    lv_obj_delete(overlay);
    fido_prompt_clear_pointers();
    return false;
}

static void fido_prompt_render_labels(const char *title, const char *status,
                                      const char *app, const char *hint,
                                      const char *feedback)
{
    if (s_prompt_title_label) {
        lv_label_set_text(s_prompt_title_label, title ? title : "");
    }
    if (s_prompt_status_label) {
        lv_label_set_text(s_prompt_status_label, status ? status : "");
    }
    if (s_prompt_app_label) {
        lv_label_set_text(s_prompt_app_label, app ? app : "");
    }
    if (s_prompt_hint_label) {
        lv_label_set_text(s_prompt_hint_label, hint ? hint : "");
    }
    if (s_prompt_feedback_label) {
        lv_label_set_text(s_prompt_feedback_label, feedback ? feedback : "");
    }
    if (s_prompt_overlay) {
        lv_obj_invalidate(s_prompt_overlay);
    }
}

static void fido_prompt_hide_feedback(void)
{
    __atomic_store_n(&s_prompt_feedback_active, false, __ATOMIC_RELEASE);
    if (s_prompt_overlay) {
        lv_obj_add_flag(s_prompt_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

void fido_ui_prompt_dismiss_feedback(void)
{
    if (!__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&s_prompt_feedback_active, __ATOMIC_ACQUIRE)) {
        fido_prompt_hide_feedback();
    }
}

bool fido_ui_prompt_dismiss_feedback_pending(void)
{
    return !__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&s_prompt_feedback_active, __ATOMIC_ACQUIRE);
}

bool fido_ui_prompt_is_active(void)
{
    return __atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE);
}

static void fido_prompt_apply_outcome(void)
{
    int outcome = __atomic_exchange_n(&s_outcome_state, 0, __ATOMIC_ACQ_REL);
    if (outcome == 0 ||
        !__atomic_load_n(&s_prompt_feedback_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE) ||
        s_prompt_feedback_result != FIDO_UI_PROMPT_CONFIRMED ||
        !s_prompt_feedback_label) {
        return;
    }
    lv_label_set_text(s_prompt_feedback_label,
                      outcome == 1 ? "Success" : "Failed");
    if (s_prompt_overlay) {
        lv_obj_invalidate(s_prompt_overlay);
    }
    s_feedback_start_us = esp_timer_get_time();
}

static void fido_prompt_finish(fido_ui_prompt_result_t result)
{
    if (!__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint32_t seq = fido_prompt_claim_seq(fido_prompt_claim_load());

    /* Take ownership of the active request and clear all shared pending
     * state while the claim still excludes new requests. Release the claim
     * before the callback so a reentrant request can reserve a fresh slot
     * without its pending state being wiped here. */
    fido_prompt_pending_t req = s_active_prompt;
    memset(&s_active_prompt, 0, sizeof(s_active_prompt));
    memset(&s_pending, 0, sizeof(s_pending));
    __atomic_store_n(&s_prompt_active, false, __ATOMIC_RELEASE);
    fido_prompt_release_claim(seq);
    if (seq != 0u) {
        (void)fido_prompt_consume_cancel_target(seq);
    }
    __atomic_store_n(&s_outcome_state, 0, __ATOMIC_RELEASE);
    s_prompt_start_us = 0;

    __atomic_store_n(&s_prompt_feedback_active, true, __ATOMIC_RELEASE);
    s_prompt_feedback_result = result;
    s_feedback_start_us = esp_timer_get_time();
    s_feedback_generation = ++s_generation;

    fido_prompt_render_labels(fido_action_title(req.action),
                              fido_result_header(result),
                              req.app_line, "",
                              fido_result_text(result));

    /* Restore the normal 5 s menu timeout and typing gate immediately; the
     * brief result banner is visual-only and dismissed on the next input or
     * after FIDO_UI_PROMPT_FEEDBACK_MS. */
    menu_state_resume_timeout();

    if (req.callback) {
        req.callback(req.action, result, req.ctx);
    }
    if (!__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&s_prompt_feedback_active, __ATOMIC_ACQUIRE) &&
        s_feedback_generation == s_generation &&
        s_prompt_feedback_result == FIDO_UI_PROMPT_CONFIRMED) {
        fido_prompt_apply_outcome();
    }
    /* Do not touch s_pending here: a reentrant request in the callback may
     * already own it and have a new prompt event queued. */
}

static void fido_prompt_cancel_in_gui(uint32_t seq)
{
    if (seq == 0u) {
        return;
    }
    uint64_t claim = fido_prompt_claim_load();
    if (fido_prompt_claim_seq(claim) != seq ||
        fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_IDLE) {
        /* Stale cancel (older prompt generation or already finished). */
        return;
    }
    if (fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_PREPARING) {
        /* Pending payload is not published yet: remember the target; the
         * request will publish and its show/poll path applies cancellation
         * without dropping the callback. */
        fido_prompt_set_cancel_target(seq);
        return;
    }
    if (__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        fido_prompt_finish(FIDO_UI_PROMPT_CANCELLED);
        if (!__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE) &&
            !fido_prompt_claim_reserved()) {
            /* Host cancel/reset must dismiss the modal immediately instead
             * of leaving the "Cancelled" feedback banner behind. */
            __atomic_store_n(&s_prompt_feedback_active, false,
                             __ATOMIC_RELEASE);
            __atomic_store_n(&s_outcome_state, 0, __ATOMIC_RELEASE);
            fido_prompt_hide_feedback();
        }
        return;
    }
    /* READY claim, not active yet: request event queued. Payload is fully
     * published by the producer before READY becomes visible. */
    fido_prompt_pending_t req = s_pending;
    memset(&s_pending, 0, sizeof(s_pending));
    (void)fido_prompt_consume_cancel_target(seq);
    fido_prompt_release_claim(seq);
    if (req.callback) {
        req.callback(req.action, FIDO_UI_PROMPT_CANCELLED, req.ctx);
    }
}

static void fido_prompt_show_pending(uint32_t seq)
{
    uint64_t claim = fido_prompt_claim_load();
    if (seq == 0u || fido_prompt_claim_seq(claim) != seq ||
        fido_prompt_claim_state(claim) != FIDO_PROMPT_CLAIM_READY) {
        /* Stale request event from an older/released prompt. */
        return;
    }

    /* Snapshot and clear the queued request before any rejection or show
     * path. The READY claim stays held until pending is zeroed, so a
     * concurrent request cannot be overwritten by this handler. */
    fido_prompt_pending_t req = s_pending;
    memset(&s_pending, 0, sizeof(s_pending));

    if (fido_prompt_consume_cancel_target(seq)) {
        fido_prompt_release_claim(seq);
        if (req.callback) {
            req.callback(req.action, FIDO_UI_PROMPT_CANCELLED, req.ctx);
        }
        return;
    }

    if (!__atomic_load_n(&s_gui_ready, __ATOMIC_ACQUIRE) ||
        keyboard_gui_passwords_is_typing()) {
        /* Single input owner: never interleave password typing with a FIDO
         * prompt. Reject the queued request with Busy. */
        fido_prompt_release_claim(seq);
        if (req.callback) {
            req.callback(req.action, FIDO_UI_PROMPT_BUSY, req.ctx);
        }
        return;
    }

    if (!fido_prompt_ensure_overlay()) {
        fido_prompt_release_claim(seq);
        if (req.callback) {
            req.callback(req.action, FIDO_UI_PROMPT_ERROR, req.ctx);
        }
        return;
    }

    /* Prompt preparation: release held keyboard keys/send a zero report,
     * cancel any menu Enter-feedback pulse, suspend the 5 s menu inactivity
     * timeout, then show the modal and start its own 30 s timer. */
    keyboard_gui_release_held_keys();
    menu_enter_feedback_cancel();
    menu_state_suspend_timeout();

    s_active_prompt = req;
    __atomic_store_n(&s_prompt_active, true, __ATOMIC_RELEASE);
    __atomic_store_n(&s_prompt_feedback_active, false, __ATOMIC_RELEASE);
    s_prompt_feedback_result = FIDO_UI_PROMPT_CANCELLED;
    s_prompt_start_us = esp_timer_get_time();
    s_feedback_start_us = 0;
    __atomic_store_n(&s_outcome_state, 0, __ATOMIC_RELEASE);
    ++s_generation;

    fido_prompt_render_labels(fido_action_title(req.action), "Waiting",
                              req.app_line, "Enter=OK Esc=Cancel", "");
    fido_set_hidden(s_prompt_overlay, false);
}

static void fido_prompt_request_event_handler(void *arg, esp_event_base_t base,
                                              int32_t id, void *event_data)
{
    (void)arg;
    if (base == FIDO_UI_EVENTS && id == FIDO_UI_EVENT_PROMPT_REQUEST &&
        event_data != NULL) {
        uint32_t seq = 0u;
        memcpy(&seq, event_data, sizeof(seq));
        fido_prompt_show_pending(seq);
    }
}

static void fido_prompt_cancel_event_handler(void *arg, esp_event_base_t base,
                                             int32_t id, void *event_data)
{
    (void)arg;
    if (base != FIDO_UI_EVENTS || id != FIDO_UI_EVENT_PROMPT_CANCEL) {
        return;
    }
    uint32_t seq = 0u;
    if (event_data != NULL) {
        memcpy(&seq, event_data, sizeof(seq));
    } else {
        seq = __atomic_load_n(&s_cancel_target_seq, __ATOMIC_ACQUIRE);
    }
    if (seq == 0u) {
        return;
    }
    uint64_t claim = fido_prompt_claim_load();
    if (fido_prompt_claim_seq(claim) != seq ||
        fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_IDLE) {
        return;
    }
    fido_prompt_set_cancel_target(seq);
    fido_prompt_cancel_in_gui(seq);
}

esp_err_t fido_ui_prompt_cancel(void)
{
    uint64_t claim = fido_prompt_claim_load();
    if (fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_IDLE &&
        !__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t seq = fido_prompt_claim_seq(claim);
    if (fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_IDLE ||
        seq == 0u) {
        return ESP_ERR_INVALID_STATE;
    }
    fido_prompt_set_cancel_target(seq);
    esp_err_t err = drv_loop_post_event(FIDO_UI_EVENTS,
                                        FIDO_UI_EVENT_PROMPT_CANCEL, &seq,
                                        sizeof(seq), 0);
    if (err != ESP_OK) {
        /* Keep the tagged cancel target: fido_ui_poll() in the GUI context
         * applies it to the matching prompt on the next poll. */
        ESP_LOGW(TAG, "Failed to post FIDO prompt cancel event: %s",
                 esp_err_to_name(err));
    }
    return ESP_OK;
}

#ifdef FIDO_UI_TEST_HOOKS
void fido_ui_test_prompt_reserved_hook(uint32_t seq);
#endif

esp_err_t fido_ui_prompt_request(fido_ui_action_t action,
                                 const uint8_t app_hash[FIDO_UI_APP_HASH_SIZE],
                                 fido_ui_prompt_cb_t callback, void *ctx)
{
    if ((action != FIDO_UI_ACTION_REGISTER &&
         action != FIDO_UI_ACTION_LOGIN &&
         action != FIDO_UI_ACTION_CTAP2_REGISTER &&
         action != FIDO_UI_ACTION_CTAP2_LOGIN &&
         action != FIDO_UI_ACTION_CTAP2_RESET) ||
        !app_hash || !callback) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!__atomic_load_n(&s_gui_ready, __ATOMIC_ACQUIRE) ||
        !fido_ui_backend_registered()) {
        return ESP_ERR_INVALID_STATE;
    }
    fido_ui_status_t status;
    if (fido_ui_get_status(&status) != ESP_OK || !status.available) {
        return ESP_ERR_INVALID_STATE;
    }
    /* authenticatorReset has no PIN/UV protection and remains available
     * while the logical FIDO policy is disabled or storage failed so a host
     * can recover the device. */
    if (!status.enabled && action != FIDO_UI_ACTION_CTAP2_RESET) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t seq = 0u;
    if (!fido_prompt_try_reserve(&seq)) {
        return ESP_ERR_INVALID_STATE;
    }

#ifdef FIDO_UI_TEST_HOOKS
    fido_ui_test_prompt_reserved_hook(seq);
#endif

    /* Populate the full payload while the claim is PREPARING, then publish
     * READY before posting the request event. Cancellation can never observe
     * a reserved-but-unpopulated pending payload. */
    s_pending.action = action;
    s_pending.callback = callback;
    s_pending.ctx = ctx;
    fido_ui_format_app_identity(app_hash, s_pending.app_line);
    fido_prompt_publish_ready(seq);

    uint32_t token = seq;
    esp_err_t ret = drv_loop_post_event(FIDO_UI_EVENTS,
                                        FIDO_UI_EVENT_PROMPT_REQUEST, &token,
                                        sizeof(token), 0);
    if (ret != ESP_OK) {
        uint64_t claim = fido_prompt_claim_load();
        if (fido_prompt_claim_seq(claim) == seq &&
            fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_READY) {
            memset(&s_pending, 0, sizeof(s_pending));
            (void)fido_prompt_consume_cancel_target(seq);
            fido_prompt_release_claim(seq);
        }
        return ret;
    }
    return ESP_OK;
}

bool fido_ui_prompt_handle_input(input_event_e event, char ch)
{
    (void)ch;
    if (!__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        return false;
    }
    if (event == INPUT_EVENT_ENTER) {
        fido_prompt_finish(FIDO_UI_PROMPT_CONFIRMED);
        return true;
    }
    if (event == INPUT_EVENT_ESC || event == INPUT_EVENT_BACKSPACE) {
        fido_prompt_finish(FIDO_UI_PROMPT_CANCELLED);
        return true;
    }
    /* Encoder, arrows, Tab and printable keycodes are ignored while modal. */
    return true;
}

void fido_ui_prompt_report_outcome(bool success)
{
    __atomic_store_n(&s_outcome_state, success ? 1 : 2, __ATOMIC_RELEASE);
}

void fido_ui_poll(void)
{
    int64_t now_us = esp_timer_get_time();

    uint32_t cancel_target =
        __atomic_load_n(&s_cancel_target_seq, __ATOMIC_ACQUIRE);
    if (cancel_target != 0u) {
        uint64_t claim = fido_prompt_claim_load();
        if (fido_prompt_claim_state(claim) != FIDO_PROMPT_CLAIM_IDLE &&
            fido_prompt_claim_seq(claim) == cancel_target) {
            fido_prompt_cancel_in_gui(cancel_target);
        } else if (fido_prompt_claim_state(claim) == FIDO_PROMPT_CLAIM_IDLE ||
                   fido_prompt_claim_seq(claim) != cancel_target) {
            uint32_t expected = cancel_target;
            (void)__atomic_compare_exchange_n(
                &s_cancel_target_seq, &expected, 0u, false,
                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        }
    }

    if (__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        int64_t elapsed_us = now_us - s_prompt_start_us;
        int64_t elapsed_ms = elapsed_us > 0 ? elapsed_us / 1000 : 0;
        if (elapsed_ms >= (int64_t)FIDO_UI_PROMPT_TIMEOUT_MS) {
            fido_prompt_finish(FIDO_UI_PROMPT_TIMED_OUT);
        }
    }

    fido_prompt_apply_outcome();

    if (__atomic_load_n(&s_prompt_feedback_active, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        int64_t elapsed_us = now_us - s_feedback_start_us;
        int64_t elapsed_ms = elapsed_us > 0 ? elapsed_us / 1000 : 0;
        if (elapsed_ms >= (int64_t)FIDO_UI_PROMPT_FEEDBACK_MS) {
            fido_prompt_hide_feedback();
        }
    }

    fido_reset_screen_tick(now_us);
}

esp_err_t keyboard_gui_fido_init(void)
{
    if (!s_handler_registered) {
        esp_err_t err = drv_loop_register_handler(
            FIDO_UI_EVENTS, FIDO_UI_EVENT_PROMPT_REQUEST,
            fido_prompt_request_event_handler, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register FIDO prompt handler: %s",
                     esp_err_to_name(err));
            return err;
        }
        err = drv_loop_register_handler(
            FIDO_UI_EVENTS, FIDO_UI_EVENT_PROMPT_CANCEL,
            fido_prompt_cancel_event_handler, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register FIDO prompt cancel handler: %s",
                     esp_err_to_name(err));
            return err;
        }
        s_handler_registered = true;
    }
    __atomic_store_n(&s_gui_ready, true, __ATOMIC_RELEASE);
    return ESP_OK;
}

static void fido_prompt_snapshot_reset_request(fido_prompt_pending_t *req,
                                               bool *have_req)
{
    uint64_t claim = fido_prompt_claim_load();
    if (fido_prompt_claim_state(claim) != FIDO_PROMPT_CLAIM_READY) {
        memset(req, 0, sizeof(*req));
        *have_req = false;
    } else if (__atomic_load_n(&s_prompt_active, __ATOMIC_ACQUIRE)) {
        *req = s_active_prompt;
        *have_req = true;
    } else {
        *req = s_pending;
        *have_req = true;
    }
}

/*
 * GUI/init/test-teardown reset only.
 *
 * This snapshots active/pending prompt state WITHOUT holding or taking the
 * prompt reservation. It is only safe when called from the GUI/idle context
 * during initialization, re-initialization or test teardown, when no
 * backend/keyboard task can concurrently call fido_ui_prompt_request().
 * Never call it concurrently with a request producer: a racing reservation or
 * pending payload could be lost or the reservation could be released twice.
 * If this ever becomes a production re-init path, serialize the reset onto
 * the GUI loop or acquire the prompt reservation first.
 */
void keyboard_gui_fido_reset(void)
{
    fido_prompt_pending_t req;
    bool have_req = false;
    fido_prompt_snapshot_reset_request(&req, &have_req);

    memset(&s_active_prompt, 0, sizeof(s_active_prompt));
    memset(&s_pending, 0, sizeof(s_pending));
    __atomic_store_n(&s_cancel_target_seq, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_prompt_active, false, __ATOMIC_RELEASE);
    fido_prompt_release_claim(0u);
    __atomic_store_n(&s_prompt_feedback_active, false, __ATOMIC_RELEASE);
    __atomic_store_n(&s_outcome_state, 0, __ATOMIC_RELEASE);
    s_prompt_start_us = 0;
    s_feedback_start_us = 0;
    s_reset_screen = NULL;

    if (s_prompt_overlay) {
        lv_obj_delete(s_prompt_overlay);
    }
    fido_prompt_clear_pointers();
    fido_screen_destroy_active();
    s_reset_screen = NULL;

    /* Deliver a defined terminal result exactly once for any queued or
     * active request that this reset cancels. State is fully cleared and UI
     * deleted first so a callback may safely enqueue a fresh request. */
    if (have_req && req.callback) {
        req.callback(req.action, FIDO_UI_PROMPT_CANCELLED, req.ctx);
    }
    /* Registration/ready state stays intact so callers can reset only UI
     * state (used by host tests and re-initialization). */
}

/* ------------------------------------------------------------------------- */
/* Menu item callbacks.                                                      */
/* ------------------------------------------------------------------------- */

esp_err_t keyboard_gui_fido_prepare_status(struct menu_item *self)
{
    return fido_screen_prepare(self, FIDO_SCREEN_STATUS);
}

esp_err_t keyboard_gui_fido_post_status(struct menu_item *self)
{
    return fido_screen_post(self);
}

esp_err_t keyboard_gui_fido_prepare_toggle(struct menu_item *self)
{
    return fido_screen_prepare(self, FIDO_SCREEN_TOGGLE);
}

esp_err_t keyboard_gui_fido_post_toggle(struct menu_item *self)
{
    return fido_screen_post(self);
}

esp_err_t keyboard_gui_fido_toggle_action(void *user_ctx)
{
    if (!user_ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    fido_screen_t *gui = (fido_screen_t *)user_ctx;
    if (!gui->owner) {
        return ESP_ERR_INVALID_STATE;
    }
    return fido_toggle_action(gui->owner);
}

esp_err_t keyboard_gui_fido_prepare_reset(struct menu_item *self)
{
    return fido_screen_prepare(self, FIDO_SCREEN_RESET);
}

esp_err_t keyboard_gui_fido_post_reset(struct menu_item *self)
{
    return fido_screen_post(self);
}

esp_err_t keyboard_gui_fido_reset_action(void *user_ctx)
{
    if (!user_ctx) {
        return ESP_ERR_INVALID_ARG;
    }
    fido_screen_t *gui = (fido_screen_t *)user_ctx;
    if (!gui->owner) {
        return ESP_ERR_INVALID_STATE;
    }
    return fido_reset_action(gui->owner);
}

esp_err_t keyboard_gui_fido_prepare_pin(struct menu_item *self)
{
    return fido_screen_prepare(self, FIDO_SCREEN_PIN);
}

esp_err_t keyboard_gui_fido_post_pin(struct menu_item *self)
{
    return fido_screen_post(self);
}
