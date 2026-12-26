/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Secure on-device password manager LCD menu screens.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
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
#define PW_BODY_BUF_SIZE      512u

_Static_assert(PW_LIST_REQUIRED_HEIGHT(PW_LIST_VISIBLE_ITEMS) <= LCD_HEIGHT,
               "Password list rows/title/footer must fit the LCD height");
_Static_assert(PW_CHOOSE_BODY_LINES <= PW_CHOOSE_BODY_MAX_LINES,
               "Add Password setup lines/title/padding must fit the LCD height");

typedef enum {
    PW_GUI_ADD = 0,
    PW_GUI_LIST,
    PW_GUI_INPUT,
    PW_GUI_PICKER,
    PW_GUI_DELETE
} password_gui_mode_t;

typedef enum {
    ADD_STATE_SETUP_LOCAL = 0,
    ADD_STATE_SETUP_CONFIRM,
    ADD_STATE_UNLOCK,
    ADD_STATE_NAME,
    ADD_STATE_CHOOSE,
    ADD_STATE_MANUAL_PASSWORD,
    ADD_STATE_DONE
} add_state_t;

typedef enum {
    LIST_STATE_ENTRIES = 0
} list_state_t;

typedef enum {
    INPUT_STATE_ID = 0,
    INPUT_STATE_LOCAL,
    INPUT_STATE_TYPING,
    INPUT_STATE_DONE,
    INPUT_STATE_FAILED
} input_state_t;

typedef enum {
    DELETE_STATE_UNLOCK = 0,
    DELETE_STATE_ID,
    DELETE_STATE_CONFIRM,
    DELETE_STATE_DONE
} delete_state_t;

typedef enum {
    PICKER_STATE_LIST = 0,
    PICKER_STATE_LOCAL,
    PICKER_STATE_TYPING,
    PICKER_STATE_DONE,
    PICKER_STATE_FAILED
} picker_state_t;

typedef struct {
    password_gui_mode_t mode;
    int state;

    lv_obj_t *container;
    lv_obj_t *title_label;
    lv_obj_t *body_label;

    char input[PM_PASSWORD_MAX_LEN + 1];
    size_t input_len;

    char pending_local[PM_LOCAL_MAX_LEN + 1];
    size_t pending_local_len;

    char name[PM_NAME_MAX_LEN + 1];
    size_t name_len;

    pm_setup_state_t setup;
    uint8_t id;

    pm_entry_t *entries;
    size_t entry_count;
    size_t scroll_offset;
    pm_picker_state_t picker;

    char status[PW_STATUS_BUF_SIZE];
} password_gui_t;

static void password_gui_render(password_gui_t *gui);
static void password_gui_load_list(password_gui_t *gui);
static void password_gui_load_picker(password_gui_t *gui);
static password_gui_t *s_active_input_gui = NULL;

static void password_gui_appendf(char *buf, size_t cap, size_t *len, const char *fmt, ...)
{
    if (*len >= cap) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(buf + *len, cap - *len, fmt, args);
    va_end(args);
    if (written <= 0) {
        return;
    }
    size_t available = cap - *len;
    if ((size_t)written >= available) {
        *len = cap - 1u;
    } else {
        *len += (size_t)written;
    }
}

static void password_gui_masked_input(char *out, size_t cap, const password_gui_t *gui)
{
    if (!out || cap == 0) {
        return;
    }
    size_t n = gui->input_len;
    if (n > PM_PASSWORD_MAX_LEN) {
        n = PM_PASSWORD_MAX_LEN;
    }
    if (n > cap - 1u) {
        n = cap - 1u;
    }
    memset(out, '*', n);
    out[n] = '\0';
}

static void password_gui_wipe_entry_names(password_gui_t *gui)
{
    if (!gui) {
        return;
    }
    if (gui->entries) {
        pm_secure_zero(gui->entries, PM_ID_MAX * sizeof(pm_entry_t));
    }
    gui->entry_count = 0;
    gui->scroll_offset = 0;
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
    pm_secure_zero(gui->name, sizeof(gui->name));
    gui->name_len = 0;
    password_gui_wipe_entry_names(gui);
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
        msg = "ID not found";
        break;
    case PM_ERR_FULL:
        msg = "Vault full (99 IDs)";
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
    gui->id = 0;
    pm_setup_reset(&gui->setup);

    switch (gui->mode) {
    case PW_GUI_ADD: {
        bool initialized = false;
        pm_status_t st = password_manager_vault_probe(&initialized);
        if (st == PM_OK) {
            gui->state = initialized ? ADD_STATE_UNLOCK : ADD_STATE_SETUP_LOCAL;
        } else {
            gui->state = ADD_STATE_UNLOCK;
            password_gui_set_error(gui, st);
        }
        break;
    }
    case PW_GUI_LIST:
        gui->state = LIST_STATE_ENTRIES;
        break;
    case PW_GUI_INPUT:
        gui->state = INPUT_STATE_ID;
        break;
    case PW_GUI_PICKER:
        gui->state = PICKER_STATE_LIST;
        pm_picker_init(&gui->picker, 0, PW_LIST_VISIBLE_ITEMS);
        break;
    case PW_GUI_DELETE:
        gui->state = DELETE_STATE_UNLOCK;
        break;
    default:
        gui->state = 0;
        break;
    }
}

