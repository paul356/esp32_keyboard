/*
 *  This program is a keyboard firmware for ESP family boards inspired by
 *  MK32 and qmk_firmware.
 *
 *  Copyright (C) 2024 panhao356@gmail.com
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "hal_ble.h"
#include "menu_state_machine.h"
#include "keyboard_gui_widgets.h"
#include "keyboard_gui_internal.h"
#include "menu_enter_feedback.h"
#include "menu_icons.h"
#include "fido_ui.h"

static const char *TAG = "menu_state";

/**
 * @brief Menu state machine context
 */
typedef struct {
    struct menu_item *root_menu;        // Root menu item (top level)
    struct menu_item *current_menu;     // Current active menu item
    struct menu_item *keyboard_info;    // Keyboard mode menu item (default state)
    uint32_t last_activity_time;        // Last activity timestamp
    uint32_t timeout_ms;                // Timeout in milliseconds
    bool menu_active;                   // Flag indicating if menu is active
    bool timeout_suspended;             // True while inactivity timeout is paused
} menu_context_t;

static menu_context_t s_menu_context = {0};

// Forward declarations
static void menu_setup_tree(void);
static void menu_focus_next_child(struct menu_item *parent);
static void menu_focus_prev_child(struct menu_item *parent);
static struct menu_item* menu_get_first_child(struct menu_item *parent);
static struct menu_item* menu_get_last_child(struct menu_item *parent);
static struct menu_item* menu_get_next_sibling(struct menu_item *item);
static struct menu_item* menu_get_prev_sibling(struct menu_item *item);

bool menu_state_init(void)
{
    ESP_LOGI(TAG, "Initializing menu state machine with tree structure");

    menu_enter_feedback_reset();
    memset(&s_menu_context, 0, sizeof(s_menu_context));
    s_menu_context.timeout_ms = 5000; // 5 seconds

    // Setup the menu tree
    menu_setup_tree();

    // set current_menu to NULL initially
    s_menu_context.current_menu = NULL;
    s_menu_context.menu_active = false;

    ESP_LOGI(TAG, "Menu state machine initialized with tree structure");
    return true;
}

bool menu_state_accept_keys(void)
{
    return s_menu_context.menu_active || fido_ui_prompt_is_active();
}

