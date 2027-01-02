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

#pragma once

#include "hal_ble.h"
#include "menu_state_machine.h"

/**
 * @brief Update keyboard statistics
 */
void keyboard_gui_update_stats(uint32_t count);

/**
 * @brief Initialize keyboard statistics
 */
void keyboard_gui_init_keyboard_stats(void);

/**
 * @brief Prepare keyboard info GUI function for menu items
 * Creates and shows keyboard info interface with periodic updates
 * @param self Menu item that displays keyboard statistics
 * @return esp_err_t ESP_OK on success
 */
 esp_err_t keyboard_gui_prepare_keyboard_info(struct menu_item *self);

/**
 * @brief Post keyboard info GUI function for menu items
 * Cleanup function for keyboard info interface, stops periodic updates
 * @param self Menu item that displays keyboard statistics
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_keyboard_info(struct menu_item *self);

/**
 * @brief Prepare nonleaf item GUI function for menu items
 * Creates and shows menu interface for the given nonleaf menu item
 * @param self Menu item that needs menu interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_nonleaf_item(struct menu_item *self);

/**
 * @brief Post nonleaf item GUI function for menu items
 * Cleanup function for nonleaf item interface
 * @param self Menu item that had menu interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_nonleaf_item(struct menu_item *self);

/**
 * @brief Prepare reset meter GUI function for menu items
 * Creates and shows reset meter interface with banner and reset functionality
 * @param self Menu item that handles reset meter function
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_reset_meter(struct menu_item *self);

/**
 * @brief Post reset meter GUI function for menu items
 * Cleanup function for reset meter interface
 * @param self Menu item that had reset meter interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_reset_meter(struct menu_item *self);

/**
 * @brief Reset meter user action function
 * This function is called when the user presses Enter on the reset meter menu item
 * @param user_ctx User context data for the action
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_reset_meter_action(void *user_ctx);

/**
 * @brief Prepare bt_toggle GUI function for menu items
 * Creates and shows Bluetooth toggle interface with icon and dynamic label
 * @param self Menu item that displays Bluetooth toggle functionality
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_bt_toggle(struct menu_item *self);

/**
 * @brief Post bt_toggle GUI function for menu items
 * Cleanup function for Bluetooth toggle interface
 * @param self Menu item that had Bluetooth toggle interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_bt_toggle(struct menu_item *self);

/**
 * @brief Bluetooth toggle user action function
 * This function is called when the user presses Enter on the Bluetooth toggle menu item
 * Toggles Bluetooth on/off and updates the display accordingly
 * @param user_ctx User context data for the action
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_bt_toggle_action(void *user_ctx);

/**
 * @brief Prepare wifi_toggle GUI function for menu items
 * Creates and shows WiFi toggle interface with icon and dynamic label
 * @param self Menu item that displays WiFi toggle functionality
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_wifi_toggle(struct menu_item *self);

/**
 * @brief Post wifi_toggle GUI function for menu items
 * Cleanup function for WiFi toggle interface
 * @param self Menu item that had WiFi toggle interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_wifi_toggle(struct menu_item *self);

/**
 * @brief WiFi toggle user action function
 * This function is called when the user presses Enter on the WiFi toggle menu item
 * Toggles WiFi on/off and updates the display accordingly
 * @param user_ctx User context data for the action
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_wifi_toggle_action(void *user_ctx);

/**
 * @brief Prepare led_toggle GUI function for menu items
 * Creates and shows LED toggle interface with icon and dynamic label
 * @param self Menu item that displays LED toggle functionality
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_led_toggle(struct menu_item *self);

/**
 * @brief Post led_toggle GUI function for menu items
 * Cleanup function for LED toggle interface
 * @param self Menu item that had LED toggle interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_led_toggle(struct menu_item *self);

/**
 * @brief LED toggle user action function
 * This function is called when the user presses Enter on the LED toggle menu item
 * Toggles LED on/off and updates the display accordingly
 * @param user_ctx User context data for the action
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_led_toggle_action(void *user_ctx);

/**
 * @brief Prepare LED pattern settings GUI function for menu items
 * Creates and shows LED pattern settings interface with pattern roller and parameter fields
 * @param self Menu item that displays LED pattern settings
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_led_pattern_settings(struct menu_item *self);

/**
 * @brief Post LED pattern settings GUI function for menu items
 * Cleanup function for LED pattern settings interface
 * @param self Menu item that displays LED pattern settings
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_led_pattern_settings(struct menu_item *self);

/**
 * @brief Input handler for LED pattern settings menu item
 * Handles navigation, text input and pattern selection for LED pattern settings
 * @param user_ctx User context data for the input handler
 * @param input_event Type of input event
 * @param key_code Key code for the input
 * @return bool true if input was handled, false otherwise
 */