static password_gui_t *password_gui_create(void)
{
    password_gui_t *gui = calloc(1, sizeof(password_gui_t));
    if (!gui) {
        ESP_LOGE(TAG, "Failed to allocate password GUI context");
        return NULL;
    }

    gui->container = lv_obj_create(lv_screen_active());
    lv_obj_set_size(gui->container, LCD_WIDTH, LCD_HEIGHT);
    lv_obj_set_pos(gui->container, 0, 0);
    lv_obj_set_style_bg_color(gui->container, lv_color_black(), 0);
    lv_obj_set_style_border_width(gui->container, 0, 0);
    lv_obj_set_style_pad_all(gui->container, PW_LIST_CONTAINER_PAD_PX, 0);
    lv_obj_set_style_pad_row(gui->container, 0, 0);
    lv_obj_set_style_pad_column(gui->container, 0, 0);
    lv_obj_clear_flag(gui->container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(gui->container, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flex_flow(gui->container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(gui->container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    gui->title_label = lv_label_create(gui->container);
    lv_obj_set_style_text_color(gui->title_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(gui->title_label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_line_space(gui->title_label, 0, 0);
    lv_label_set_text(gui->title_label, "");

    gui->body_label = lv_label_create(gui->container);
    lv_obj_set_style_text_color(gui->body_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(gui->body_label, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_line_space(gui->body_label, 0, 0);
    lv_obj_set_width(gui->body_label, LCD_WIDTH - 2 * PW_LIST_CONTAINER_PAD_PX);
    lv_label_set_long_mode(gui->body_label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(gui->body_label, "");

    return gui;
}

static void password_gui_render(password_gui_t *gui)
{
    if (!gui || !gui->title_label || !gui->body_label) {
        return;
    }

    char body[PW_BODY_BUF_SIZE];
    size_t len = 0;
    body[0] = '\0';
    const char *title = "Passwords";
    bool show_lockout = false;
    bool status_in_body = false;
    char masked[PM_PASSWORD_MAX_LEN + 1];

    switch (gui->mode) {
    case PW_GUI_ADD:
        title = "Add Password";
        switch (gui->state) {
        case ADD_STATE_SETUP_LOCAL:
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "Set local password (8-64)\n> %s", masked);
            break;
        case ADD_STATE_SETUP_CONFIRM:
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "Confirm local password\n> %s", masked);
            break;
        case ADD_STATE_UNLOCK:
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "Enter local password\n> %s", masked);
            show_lockout = true;
            break;
        case ADD_STATE_NAME:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Name (1-15 printable)\n> %s", gui->input);
            break;
        case ADD_STATE_CHOOSE:
            status_in_body = true;
            if (gui->setup.manual_mode) {
                password_gui_appendf(body, sizeof(body), &len,
                                     "Mode: Manual (L/R)\n"
                                     "> Continue: Manual\n%s",
                                     gui->status[0] != '\0'
                                         ? gui->status
                                         : "Enter: continue to manual");
            } else {
                char focus[PM_SETUP_CHECKBOX_COUNT];
                char mark[PM_SETUP_CHECKBOX_COUNT];
                for (size_t i = 0; i < PM_SETUP_CHECKBOX_COUNT; i++) {
                    uint8_t bit = (uint8_t)(1u << i);
                    focus[i] = gui->setup.focus == i ? '>' : ' ';
                    mark[i] = (gui->setup.enabled_mask & bit) != 0u ? 'x' : ' ';
                }
                password_gui_appendf(body, sizeof(body), &len,
                                     "%c [%c] Uppercase (A-Z) %c [%c] Lowercase (a-z)\n"
                                     "%c [%c] Digits (0-9)    %c [%c] Symbols (!@#$...)\n"
                                     "%c Continue: Generate  L/R: Manual\n%s",
                                     focus[0], mark[0], focus[1], mark[1],
                                     focus[2], mark[2], focus[3], mark[3],
                                     gui->setup.focus == PM_SETUP_FOCUS_CONTINUE
                                         ? '>'
                                         : ' ',
                                     gui->status[0] != '\0'
                                         ? gui->status
                                         : "Up/Dn: focus Enter: toggle/go");
            }
            break;
        case ADD_STATE_MANUAL_PASSWORD:
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "Password (8-64, no spaces)\n> %s", masked);
            break;
        case ADD_STATE_DONE:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Saved ID %02u\nName: %s\nEnter: new  Esc: exit",
                                 (unsigned)gui->id, gui->name);
            break;
        default:
            break;
        }
        break;

    case PW_GUI_LIST:
        title = "List Passwords";
        switch (gui->state) {
        case LIST_STATE_ENTRIES:
            if (gui->entry_count == 0) {
                password_gui_appendf(body, sizeof(body), &len, "No saved passwords");
            } else {
                size_t start = gui->scroll_offset;
                if (start >= gui->entry_count) {
                    start = gui->entry_count - 1u;
                }
                size_t visible = gui->entry_count - start;
                if (visible > PW_LIST_VISIBLE_ITEMS) {
                    visible = PW_LIST_VISIBLE_ITEMS;
                }
                for (size_t i = 0; i < visible; i++) {
                    const pm_entry_t *entry = &gui->entries[start + i];
                    password_gui_appendf(body, sizeof(body), &len, "%s%02u %s",
                                         i == 0 ? "" : "\n",
                                         (unsigned)entry->id, entry->name);
                }
                password_gui_appendf(body, sizeof(body), &len,
                                     "\n%u-%u of %u  Up/Down",
                                     (unsigned)(start + 1u),
                                     (unsigned)(start + visible),
                                     (unsigned)gui->entry_count);
            }
            break;
        default:
            break;
        }
        break;

    case PW_GUI_INPUT:
        title = "Input Password";
        switch (gui->state) {
        case INPUT_STATE_ID:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Password ID (1-99)\n> %s", gui->input);
            break;
        case INPUT_STATE_LOCAL:
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "ID %02u local password\n> %s",
                                 (unsigned)gui->id, masked);
            show_lockout = true;
            break;
        case INPUT_STATE_TYPING:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Typing ID %02u to host...\nPlease wait",
                                 (unsigned)gui->id);
            break;
        case INPUT_STATE_DONE:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Typed ID %02u to host\nEnter: new  Esc: exit",
                                 (unsigned)gui->id);
            break;
        case INPUT_STATE_FAILED:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Typing ID %02u failed\nEnter: new  Esc: exit",
                                 (unsigned)gui->id);
            break;
        default:
            break;
        }
        break;

    case PW_GUI_PICKER:
        switch (gui->state) {
        case PICKER_STATE_LIST:
            title = "Select password ID";
            if (gui->entry_count == 0) {
                password_gui_appendf(body, sizeof(body), &len,
                                     "No saved passwords\nEsc: exit");
            } else {
                size_t start = pm_picker_visible_start(&gui->picker);
                size_t visible = pm_picker_visible_count(&gui->picker);
                for (size_t i = 0; i < visible; i++) {
                    size_t index = start + i;
                    const pm_entry_t *entry = &gui->entries[index];
                    password_gui_appendf(body, sizeof(body), &len,
                                         "%s%c ID %02u  %s",
                                         i == 0 ? "" : "\n",
                                         index == gui->picker.selected ? '>' : ' ',
                                         (unsigned)entry->id, entry->name);
                }
                if (gui->entry_count > visible) {
                    password_gui_appendf(body, sizeof(body), &len,
                                         "\n%u-%u of %u  Up/Dn",
                                         (unsigned)(start + 1u),
                                         (unsigned)(start + visible),
                                         (unsigned)gui->entry_count);
                } else {
                    password_gui_appendf(body, sizeof(body), &len,
                                         "\n%u of %u  Up/Dn",
                                         (unsigned)(gui->picker.selected + 1u),
                                         (unsigned)gui->entry_count);
                }
            }
            break;
        case PICKER_STATE_LOCAL:
            title = "Input Password";
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "ID %02u local password\n> %s",
                                 (unsigned)gui->id, masked);
            show_lockout = true;
            break;
        case PICKER_STATE_TYPING:
            title = "Input Password";
            password_gui_appendf(body, sizeof(body), &len,
                                 "Typing ID %02u to host...\nPlease wait",
                                 (unsigned)gui->id);
            break;
        case PICKER_STATE_DONE:
            title = "Input Password";
            password_gui_appendf(body, sizeof(body), &len,
                                 "Typed ID %02u to host\nEnter: new  Esc: exit",
                                 (unsigned)gui->id);
            break;
        case PICKER_STATE_FAILED:
            title = "Input Password";
            password_gui_appendf(body, sizeof(body), &len,
                                 "Typing ID %02u failed\nEnter: new  Esc: exit",
                                 (unsigned)gui->id);
            break;
        default:
            break;
        }
        break;

    case PW_GUI_DELETE:
        title = "Delete Password";
        switch (gui->state) {
        case DELETE_STATE_UNLOCK:
            password_gui_masked_input(masked, sizeof(masked), gui);
            password_gui_appendf(body, sizeof(body), &len,
                                 "Enter local password\n> %s", masked);
            show_lockout = true;
            break;
        case DELETE_STATE_ID:
            password_gui_appendf(body, sizeof(body), &len,
                                 "ID to delete (1-99)\n> %s", gui->input);
            break;
        case DELETE_STATE_CONFIRM:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Delete ID %02u?\nEnter=Yes Backspace=No",
                                 (unsigned)gui->id);
            break;
        case DELETE_STATE_DONE:
            password_gui_appendf(body, sizeof(body), &len,
                                 "Deleted ID %02u\nEnter: new  Esc: exit",
                                 (unsigned)gui->id);
            break;
        default:
            break;
        }
        break;

    default:
        break;
    }

    if (show_lockout) {
        uint32_t remaining = password_manager_lockout_remaining_s();
        if (remaining > 0) {
            password_gui_appendf(body, sizeof(body), &len,
                                 "\nLocked %us", (unsigned)remaining);
        }
    }
    if (!status_in_body && gui->status[0] != '\0') {
        password_gui_appendf(body, sizeof(body), &len, "\n%s", gui->status);
    }

    lv_label_set_text(gui->title_label, title);
    lv_label_set_text(gui->body_label, body);
}