bool menu_state_process_event(input_event_e event, unsigned char ch)
{
    bool event_consumed = false;
    s_menu_context.last_activity_time = esp_timer_get_time() / 1000; // Convert to ms

    ESP_LOGI(TAG, "Processing event %d in menu item: %s", event,
             s_menu_context.current_menu ? s_menu_context.current_menu->text : "NULL");

    /* A modal FIDO confirmation prompt owns all local input before menu
     * navigation/actions: Esc cancels the prompt without navigating, Enter
     * confirms without firing menu Enter feedback, encoder/arrows ignored. */
    if (fido_ui_prompt_is_active()) {
        return fido_ui_prompt_handle_input(event, ch);
    }
    /* The prompt result banner is intentionally visual-only but consumes
     * the next non-timeout menu event: that event only dismisses the banner
     * and never reaches the menu underneath, so users need a second key
     * press to act in the menu after a prompt result. Keyboard-mode typing
     * does not pass through this menu path and is unaffected; timeout
     * events still pass through after dismissing the banner. */
    if (fido_ui_prompt_dismiss_feedback_pending()) {
        fido_ui_prompt_dismiss_feedback();
        if (event != INPUT_EVENT_TIMEOUT) {
            return true;
        }
    }

    if (!s_menu_context.current_menu) {
        return false;
    }

    // Menu system active: handle navigation
    switch (event)
    {
    case INPUT_EVENT_ENCODER_CW:
        if (s_menu_context.menu_active) {
            struct menu_item *current = s_menu_context.current_menu;
            if (current->handle_input_key && LIST_EMPTY(&current->children)) {
                // Leaf items consume the encoder as local navigation
                current->handle_input_key(current->user_ctx, event, 0);
            } else {
                // Non-leaf items move focus between children
                menu_focus_next_child(current);
            }
        } else {
            // If not active, return to root
            menu_navigate_to(s_menu_context.root_menu);
        }
        event_consumed = true;
        break;

    case INPUT_EVENT_ENCODER_CCW:
        if (s_menu_context.menu_active) {
            struct menu_item *current = s_menu_context.current_menu;
            if (current->handle_input_key && LIST_EMPTY(&current->children)) {
                // Leaf items consume the encoder as local navigation
                current->handle_input_key(current->user_ctx, event, 0);
            } else {
                // Non-leaf items move focus between children
                menu_focus_prev_child(current);
            }
        } else {
            // If not active, return to root
            menu_navigate_to(s_menu_context.root_menu);
        }
        event_consumed = true;
        break;

    case INPUT_EVENT_ENTER:
        // Navigate down the tree or execute action
        if (s_menu_context.current_menu->focused_child)
        {
            struct menu_item *target = s_menu_context.current_menu->focused_child;

            menu_navigate_to(target);
            if (s_menu_context.menu_active &&
                s_menu_context.current_menu != s_menu_context.keyboard_info)
            {
                menu_enter_feedback_trigger();
            }
        }
        else if (s_menu_context.current_menu->user_action)
        {
            // Current menu item has an action
            ESP_LOGI(TAG, "Executing action for current menu: %s", s_menu_context.current_menu->text);
            esp_err_t action_ret = s_menu_context.current_menu->user_action(s_menu_context.current_menu->user_ctx);
            if (action_ret == ESP_OK && s_menu_context.menu_active &&
                s_menu_context.current_menu != s_menu_context.keyboard_info)
            {
                menu_enter_feedback_trigger();
            }
        }
        event_consumed = true;
        break;

    case INPUT_EVENT_ESC:
        // Password auth/setup prompts cancel back to their inner screen first.
        if (s_menu_context.current_menu->handle_input_key ==
                keyboard_gui_passwords_handle_input &&
            s_menu_context.current_menu->user_ctx &&
            keyboard_gui_passwords_handle_escape(
                s_menu_context.current_menu->user_ctx)) {
            event_consumed = true;
            break;
        }
        // Navigate up the tree or do nothing if at root
        if (s_menu_context.current_menu->parent)
        {
            menu_navigate_to(s_menu_context.current_menu->parent);
        } else {
            menu_return_to_keyboard_mode();
        }
        event_consumed = true;
        break;

    case INPUT_EVENT_RIGHT_ARROW:
    case INPUT_EVENT_LEFT_ARROW:
        if (s_menu_context.menu_active)
        {
            if (s_menu_context.current_menu->handle_input_key)
            {
                // Leaf items handle left/right for their own internal navigation
                s_menu_context.current_menu->handle_input_key(s_menu_context.current_menu->user_ctx, event, ch);
            }
            else
            {
                // Switch focus between sibling menus (with wrap-around), same as encoder CW/CCW
                if (event == INPUT_EVENT_RIGHT_ARROW) {
                    menu_focus_next_child(s_menu_context.current_menu);
                } else {
                    menu_focus_prev_child(s_menu_context.current_menu);
                }
            }
        }
        event_consumed = true;
        break;

    case INPUT_EVENT_KEYCODE:
    case INPUT_EVENT_BACKSPACE:
    case INPUT_EVENT_TAB:
    case INPUT_EVENT_DOWN_ARROW:
    case INPUT_EVENT_UP_ARROW:
        if (s_menu_context.current_menu->handle_input_key)
        {
            // Handle key input if defined
            s_menu_context.current_menu->handle_input_key(s_menu_context.current_menu->user_ctx, event, ch);
        }
        event_consumed = true;
        break;

    case INPUT_EVENT_TIMEOUT:
        // Return to keyboard mode on timeout
        menu_return_to_keyboard_mode();
        event_consumed = true;
        break;

    default:
        break;
    }

    /* Refresh again after the event handler completes so slow actions or
     * renders measure the inactivity window from completion, not the event. */
    menu_state_touch_activity();

    return event_consumed;
}

struct menu_item* menu_state_get_current_menu(void)
{
    return s_menu_context.current_menu;
}

void menu_state_touch_activity(void)
{
    s_menu_context.last_activity_time = esp_timer_get_time() / 1000;
}

void menu_state_suspend_timeout(void)
{
    s_menu_context.timeout_suspended = true;
}

void menu_state_resume_timeout(void)
{
    s_menu_context.timeout_suspended = false;
    menu_state_touch_activity();
}

