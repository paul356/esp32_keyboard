/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 * Copyright 2018 Gal Zaidenstein.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "driver/touch_pad.h"
#include "esp_timer.h"
#include "esp_sleep.h"
#include "esp_pm.h"
#include "tusb.h"
#include "matrix_config.h"
#include "function_control.h"
#include "keyboard_gui.h"
#include "hid_desc.h"
#include "fido_usb.h"
#include "fido_service.h"
#include "password_manager.h"
#include "quantum.h"

//MK32 functions
#include "matrix.h"
#include "layout_store.h"
#include "esp32s3/keyboard_report.h"
#include "action_layer.h"
#include "wait.h"
#include "host.h"
#include "miscs.h"
#include "memory_debug.h"
#include "drv_loop.h"
#include "led_ctrl.h"
#include "idle_detection.h"
#include "keymap_server.h"
#include "boot_gate_policy.h"

extern void wifi_init_softap(void);
extern void rtc_matrix_deinit(void);

#define TAG "main"

/* Wait for USB enumeration before enabling high-current peripherals on USB power.
 * USB 2.0 permits only a small unconfigured current budget; 2 s covers normal
 * host enumeration while letting charge-only/charger boot fall back quickly. */
#define USB_BOOT_ENUM_TIMEOUT_MS 2000u

static bool password_output_ready(void *ctx)
{
    (void)ctx;
    return keyboard_report_output_ready();
}

static bool password_type_to_host(const char *password, void *ctx)
{
    (void)ctx;
    target_conn_e target = get_report_target();
    if (!keyboard_report_target_ready(target)) {
        return false;
    }

    keyboard_gui_set_input_bypass(true);
    keyboard_report_output_begin();
    send_string(password);
    bool sent = keyboard_report_output_end();
    keyboard_gui_set_input_bypass(false);
    if (!sent) {
        return false;
    }

    /* Best-effort post check: a disconnect or target change mid-typing must
     * be reported as failure rather than claiming success. */
    return get_report_target() == target && keyboard_report_target_ready(target);
}

static int32_t encoder_last_pos;
static bool pos_inited = false;

static boot_gate_state_t s_boot_gate_state;
static bool s_boot_initialized = false;
static bool s_usb_boot_waiting = false;
static int64_t s_usb_wait_start_us = 0;

//How to handle key reports
static void detect_user_actions(void)
{
    // Do not process key actions before deferred peripherals are initialized;
    // actions such as function keys can start WiFi/BLE or alter LEDs.
    if (s_boot_initialized) {
        keyboard_task();
    }

    // Set the initial encoder position
    if (!pos_inited) {
        encoder_last_pos = miscs_encoder_get_position();
        pos_inited = true;
    }

    int32_t curr_pos = miscs_encoder_get_position();
    if (curr_pos != encoder_last_pos) {
        encoder_last_pos = curr_pos;
        if (s_boot_initialized) {
            miscs_encoder_direction_t encoder_direct = miscs_encoder_get_direction();
            if (encoder_direct == MISCS_ENCODER_CW) {
                keyboard_gui_post_input_event_isr(INPUT_EVENT_ENCODER_CW, 0);
            } else if (encoder_direct == MISCS_ENCODER_CCW) {
                keyboard_gui_post_input_event_isr(INPUT_EVENT_ENCODER_CCW, 0);
            }
        }

        idle_detection_reset();
    }
}

static void init_led_and_gui(void)
{
    esp_err_t ret = led_ctrl_init();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to initialize led ctrl: %s", esp_err_to_name(ret));
    }
    log_memory_usage("After led_ctrl_init");

    ESP_ERROR_CHECK(keyboard_gui_init());
    log_memory_usage("After keyboard_gui_init");
}

static void init_saved_state_and_services(void)
{
    ESP_ERROR_CHECK(restore_saved_state());
    log_memory_usage("After restore_saved_state");

    if (is_wifi_enabled()) {
        ESP_ERROR_CHECK(start_file_server());
        log_memory_usage("After start_file_server");
    }

    // Run idle detection init after all deferred peripherals/services so its
    // activity clock starts only once boot initialization is complete.
    idle_detection_init();
}

static void try_complete_usb_boot(void)
{
    if (!s_usb_boot_waiting) {
        return;
    }

    int64_t now_us = esp_timer_get_time();
    uint64_t elapsed_us = (now_us >= s_usb_wait_start_us)
                              ? (uint64_t)(now_us - s_usb_wait_start_us)
                              : 0u;
    bool usb_powered = miscs_is_usb_powered();
    bool usb_ready = tud_ready() && tud_mounted();

    boot_gate_input_t input = {
        .usb_powered = usb_powered,
        .usb_ready = usb_ready,
        .elapsed_ms = elapsed_us / 1000u,
        .timeout_ms = USB_BOOT_ENUM_TIMEOUT_MS,
    };

    boot_gate_action_t action = boot_gate_evaluate(&s_boot_gate_state, &input);
    switch (action) {
        case BOOT_GATE_WAIT:
            return;
        case BOOT_GATE_ALREADY:
            ESP_LOGE(TAG, "Boot gate invariant violated: deferred init already marked; forcing initialization");
            break;
        case BOOT_GATE_INITIALIZE:
            break;
        case BOOT_GATE_ERROR:
        default:
            ESP_LOGE(TAG, "Boot gate evaluation failed: action=%d; forcing initialization", (int)action);
            break;
    }

    if (!usb_powered) {
        ESP_LOGI(TAG, "USB power removed while waiting; initializing deferred peripherals");
    } else if (usb_ready) {
        ESP_LOGI(TAG, "USB enumerated and configured; initializing deferred peripherals");
    } else {
        ESP_LOGI(TAG, "USB enumeration timed out after %u ms; initializing deferred peripherals",
                 (unsigned)USB_BOOT_ENUM_TIMEOUT_MS);
    }

    init_led_and_gui();
    init_saved_state_and_services();

    s_boot_initialized = true;
    s_usb_boot_waiting = false;
    log_memory_usage("Keyboard initialization complete");
}