bool keyboard_gui_led_pattern_settings_handle_input(void *user_ctx, input_event_e input_event, char key_code);

/**
 * @brief Action function for LED pattern settings menu item
 * Applies the current LED pattern settings
 * @param user_ctx User context data for the action function
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_led_pattern_settings_action(void *user_ctx);

/**
 * @brief Prepare bt_pair_kb GUI function for menu items
 * Creates and shows Bluetooth pair keyboard interface with BLE name and icon
 * @param self Menu item that displays Bluetooth pair keyboard functionality
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_bt_pair_kb(struct menu_item *self);

/**
 * @brief Post bt_pair_kb GUI function for menu items
 * Cleanup function for Bluetooth pair keyboard interface
 * @param self Menu item that had Bluetooth pair keyboard interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_bt_pair_kb(struct menu_item *self);

/**
 * @brief Input handler for bt_pair_kb menu item
 * Handles numeric input for Bluetooth keyboard pairing PIN entry
 * @param user_ctx User context data for the input handler
 * @param input_event Type of input event
 * @param key_code Key code for the input
 * @return bool true if input was handled, false otherwise
 */
bool keyboard_gui_bt_pair_kb_handle_input(void *user_ctx, input_event_e input_event, char key_code);

void keyboard_gui_bt_pair_kb_prompt_for_passkey(struct menu_item *self, enum passkey_event_e event, esp_bd_addr_t bd_addr);

// Action function to send passkey reply using esp_ble_passkey_reply
esp_err_t keyboard_gui_bt_pair_kb_action(void *user_ctx);

/**
 * @brief Prepare report target selector GUI function for menu items
 * Creates and shows report target selector with button matrix for USB/BLE selection
 * @param self Menu item that displays report target selector
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_report_target(struct menu_item *self);

/**
 * @brief Post report target selector GUI function for menu items
 * Cleanup function for report target selector interface
 * @param self Menu item that had report target selector interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_report_target(struct menu_item *self);

/**
 * @brief Handle input events for report target selector GUI
 * Processes left/right arrow keys to switch between USB and BLE targets
 * @param user_ctx Report target GUI context
 * @param input_event Input event type
 * @param key_code Character code (unused)
 * @return bool true if event was handled, false otherwise
 */
bool keyboard_gui_report_target_handle_input(void *user_ctx, input_event_e input_event, char key_code);

/**
 * @brief Report target selector action function
 * This function is called when the user presses Enter on the report target menu item
 * Updates the report target using update_report_target interface
 * @param user_ctx Report target GUI context
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_report_target_action(void *user_ctx);

/**
 * @brief Prepare WiFi settings GUI function for menu items
 * Creates and shows WiFi settings interface with mode selector, SSID and password fields
 * @param self Menu item that displays WiFi settings
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_wifi_settings(struct menu_item *self);

/**
 * @brief Post WiFi settings GUI function for menu items
 * Cleanup function for WiFi settings interface
 * @param self Menu item that displays WiFi settings
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_wifi_settings(struct menu_item *self);

/**
 * @brief Handle input events for WiFi settings GUI
 * Processes TAB navigation, text input, cursor movement
 * @param user_ctx WiFi settings GUI context
 * @param input_event Input event type
 * @param key_code Character code for text input
 * @return bool true if event was handled, false otherwise
 */
bool keyboard_gui_wifi_settings_handle_input(void *user_ctx, input_event_e input_event, char key_code);