void menu_state_update_rate_changed(uint32_t old_period_ms, uint32_t new_period_ms)
{
    if (old_period_ms == 0 && new_period_ms == 0) {
        return;
    }
    if (new_period_ms == 0) {
        menu_state_suspend_timeout();
    } else if (old_period_ms == 0) {
        menu_state_resume_timeout();
    }
}

uint32_t menu_state_get_timeout_ms(void)
{
    return s_menu_context.timeout_ms;
}

void menu_state_set_timeout_ms(uint32_t timeout_ms)
{
    s_menu_context.timeout_ms = timeout_ms;
}

void menu_state_update_timeout(void)
{
    // Only apply timeout when not in keyboard mode and not suspended
    if (s_menu_context.current_menu == s_menu_context.keyboard_info ||
        s_menu_context.timeout_ms == 0 || s_menu_context.timeout_suspended) {
        return;
    }

    uint32_t current_time = esp_timer_get_time() / 1000; // Convert to ms
    if (current_time - s_menu_context.last_activity_time > s_menu_context.timeout_ms) {
        menu_state_process_event(INPUT_EVENT_TIMEOUT, 0);
    }
}

// Helper functions for menu navigation
static void menu_focus_next_child(struct menu_item *parent)
{
    if (!parent || LIST_EMPTY(&parent->children)) {
        return;
    }

    if (!parent->focused_child) {
        parent->focused_child = menu_get_first_child(parent);
    } else {
        struct menu_item *next = menu_get_next_sibling(parent->focused_child);
        if (next) {
            parent->focused_child = next;
        } else {
            // Wrap around to first child
            parent->focused_child = menu_get_first_child(parent);
        }
    }

    if (parent->prepare_gui_func) {
        parent->prepare_gui_func(parent);
    }
    menu_state_touch_activity();

    ESP_LOGD(TAG, "Next child focused: %s", parent->focused_child ? parent->focused_child->text : "NULL");
}

static void menu_focus_prev_child(struct menu_item *parent)
{
    if (!parent || LIST_EMPTY(&parent->children)) {
        return;
    }

    if (!parent->focused_child) {
        parent->focused_child = menu_get_last_child(parent);
    } else {
        struct menu_item *prev = menu_get_prev_sibling(parent->focused_child);
        if (prev) {
            parent->focused_child = prev;
        } else {
            // Wrap around to last child
            parent->focused_child = menu_get_last_child(parent);
        }
    }

    if (parent->prepare_gui_func) {
        parent->prepare_gui_func(parent);
    }
    menu_state_touch_activity();

    ESP_LOGD(TAG, "Previous child focused: %s", parent->focused_child ? parent->focused_child->text : "NULL");
}

static struct menu_item* menu_get_first_child(struct menu_item *parent)
{
    if (!parent || LIST_EMPTY(&parent->children)) {
        return NULL;
    }
    return LIST_FIRST(&parent->children);
}

static struct menu_item* menu_get_last_child(struct menu_item *parent)
{
    if (!parent || LIST_EMPTY(&parent->children)) {
        return NULL;
    }

    struct menu_item *item = LIST_FIRST(&parent->children);
    struct menu_item *last = item;

    LIST_FOREACH(item, &parent->children, entry) {
        last = item;
    }

    return last;
}

static struct menu_item* menu_get_next_sibling(struct menu_item *item)
{
    if (!item) {
        return NULL;
    }
    return LIST_NEXT(item, entry);
}

static struct menu_item* menu_get_prev_sibling(struct menu_item *item)
{
    if (!item || !item->parent) {
        return NULL;
    }

    struct menu_item *current;
    struct menu_item *prev = NULL;

    LIST_FOREACH(current, &item->parent->children, entry) {
        if (current == item) {
            return prev;
        }
        prev = current;
    }

    return NULL;
}