// for test only
void test_miscs(void)
{
    bool usb_powered = miscs_is_usb_powered();
    ESP_LOGI(TAG, "USB Powered: %s", usb_powered ? "Yes" : "No");
    bool charging = miscs_is_battery_charging();
    ESP_LOGI(TAG, "Battery Charging: %s", charging ? "Yes" : "No");
    uint8_t battery_percentage = 0;
    esp_err_t ret = miscs_get_battery_percentage(&battery_percentage, false);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Battery Percentage: %u%%", battery_percentage);
    } else {
        ESP_LOGE(TAG, "Failed to get battery percentage: %s", esp_err_to_name(ret));
    }
    uint32_t encoder_pos = miscs_encoder_get_position();
    ESP_LOGI(TAG, "Encoder Position: %ld", encoder_pos);
    miscs_encoder_direction_t encoder_direct = miscs_encoder_get_direction();
    switch (encoder_direct) {
        case MISCS_ENCODER_CW:
            ESP_LOGI(TAG, "Encoder Direction: Clockwise");
            break;
        case MISCS_ENCODER_CCW:
            ESP_LOGI(TAG, "Encoder Direction: Counter-Clockwise");
            break;
        case MISCS_ENCODER_STOPPED:
            ESP_LOGI(TAG, "Encoder Direction: Stopped");
            break;
    }
}

void app_main()
{
    esp_err_t ret;

    // Log initial memory state
    log_memory_usage("INITIAL STATE");

    ESP_ERROR_CHECK(drv_loop_init());

    // Initialize NVS.
    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    log_memory_usage("After NVS flash init");

    /* Register the FIDO UI backend and initialize U2F storage/worker before
     * any keyboard_gui_init() (both battery and USB boot paths). */
    ESP_ERROR_CHECK(fido_service_init());

    (void)register_keyboard_reporter();
    password_manager_init();
    password_manager_set_output_ready_callback(password_output_ready, NULL);
    password_manager_set_output_callback(password_type_to_host, NULL);
    log_memory_usage("After keyboard reporter registration");

    fido_usb_init();
    /* fido_usb_init() zero-initializes the CTAPHID engine, so attach the U2F
     * handler afterwards and before USB HID is enabled. */
    fido_service_attach_usb();
    enable_usb_hid();
    log_memory_usage("After USB HID enable");

    // Initialize miscs
    ret = miscs_init();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to initialize miscs: %s", esp_err_to_name(ret));
    }
    log_memory_usage("After miscs_init");

    bool usb_powered = miscs_is_usb_powered();
    ESP_LOGI(TAG, "Power source: %s", usb_powered ? "USB" : "Battery");

    // Battery-powered boot keeps the original startup order and never waits for USB.
    if (!usb_powered) {
        init_led_and_gui();
    }

    matrix_setup();
    log_memory_usage("After matrix_setup");

    matrix_init();
    log_memory_usage("After matrix_init");

    default_layer_set(0x1);
    log_memory_usage("After default_layer_set");

    // Load layouts from nvs (if found)
    nvs_load_layouts();
    log_memory_usage("After nvs_load_layouts");

    if (!usb_powered) {
        init_saved_state_and_services();
        s_boot_initialized = true;
    } else {
        s_usb_boot_waiting = true;
        s_usb_wait_start_us = esp_timer_get_time();
        ESP_LOGI(TAG, "USB powered: waiting up to %u ms for USB enumeration before initializing deferred peripherals",
                 (unsigned)USB_BOOT_ENUM_TIMEOUT_MS);
    }

    if (s_boot_initialized) {
        log_memory_usage("Keyboard initialization complete");
    } else {
        log_memory_usage("Low-current initialization complete; deferred initialization pending USB enumeration");
    }

    uint32_t count = 0;
    while (1) {
        detect_user_actions();

        if (s_usb_boot_waiting) {
            try_complete_usb_boot();
        }

        fido_usb_tick((uint32_t)(esp_timer_get_time() / 1000));

        if (s_boot_initialized && ((count++) % 200) == 0) {
            // Process power management based on idle state
            pwr_mgmt_process();
            //uint8_t percentage;
            //miscs_get_battery_percentage(&percentage, true);
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