static esp_err_t password_gui_prepare(struct menu_item *self, password_gui_mode_t mode)
{
    if (!self) {
        return ESP_ERR_INVALID_ARG;
    }
    password_manager_init();

    if (!self->user_ctx) {
        self->user_ctx = password_gui_create();
        if (!self->user_ctx) {
            return ESP_ERR_NO_MEM;
        }
    }
    password_gui_t *gui = (password_gui_t *)self->user_ctx;
    gui->mode = mode;
    if (mode == PW_GUI_INPUT || mode == PW_GUI_PICKER) {
        s_active_input_gui = gui;
    }

    if ((mode == PW_GUI_LIST || mode == PW_GUI_PICKER) && !gui->entries) {
        gui->entries = malloc(PM_ID_MAX * sizeof(pm_entry_t));
        if (!gui->entries) {
            ESP_LOGE(TAG, "Failed to allocate password list buffer");
            return ESP_ERR_NO_MEM;
        }
    }

    password_gui_reset_flow(gui);
    if (mode == PW_GUI_LIST) {
        password_gui_load_list(gui);
    } else if (mode == PW_GUI_PICKER) {
        password_gui_load_picker(gui);
    }
    lv_obj_remove_flag(gui->container, LV_OBJ_FLAG_HIDDEN);
    password_gui_render(gui);
    return ESP_OK;
}