/**
 * @brief WiFi settings action function
 * This function is called when the user presses Enter on the WiFi settings menu item
 * Applies the configured WiFi settings (mode, SSID, password)
 * @param user_ctx WiFi settings GUI context
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_wifi_settings_action(void *user_ctx);

/**
 * @brief Prepare Snake game GUI function for menu items
 * Creates and shows Snake game screen; disables menu auto-timeout
 * @param self Menu item for the Snake game
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_snake(struct menu_item *self);

/**
 * @brief Post Snake game GUI function for menu items
 * Cleanup function for Snake game screen; restores menu auto-timeout
 * @param self Menu item for the Snake game
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_snake(struct menu_item *self);

/**
 * @brief Input handler for Snake game menu item
 * Handles arrow keys (steer snake) and ENTER (start/restart)
 * @param user_ctx Snake GUI context
 * @param input_event Input event type
 * @param key_code Character code (unused)
 * @return bool true if event was handled, false otherwise
 */
bool keyboard_gui_snake_handle_input(void *user_ctx, input_event_e input_event, char key_code);

/**
 * @brief Snake game user action (start / restart)
 * Called when the user presses ENTER on the Snake menu item
 * @param user_ctx Snake GUI context
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_snake_action(void *user_ctx);

/**
 * @brief Prepare About GUI function for menu items
 * Creates and shows About screen with keyboard information displayed in the center
 * @param self Menu item that displays About information
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_prepare_about(struct menu_item *self);

/**
 * @brief Post About GUI function for menu items
 * Cleanup function for About screen interface
 * @param self Menu item that had About interface
 * @return esp_err_t ESP_OK on success
 */
esp_err_t keyboard_gui_post_about(struct menu_item *self);

/**
 * @brief Prepare/Post functions for the secure password manager screens
 */
esp_err_t keyboard_gui_prepare_passwords_add(struct menu_item *self);
esp_err_t keyboard_gui_prepare_passwords_input(struct menu_item *self);
esp_err_t keyboard_gui_prepare_passwords_delete(struct menu_item *self);

/**
 * @brief Security Key (FIDO/SSH) menu item callbacks.
 */
esp_err_t keyboard_gui_fido_prepare_status(struct menu_item *self);
esp_err_t keyboard_gui_fido_post_status(struct menu_item *self);
esp_err_t keyboard_gui_fido_prepare_toggle(struct menu_item *self);
esp_err_t keyboard_gui_fido_post_toggle(struct menu_item *self);
esp_err_t keyboard_gui_fido_toggle_action(void *user_ctx);
esp_err_t keyboard_gui_fido_prepare_reset(struct menu_item *self);
esp_err_t keyboard_gui_fido_post_reset(struct menu_item *self);
esp_err_t keyboard_gui_fido_reset_action(void *user_ctx);
esp_err_t keyboard_gui_fido_prepare_pin(struct menu_item *self);
esp_err_t keyboard_gui_fido_post_pin(struct menu_item *self);
esp_err_t keyboard_gui_passwords_prepare_picker(struct menu_item *self);
esp_err_t keyboard_gui_post_passwords(struct menu_item *self);

/**
 * @brief Open the password name picker directly (function key entry point)
 */
void keyboard_gui_passwords_open_picker(void);

/**
 * @brief Request opening the password picker from the driver event loop
 */
void keyboard_gui_passwords_request_open(void);

/**
 * @brief Shared input handler and ENTER action for password manager screens
 */
bool keyboard_gui_passwords_handle_input(void *user_ctx, input_event_e input_event, char key_code);
esp_err_t keyboard_gui_passwords_action(void *user_ctx);

/**
 * @brief Notify the password session tracker before a menu navigation.
 *
 * Keeps the vault unlocked while moving between Password screens/submenus and
 * locks it when the Password menu (or direct picker) is left.
 */
void keyboard_gui_passwords_on_menu_navigate(struct menu_item *from,
                                             struct menu_item *to);

/**
 * @brief Let a Password screen consume Escape for inner-step cancellation.
 * @return true when the screen cancelled an inner auth/setup step, false to
 *         allow normal menu navigation.
 */
bool keyboard_gui_passwords_handle_escape(void *user_ctx);

/**
 * @brief Poll async password output completion from the GUI update tick
 */
void keyboard_gui_passwords_poll(void);

/**
 * @brief True while the Input Password screen is waiting for its output worker
 */
bool keyboard_gui_passwords_is_typing(void);