// Public functions for menu item management
struct menu_item* menu_item_create(const char *text,
                                  const lv_image_dsc_t *icon,
                                  esp_err_t (*prepare_gui_func)(struct menu_item *self),
                                  esp_err_t (*post_gui_func)(struct menu_item *self),
                                  bool (*handle_input_key)(void *user_ctx, input_event_e input_event, char key_code),
                                  esp_err_t (*user_action)(void *user_ctx))
{
    if (!text) {
        ESP_LOGE(TAG, "Cannot create menu item with NULL text");
        return NULL;
    }

    struct menu_item *item = heap_caps_calloc(1, sizeof(struct menu_item), MALLOC_CAP_DEFAULT);
    if (!item) {
        ESP_LOGE(TAG, "Failed to allocate memory for menu item");
        return NULL;
    }

    // Allocate and copy text
    item->text = heap_caps_malloc(strlen(text) + 1, MALLOC_CAP_DEFAULT);
    if (!item->text) {
        ESP_LOGE(TAG, "Failed to allocate memory for menu item text");
        heap_caps_free(item);
        return NULL;
    }
    strcpy(item->text, text);

    // Initialize fields
    item->icon = icon;  // Store the icon descriptor
    item->prepare_gui_func = prepare_gui_func;
    item->post_gui_func = post_gui_func;
    item->handle_input_key = handle_input_key;
    item->user_action = user_action;
    item->user_ctx = NULL;  // Removed user_ctx parameter, always set to NULL
    item->parent = NULL;
    item->focused_child = NULL;

    // Initialize children list
    LIST_INIT(&item->children);

    ESP_LOGD(TAG, "Created menu item: %s", text);
    return item;
}

bool menu_item_add_child(struct menu_item *parent, struct menu_item *child)
{
    if (!parent || !child) {
        ESP_LOGE(TAG, "Cannot add child: parent or child is NULL");
        return false;
    }

    if (child->parent) {
        ESP_LOGW(TAG, "Child '%s' already has a parent", child->text);
        return false;
    }

    // Set parent relationship
    child->parent = parent;

    // Add to parent's children list (at the end)
    if (LIST_EMPTY(&parent->children)) {
        // First child - use INSERT_HEAD
        LIST_INSERT_HEAD(&parent->children, child, entry);
    } else {
        // Find the last child and insert after it
        struct menu_item *last_child = menu_get_last_child(parent);
        LIST_INSERT_AFTER(last_child, child, entry);
    }

    // If this is the first child, set it as focused
    if (!parent->focused_child) {
        parent->focused_child = child;
    }

    ESP_LOGD(TAG, "Added child '%s' to parent '%s'", child->text, parent->text);
    return true;
}

void menu_navigate_to(struct menu_item *target)
{
    if (!target) {
        ESP_LOGE(TAG, "Cannot navigate to NULL menu item");
        return;
    }

    menu_enter_feedback_cancel();

    struct menu_item *from = s_menu_context.current_menu;

    // Call post_gui_func of current menu before navigating
    if (s_menu_context.current_menu && s_menu_context.current_menu->post_gui_func) {
        s_menu_context.current_menu->post_gui_func(s_menu_context.current_menu);
    }

    s_menu_context.current_menu = target;

    /* Lock password auth on leaving the Password menu visit, and keep it
     * shared while navigating between Password screens. */
    keyboard_gui_passwords_on_menu_navigate(from, target);

    // Call prepare function if available
    if (target->prepare_gui_func) {
        target->prepare_gui_func(target);
    }

    if (s_menu_context.current_menu == s_menu_context.keyboard_info)
    {
        s_menu_context.menu_active = false;
    } else {
        s_menu_context.menu_active = true;
    }
    /* Start the inactivity window only after the new screen is fully
     * prepared/rendered. */
    menu_state_touch_activity();
    ESP_LOGI(TAG, "Navigated to menu item: %s", target->text);
}

void menu_return_to_keyboard_mode(void)
{
    menu_enter_feedback_cancel();
    menu_navigate_to(s_menu_context.keyboard_info);
}

void menu_item_destroy(struct menu_item *item)
{
    if (!item) {
        return;
    }

    ESP_LOGD(TAG, "Destroying menu item: %s", item->text);

    // Recursively destroy all children first
    struct menu_item *child, *temp_child;
    LIST_FOREACH_SAFE(child, &item->children, entry, temp_child) {
        LIST_REMOVE(child, entry);
        menu_item_destroy(child);
    }

    // Free the text string
    if (item->text) {
        heap_caps_free(item->text);
    }

    // Free the item itself
    heap_caps_free(item);
}

static void prompt_for_passkey_callback(void *arg, enum passkey_event_e event, esp_bd_addr_t bd_addr)
{
    ESP_LOGI(TAG, "Passkey event: %d", event);

    // post a event to update the gui
    keyboard_gui_post_prompt_for_passkey_event((struct menu_item *)arg, event, bd_addr);
}