static esp_err_t password_gui_post(struct menu_item *self)
{
    password_manager_lock();
    if (!self || !self->user_ctx) {
        return ESP_OK;
    }
    password_gui_t *gui = (password_gui_t *)self->user_ctx;
    if (s_active_input_gui == gui) {
        s_active_input_gui = NULL;
    }
    password_gui_wipe_secrets(gui);
    if (gui->entries) {
        pm_secure_zero(gui->entries, PM_ID_MAX * sizeof(pm_entry_t));
        free(gui->entries);
        gui->entries = NULL;
    }
    if (gui->title_label) {
        lv_label_set_text(gui->title_label, "");
    }
    if (gui->body_label) {
        lv_label_set_text(gui->body_label, "");
    }
    if (gui->container) {
        lv_obj_add_flag(gui->container, LV_OBJ_FLAG_HIDDEN);
    }
    return ESP_OK;
}

static bool password_gui_input_char(password_gui_t *gui, char ch, bool allow_space,
                                     size_t max_len)
{
    uint8_t c = (uint8_t)ch;
    bool valid = allow_space ? pm_is_printable_ascii(c) : pm_is_printable_nonspace(c);
    if (!valid || gui->input_len >= max_len) {
        return false;
    }
    gui->input[gui->input_len++] = (char)c;
    gui->input[gui->input_len] = '\0';
    return true;
}

static void password_gui_input_backspace(password_gui_t *gui)
{
    if (gui->input_len > 0) {
        gui->input[--gui->input_len] = '\0';
    }
}

static bool password_gui_handle_password_key(password_gui_t *gui, input_event_e event,
                                             char key_code)
{
    if (event == INPUT_EVENT_KEYCODE) {
        if (password_gui_input_char(gui, key_code, false, PM_PASSWORD_MAX_LEN)) {
            password_gui_render(gui);
        }
        return true;
    }
    if (event == INPUT_EVENT_BACKSPACE) {
        password_gui_input_backspace(gui);
        password_gui_render(gui);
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

    switch (gui->mode) {
    case PW_GUI_ADD:
        switch (gui->state) {
        case ADD_STATE_SETUP_LOCAL:
        case ADD_STATE_SETUP_CONFIRM:
        case ADD_STATE_UNLOCK:
        case ADD_STATE_MANUAL_PASSWORD:
            return password_gui_handle_password_key(gui, input_event, key_code);
        case ADD_STATE_NAME:
            if (input_event == INPUT_EVENT_KEYCODE) {
                if (password_gui_input_char(gui, key_code, true, PM_NAME_MAX_LEN)) {
                    password_gui_render(gui);
                }
                return true;
            }
            if (input_event == INPUT_EVENT_BACKSPACE) {
                password_gui_input_backspace(gui);
                password_gui_render(gui);
                return true;
            }
            return true;
        case ADD_STATE_CHOOSE:
            if (input_event == INPUT_EVENT_LEFT_ARROW ||
                input_event == INPUT_EVENT_RIGHT_ARROW ||
                input_event == INPUT_EVENT_TAB) {
                pm_setup_set_manual(&gui->setup, !gui->setup.manual_mode);
                gui->status[0] = '\0';
                password_gui_render(gui);
            } else if (input_event == INPUT_EVENT_UP_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CCW) {
                if (pm_setup_move_focus(&gui->setup, -1)) {
                    gui->status[0] = '\0';
                    password_gui_render(gui);
                }
            } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CW) {
                if (pm_setup_move_focus(&gui->setup, 1)) {
                    gui->status[0] = '\0';
                    password_gui_render(gui);
                }
            }
            return true;
        case ADD_STATE_DONE:
        default:
            return true;
        }

    case PW_GUI_LIST:
        switch (gui->state) {
        case LIST_STATE_ENTRIES: {
            size_t max_offset = gui->entry_count > PW_LIST_VISIBLE_ITEMS
                                    ? gui->entry_count - PW_LIST_VISIBLE_ITEMS
                                    : 0;
            if (input_event == INPUT_EVENT_UP_ARROW ||
                input_event == INPUT_EVENT_LEFT_ARROW ||
                input_event == INPUT_EVENT_TAB) {
                if (gui->scroll_offset > 0) {
                    gui->scroll_offset--;
                    password_gui_render(gui);
                }
            } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
                       input_event == INPUT_EVENT_RIGHT_ARROW) {
                if (gui->scroll_offset < max_offset) {
                    gui->scroll_offset++;
                    password_gui_render(gui);
                }
            }
            return true;
        }
        default:
            return true;
        }

    case PW_GUI_INPUT:
        switch (gui->state) {
        case INPUT_STATE_ID:
            if (input_event == INPUT_EVENT_KEYCODE) {
                if (key_code >= '0' && key_code <= '9' && gui->input_len < 2u) {
                    gui->input[gui->input_len++] = key_code;
                    gui->input[gui->input_len] = '\0';
                    password_gui_render(gui);
                }
                return true;
            }
            if (input_event == INPUT_EVENT_BACKSPACE) {
                password_gui_input_backspace(gui);
                password_gui_render(gui);
                return true;
            }
            return true;
        case INPUT_STATE_LOCAL:
            return password_gui_handle_password_key(gui, input_event, key_code);
        case INPUT_STATE_TYPING:
        case INPUT_STATE_DONE:
        case INPUT_STATE_FAILED:
        default:
            return true;
        }

    case PW_GUI_PICKER:
        switch (gui->state) {
        case PICKER_STATE_LIST:
            if (input_event == INPUT_EVENT_UP_ARROW ||
                input_event == INPUT_EVENT_ENCODER_CCW) {
                if (pm_picker_move(&gui->picker, -1)) {
                    password_gui_render(gui);
                }
            } else if (input_event == INPUT_EVENT_DOWN_ARROW ||
                       input_event == INPUT_EVENT_ENCODER_CW) {
                if (pm_picker_move(&gui->picker, 1)) {
                    password_gui_render(gui);
                }
            }
            return true;
        case PICKER_STATE_LOCAL:
            return password_gui_handle_password_key(gui, input_event, key_code);
        case PICKER_STATE_TYPING:
        case PICKER_STATE_DONE:
        case PICKER_STATE_FAILED:
        default:
            return true;
        }

    case PW_GUI_DELETE:
        switch (gui->state) {
        case DELETE_STATE_UNLOCK:
            return password_gui_handle_password_key(gui, input_event, key_code);
        case DELETE_STATE_ID:
            if (input_event == INPUT_EVENT_KEYCODE) {
                if (key_code >= '0' && key_code <= '9' && gui->input_len < 2u) {
                    gui->input[gui->input_len++] = key_code;
                    gui->input[gui->input_len] = '\0';
                    password_gui_render(gui);
                }
                return true;
            }
            if (input_event == INPUT_EVENT_BACKSPACE) {
                password_gui_input_backspace(gui);
                password_gui_render(gui);
                return true;
            }
            return true;
        case DELETE_STATE_CONFIRM:
            if (input_event == INPUT_EVENT_BACKSPACE) {
                gui->state = DELETE_STATE_ID;
                pm_secure_zero(gui->input, sizeof(gui->input));
                gui->input_len = 0;
                gui->status[0] = '\0';
                password_gui_render(gui);
            }
            return true;
        case DELETE_STATE_DONE:
        default:
            return true;
        }

    default:
        return false;
    }
}