// Setup the complete menu tree structure
static void menu_setup_tree(void)
{
    ESP_LOGI(TAG, "Setting up menu tree structure");

    // Create root menu (main menu) - nonleaf item that shows menu interface
    s_menu_context.root_menu = menu_item_create("Main Menu", NULL, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);

    // Create main menu children: Keyboard Mode, Bluetooth, WiFi, LED, Advanced
    struct menu_item *keyboard_mode_menu = menu_item_create("Keyboard Mode", &keyboard_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    struct menu_item *bluetooth_menu = menu_item_create("Bluetooth", &bluetooth_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    struct menu_item *wifi_menu = menu_item_create("WiFi", &wifi_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    struct menu_item *led_menu = menu_item_create("LED", &led_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    //struct menu_item *advanced_menu = menu_item_create("Advanced", &advanced_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);

    // Create About menu item (to be added to main menu)
    struct menu_item *about = menu_item_create("About", &info_icon, keyboard_gui_prepare_about, keyboard_gui_post_about, NULL, NULL);

    // Create Games menu and Snake submenu
    struct menu_item *games_menu = menu_item_create("Games", &games_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    struct menu_item *snake_game = menu_item_create("Snake", &snake_icon, keyboard_gui_prepare_snake, keyboard_gui_post_snake, keyboard_gui_snake_handle_input, keyboard_gui_snake_action);
    menu_item_add_child(games_menu, snake_game);

    // Create Passwords menu and its sub-items
    struct menu_item *passwords_menu = menu_item_create("Passwords", &password_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    struct menu_item *pw_add = menu_item_create("Add Password", &password_add_icon, keyboard_gui_prepare_passwords_add, keyboard_gui_post_passwords, keyboard_gui_passwords_handle_input, keyboard_gui_passwords_action);
    struct menu_item *pw_input = menu_item_create("Input Password", &password_input_icon, keyboard_gui_prepare_passwords_input, keyboard_gui_post_passwords, keyboard_gui_passwords_handle_input, keyboard_gui_passwords_action);
    struct menu_item *pw_delete = menu_item_create("Delete Password", &password_delete_icon, keyboard_gui_prepare_passwords_delete, keyboard_gui_post_passwords, keyboard_gui_passwords_handle_input, keyboard_gui_passwords_action);
    menu_item_add_child(passwords_menu, pw_add);
    menu_item_add_child(passwords_menu, pw_input);
    menu_item_add_child(passwords_menu, pw_delete);

    // Add main menu children
    menu_item_add_child(s_menu_context.root_menu, keyboard_mode_menu);
    menu_item_add_child(s_menu_context.root_menu, bluetooth_menu);
    menu_item_add_child(s_menu_context.root_menu, wifi_menu);
    menu_item_add_child(s_menu_context.root_menu, led_menu);
    //menu_item_add_child(s_menu_context.root_menu, advanced_menu);
    menu_item_add_child(s_menu_context.root_menu, games_menu);
    menu_item_add_child(s_menu_context.root_menu, passwords_menu);
    menu_item_add_child(s_menu_context.root_menu, about);

    /* Security Key (FIDO/U2F/SSH) menu. Without a registered backend the
     * screens explicitly report Unsupported; PIN Settings is created only
     * when the backend reports CTAP2 + clientPIN capability at setup time. */
    struct menu_item *security_menu = menu_item_create("Security Key", &keyboard_lock_icon, keyboard_gui_prepare_nonleaf_item, keyboard_gui_post_nonleaf_item, NULL, NULL);
    struct menu_item *fido_status = menu_item_create("Status", &info_icon, keyboard_gui_fido_prepare_status, keyboard_gui_fido_post_status, NULL, NULL);
    struct menu_item *fido_toggle = menu_item_create("Enable / Disable", &switch_icon, keyboard_gui_fido_prepare_toggle, keyboard_gui_fido_post_toggle, NULL, keyboard_gui_fido_toggle_action);
    struct menu_item *fido_reset = menu_item_create("Reset Credentials", &keyboard_meter_reset_icon, keyboard_gui_fido_prepare_reset, keyboard_gui_fido_post_reset, NULL, keyboard_gui_fido_reset_action);
    menu_item_add_child(security_menu, fido_status);
    menu_item_add_child(security_menu, fido_toggle);
    menu_item_add_child(security_menu, fido_reset);
    if (fido_ui_pin_settings_available()) {
        struct menu_item *fido_pin = menu_item_create("PIN Settings", &switch_icon, keyboard_gui_fido_prepare_pin, keyboard_gui_fido_post_pin, NULL, NULL);
        menu_item_add_child(security_menu, fido_pin);
    }
    menu_item_add_child(s_menu_context.root_menu, security_menu);

    // Create keyboard mode submenu items
    struct menu_item *keyboard_reset_meter = menu_item_create("Reset Meter", &keyboard_meter_reset_icon, keyboard_gui_prepare_reset_meter, keyboard_gui_post_reset_meter, NULL, keyboard_gui_reset_meter_action);
    // Create keyboard mode (default state) - shows keyboard info
    s_menu_context.keyboard_info = menu_item_create("Keyboard Meter", &keyboard_meter_icon, keyboard_gui_prepare_keyboard_info, keyboard_gui_post_keyboard_info, NULL, NULL);
    menu_item_add_child(keyboard_mode_menu, s_menu_context.keyboard_info);
    menu_item_add_child(keyboard_mode_menu, keyboard_reset_meter);

    // Create Bluetooth submenu items
    struct menu_item *bt_toggle = menu_item_create("Toggle Bluetooth", &switch_icon, keyboard_gui_prepare_bt_toggle, keyboard_gui_post_bt_toggle, NULL, keyboard_gui_bt_toggle_action);
    struct menu_item *bt_pair_kb = menu_item_create("Pair Keyboard", &bluetooth_pc_pair, keyboard_gui_prepare_bt_pair_kb, keyboard_gui_post_bt_pair_kb, keyboard_gui_bt_pair_kb_handle_input, keyboard_gui_bt_pair_kb_action);
    struct menu_item *report_target = menu_item_create("Report Target", &bluetooth_target, keyboard_gui_prepare_report_target, keyboard_gui_post_report_target, keyboard_gui_report_target_handle_input, keyboard_gui_report_target_action);

    menu_item_add_child(bluetooth_menu, bt_toggle);
    menu_item_add_child(bluetooth_menu, bt_pair_kb);
    menu_item_add_child(bluetooth_menu, report_target);

    ble_gap_set_passkey_callback(&prompt_for_passkey_callback, bt_pair_kb);

    // Create WiFi submenu items
    struct menu_item *wifi_toggle = menu_item_create("Toggle WiFi", &switch_icon, keyboard_gui_prepare_wifi_toggle, keyboard_gui_post_wifi_toggle, NULL, keyboard_gui_wifi_toggle_action);
    struct menu_item *wifi_settings = menu_item_create("WiFi Settings", &wifi_setting_icon, keyboard_gui_prepare_wifi_settings, keyboard_gui_post_wifi_settings, keyboard_gui_wifi_settings_handle_input, keyboard_gui_wifi_settings_action);

    menu_item_add_child(wifi_menu, wifi_toggle);
    menu_item_add_child(wifi_menu, wifi_settings);

    // Create LED submenu items
    struct menu_item *led_toggle = menu_item_create("Toggle LED", &switch_icon, keyboard_gui_prepare_led_toggle, keyboard_gui_post_led_toggle, NULL, keyboard_gui_led_toggle_action);
    struct menu_item *led_pattern = menu_item_create("LED Pattern", &led_pattern_icon, keyboard_gui_prepare_led_pattern_settings, keyboard_gui_post_led_pattern_settings, keyboard_gui_led_pattern_settings_handle_input, keyboard_gui_led_pattern_settings_action);

    menu_item_add_child(led_menu, led_toggle);
    menu_item_add_child(led_menu, led_pattern);

    // Implement advanced function later
    //struct menu_item *kb_lock = menu_item_create("Keyboard Lock", &keyboard_lock_icon, NULL, NULL, NULL, NULL);
    //struct menu_item *input_log = menu_item_create("Input Logging", &keyboard_logging_icon, NULL, NULL, NULL, NULL);

    //menu_item_add_child(advanced_menu, kb_lock);
    //menu_item_add_child(advanced_menu, input_log);

    ESP_LOGI(TAG, "Menu tree structure setup complete");
}