static bool password_gui_parse_id(const password_gui_t *gui, uint8_t *out_id)
{
    if (gui->input_len == 0 || gui->input_len > 2u) {
        return false;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < gui->input_len; i++) {
        char c = gui->input[i];
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10u + (uint32_t)(c - '0');
    }
    if (value < PM_ID_MIN || value > PM_ID_MAX) {
        return false;
    }
    *out_id = (uint8_t)value;
    return true;
}

static void password_gui_add_save(password_gui_t *gui, const char *password, size_t password_len)
{
    uint8_t id = 0;
    pm_status_t st = password_manager_add(gui->name, gui->name_len,
                                          password, password_len, &id);
    if (st == PM_OK) {
        gui->id = id;
        gui->state = ADD_STATE_DONE;
        gui->status[0] = '\0';
        password_manager_lock();
    } else {
        password_gui_set_error(gui, st);
    }
}

static void password_gui_action_add(password_gui_t *gui)
{
    switch (gui->state) {
    case ADD_STATE_SETUP_LOCAL:
        if (pm_validate_local_password(gui->input, gui->input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
            return;
        }
        memcpy(gui->pending_local, gui->input, gui->input_len);
        gui->pending_local[gui->input_len] = '\0';
        gui->pending_local_len = gui->input_len;
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        gui->state = ADD_STATE_SETUP_CONFIRM;
        gui->status[0] = '\0';
        break;

    case ADD_STATE_SETUP_CONFIRM: {
        bool matches = gui->input_len == gui->pending_local_len &&
                       memcmp(gui->input, gui->pending_local, gui->input_len) == 0;
        if (!matches) {
            pm_secure_zero(gui->input, sizeof(gui->input));
            pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
            gui->input_len = 0;
            gui->pending_local_len = 0;
            gui->state = ADD_STATE_SETUP_LOCAL;
            snprintf(gui->status, sizeof(gui->status), "Mismatch, try again");
            break;
        }
        pm_status_t st = password_manager_setup_local(gui->pending_local, gui->pending_local_len);
        pm_secure_zero(gui->input, sizeof(gui->input));
        pm_secure_zero(gui->pending_local, sizeof(gui->pending_local));
        gui->input_len = 0;
        gui->pending_local_len = 0;
        if (st == PM_OK) {
            gui->state = ADD_STATE_NAME;
            gui->status[0] = '\0';
        } else if (st == PM_ERR_ALREADY_INITIALIZED) {
            gui->state = ADD_STATE_UNLOCK;
            gui->status[0] = '\0';
        } else {
            gui->state = ADD_STATE_SETUP_LOCAL;
            password_gui_set_error(gui, st);
        }
        break;
    }

    case ADD_STATE_UNLOCK:
        if (pm_validate_local_password(gui->input, gui->input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
            return;
        }
        {
            pm_status_t st = password_manager_unlock(gui->input, gui->input_len);
            pm_secure_zero(gui->input, sizeof(gui->input));
            gui->input_len = 0;
            if (st == PM_OK) {
                gui->state = ADD_STATE_NAME;
                gui->status[0] = '\0';
            } else {
                password_gui_set_error(gui, st);
            }
        }
        break;

    case ADD_STATE_NAME:
        if (pm_validate_name(gui->input, gui->input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Name 1-15 printable");
            return;
        }
        memcpy(gui->name, gui->input, gui->input_len);
        gui->name[gui->input_len] = '\0';
        gui->name_len = gui->input_len;
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        pm_setup_reset(&gui->setup);
        gui->state = ADD_STATE_CHOOSE;
        gui->status[0] = '\0';
        break;

    case ADD_STATE_CHOOSE:
        if (gui->setup.manual_mode) {
            pm_secure_zero(gui->input, sizeof(gui->input));
            gui->input_len = 0;
            gui->state = ADD_STATE_MANUAL_PASSWORD;
            gui->status[0] = '\0';
        } else if (pm_setup_continue_focused(&gui->setup)) {
            char generated[PM_PASSWORD_MAX_LEN + 1];
            if (!password_manager_generate_password(generated, sizeof(generated),
                                                    PM_GEN_DEFAULT_LEN,
                                                    gui->setup.enabled_mask)) {
                snprintf(gui->status, sizeof(gui->status), "Generate failed");
            } else {
                password_gui_add_save(gui, generated, PM_GEN_DEFAULT_LEN);
            }
            pm_secure_zero(generated, sizeof(generated));
        } else {
            pm_setup_toggle_result_t result = pm_setup_toggle_focus(&gui->setup);
            if (result == PM_SETUP_TOGGLE_REJECTED_LAST) {
                snprintf(gui->status, sizeof(gui->status), "Keep at least one set");
            } else if (result == PM_SETUP_TOGGLE_CHANGED) {
                gui->status[0] = '\0';
            }
        }
        break;

    case ADD_STATE_MANUAL_PASSWORD:
        if (pm_validate_password(gui->input, gui->input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Password 8-64 no spaces");
            return;
        }
        password_gui_add_save(gui, gui->input, gui->input_len);
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        break;

    case ADD_STATE_DONE:
        password_gui_reset_flow(gui);
        password_manager_lock();
        break;

    default:
        break;
    }
}

static void password_gui_load_list(password_gui_t *gui)
{
    gui->state = LIST_STATE_ENTRIES;
    gui->scroll_offset = 0;
    if (!gui->entries) {
        gui->entry_count = 0;
        snprintf(gui->status, sizeof(gui->status), "No memory");
        return;
    }
    size_t count = 0;
    pm_status_t list_status = password_manager_list(gui->entries, PM_ID_MAX, &count);
    if (list_status == PM_OK) {
        gui->entry_count = count;
        gui->status[0] = '\0';
    } else {
        gui->entry_count = 0;
        password_gui_wipe_entry_names(gui);
        password_gui_set_error(gui, list_status);
    }
}

static void password_gui_load_picker(password_gui_t *gui)
{
    gui->state = PICKER_STATE_LIST;
    pm_picker_init(&gui->picker, 0, PW_LIST_VISIBLE_ITEMS);
    if (!gui->entries) {
        gui->entry_count = 0;
        snprintf(gui->status, sizeof(gui->status), "No memory");
        return;
    }
    pm_secure_zero(gui->entries, PM_ID_MAX * sizeof(pm_entry_t));
    size_t count = 0;
    pm_status_t list_status = password_manager_list(gui->entries, PM_ID_MAX, &count);
    if (list_status == PM_OK) {
        pm_picker_sort_entries(gui->entries, count);
        gui->entry_count = count;
        pm_picker_init(&gui->picker, count, PW_LIST_VISIBLE_ITEMS);
        gui->status[0] = '\0';
    } else {
        gui->entry_count = 0;
        password_gui_wipe_entry_names(gui);
        password_gui_set_error(gui, list_status);
    }
}

static void password_gui_action_list(password_gui_t *gui)
{
    password_gui_load_list(gui);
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

static void password_gui_verify_and_type(password_gui_t *gui)
{
    if (pm_validate_local_password(gui->input, gui->input_len) != PM_OK) {
        snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
        return;
    }

    pm_status_t st = password_manager_unlock(gui->input, gui->input_len);
    pm_secure_zero(gui->input, sizeof(gui->input));
    gui->input_len = 0;
    if (st != PM_OK) {
        password_gui_set_error(gui, st);
        return;
    }

    char password[PM_PASSWORD_MAX_LEN + 1];
    memset(password, 0, sizeof(password));
    size_t password_len = 0;
    pm_status_t get_status = password_manager_get_password(
        gui->id, password, sizeof(password), &password_len);
    password_manager_lock();
    if (get_status != PM_OK) {
        password_gui_set_error(gui, get_status);
        pm_secure_zero(password, sizeof(password));
        return;
    }

    bool valid = password_len >= PM_PASSWORD_MIN_LEN &&
                 password_len <= PM_PASSWORD_MAX_LEN &&
                 password[password_len] == '\0' &&
                 pm_validate_password(password, password_len) == PM_OK;
    if (!valid) {
        snprintf(gui->status, sizeof(gui->status), "Record error");
    } else {
        pm_status_t out_status = password_manager_type_password_async(
            password, password_len);
        if (out_status == PM_OK) {
            password_gui_set_typing_state(gui);
            gui->status[0] = '\0';
        } else if (out_status == PM_ERR_BUSY) {
            snprintf(gui->status, sizeof(gui->status), "Output busy");
        } else if (out_status == PM_ERR_OUTPUT) {
            snprintf(gui->status, sizeof(gui->status), "Target not ready");
        } else {
            password_gui_set_error(gui, out_status);
        }
    }
    pm_secure_zero(password, sizeof(password));
}

static void password_gui_action_input(password_gui_t *gui)
{
    switch (gui->state) {
    case INPUT_STATE_ID: {
        uint8_t id = 0;
        if (!password_gui_parse_id(gui, &id)) {
            snprintf(gui->status, sizeof(gui->status), "ID 1-99");
            pm_secure_zero(gui->input, sizeof(gui->input));
            gui->input_len = 0;
            return;
        }
        bool exists = false;
        pm_status_t st = password_manager_exists(id, &exists);
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        if (st != PM_OK) {
            password_gui_set_error(gui, st);
            return;
        }
        if (!exists) {
            snprintf(gui->status, sizeof(gui->status), "ID not found");
            return;
        }
        gui->id = id;
        gui->state = INPUT_STATE_LOCAL;
        gui->status[0] = '\0';
        break;
    }

    case INPUT_STATE_LOCAL:
        password_gui_verify_and_type(gui);
        break;

    case INPUT_STATE_TYPING:
        /* Keep the screen in the typing state until the worker reports back;
         * Enter/Backspace/Esc/encoder are ignored while the job is active. */
        break;

    case INPUT_STATE_FAILED:
    case INPUT_STATE_DONE:
        password_gui_reset_flow(gui);
        password_manager_lock();
        break;

    default:
        break;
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
    menu_state_touch_activity();
    password_gui_render(gui);
}

bool keyboard_gui_passwords_is_typing(void)
{
    return password_gui_is_typing_state(s_active_input_gui);
}

static void password_gui_action_picker(password_gui_t *gui)
{
    switch (gui->state) {
    case PICKER_STATE_LIST: {
        uint8_t id = 0;
        if (!pm_picker_confirm(&gui->picker, gui->entries, gui->entry_count, &id)) {
            return;
        }
        gui->id = id;
        gui->state = PICKER_STATE_LOCAL;
        gui->status[0] = '\0';
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        password_gui_wipe_entry_names(gui);
        break;
    }

    case PICKER_STATE_LOCAL:
        password_gui_verify_and_type(gui);
        break;

    case PICKER_STATE_DONE:
    case PICKER_STATE_FAILED:
        password_gui_reset_flow(gui);
        password_gui_load_picker(gui);
        password_manager_lock();
        break;

    default:
        break;
    }
}

static void password_gui_action_delete(password_gui_t *gui)
{
    switch (gui->state) {
    case DELETE_STATE_UNLOCK:
        if (pm_validate_local_password(gui->input, gui->input_len) != PM_OK) {
            snprintf(gui->status, sizeof(gui->status), "Use 8-64 chars, no spaces");
            return;
        }
        {
            pm_status_t st = password_manager_unlock(gui->input, gui->input_len);
            pm_secure_zero(gui->input, sizeof(gui->input));
            gui->input_len = 0;
            if (st == PM_OK) {
                gui->state = DELETE_STATE_ID;
                gui->status[0] = '\0';
            } else {
                password_gui_set_error(gui, st);
            }
        }
        break;

    case DELETE_STATE_ID: {
        uint8_t id = 0;
        if (!password_gui_parse_id(gui, &id)) {
            snprintf(gui->status, sizeof(gui->status), "ID 1-99");
            pm_secure_zero(gui->input, sizeof(gui->input));
            gui->input_len = 0;
            return;
        }
        bool exists = false;
        pm_status_t st = password_manager_exists(id, &exists);
        pm_secure_zero(gui->input, sizeof(gui->input));
        gui->input_len = 0;
        if (st != PM_OK) {
            password_gui_set_error(gui, st);
            return;
        }
        if (!exists) {
            snprintf(gui->status, sizeof(gui->status), "ID not found");
            return;
        }
        gui->id = id;
        gui->state = DELETE_STATE_CONFIRM;
        gui->status[0] = '\0';
        break;
    }

    case DELETE_STATE_CONFIRM: {
        pm_status_t st = password_manager_delete(gui->id);
        password_manager_lock();
        if (st == PM_OK) {
            gui->state = DELETE_STATE_DONE;
            gui->status[0] = '\0';
        } else {
            gui->state = DELETE_STATE_UNLOCK;
            password_gui_set_error(gui, st);
        }
        break;
    }

    case DELETE_STATE_DONE:
        password_gui_reset_flow(gui);
        password_manager_lock();
        break;

    default:
        break;
    }
}

esp_err_t keyboard_gui_passwords_action(void *user_ctx)
{
    password_gui_t *gui = (password_gui_t *)user_ctx;
    if (!gui) {
        return ESP_ERR_INVALID_ARG;
    }

    switch (gui->mode) {
    case PW_GUI_ADD:
        password_gui_action_add(gui);
        break;
    case PW_GUI_LIST:
        password_gui_action_list(gui);
        break;
    case PW_GUI_INPUT:
        password_gui_action_input(gui);
        break;
    case PW_GUI_PICKER:
        password_gui_action_picker(gui);
        break;
    case PW_GUI_DELETE:
        password_gui_action_delete(gui);
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    password_gui_render(gui);
    return ESP_OK;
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
