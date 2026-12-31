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
 * Original Work: Copyright 2019 Benjamin Aigner <beni@asterics-foundation.org>
 * Modified by: panhao356@gmail.com
 */

/** @file
 * @brief This file is a wrapper for the BLE-HID example of Espressif.
 */
#include <string.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal_ble.h"
#include "esp_hidd.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_check.h"
#include "ble_gap.h"
#include "layout_service.h"  // Include the layout service header
#include "ble_device.h"
#include "ble_events_prv.h"
#include "nvs_io.h"  // For NVS operations
#include "nvs.h"
#include "function_control.h"
#include "hid_desc.h"
#include "esp32s3/keyboard_report.h"

#define TAG "hal_ble"

#define NVS_NAMESPACE "ble_device"

#define REPORT_LEN 8

uint8_t battery_report[1] = { 0 };
uint8_t key_report[REPORT_LEN] = { 0 };

static esp_hidd_dev_t* hid_dev;
static volatile bool ble_ready = false;
static bool s_ble_deinit_in_progress = false;
/*
 * Sleep-safe only at boot (never initialized) or after a clean teardown.
 * Successful init leaves this false; partial init/failed init cleanup leaves
 * this false until a clean teardown completes.
 */
static volatile bool s_ble_teardown_safe = true;
/* Minimal lifecycle metadata: true while a partial stack may need cleanup. */
static bool s_ble_partial_init = false;
static bool s_ble_controller_inited = false;
static bool s_ble_bluedroid_inited = false;
static SemaphoreHandle_t s_ble_hid_mutex = NULL;
static portMUX_TYPE s_ble_hid_mutex_init = portMUX_INITIALIZER_UNLOCKED;

void ble_hid_lock_init(void)
{
    if (s_ble_hid_mutex != NULL) {
        return;
    }

    SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutex();
    if (mutex == NULL) {
        return;
    }

    taskENTER_CRITICAL(&s_ble_hid_mutex_init);
    if (s_ble_hid_mutex == NULL) {
        s_ble_hid_mutex = mutex;
        mutex = NULL;
    }
    taskEXIT_CRITICAL(&s_ble_hid_mutex_init);

    if (mutex != NULL) {
        vSemaphoreDelete(mutex);
    }
}

bool ble_hid_lock(void)
{
    if (s_ble_hid_mutex == NULL) {
        return false;
    }
    xSemaphoreTakeRecursive(s_ble_hid_mutex, portMAX_DELAY);
    return true;
}

void ble_hid_unlock(void)
{
    if (s_ble_hid_mutex != NULL) {
        xSemaphoreGiveRecursive(s_ble_hid_mutex);
    }
}

// Make hid_dev accessible to other BLE modules
esp_hidd_dev_t* ble_get_hid_dev(void) {
    return hid_dev;
}

bool ble_hid_host_connected(void)
{
    if (!ble_ready || !ble_hid_lock()) {
        return false;
    }
    bool connected = false;
    if (ble_ready && hid_dev != NULL) {
        connected = esp_hidd_dev_connected(hid_dev);
    }
    ble_hid_unlock();
    return connected;
}

static bool ble_hid_begin_deinit(void)
{
    if (!ble_hid_lock()) {
        return false;
    }
    if (s_ble_deinit_in_progress || (!ble_ready && !s_ble_partial_init)) {
        ble_hid_unlock();
        return false;
    }

    ble_ready = false;
    s_ble_partial_init = true;
    s_ble_deinit_in_progress = true;
    ble_hid_unlock();
    return true;
}

esp_err_t ble_hid_send_mouse_report(const uint8_t* report_data, size_t report_len)
{
    if (report_data == NULL || report_len != MOUSE_REPORT_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (ble_ready && hid_dev != NULL && esp_hidd_dev_connected(hid_dev)) {
        uint8_t report[MOUSE_REPORT_LEN];
        memcpy(report, report_data, sizeof(report));
        ret = esp_hidd_dev_input_set(hid_dev, BLE_HID_REPORT_MAP_INDEX, REPORT_ID_MOUSE, report, sizeof(report));
    }

    ble_hid_unlock();
    return ret;
}

esp_err_t ble_hid_set_active_connection(uint16_t conn_id)
{
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (ble_ready && hid_dev != NULL) {
        ret = esp_hidd_dev_set_active_conn(hid_dev, conn_id);
    }
    ble_hid_unlock();
    return ret;
}

esp_err_t ble_hid_get_active_connection(uint16_t* conn_id)
{
    if (conn_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (ble_ready && hid_dev != NULL) {
        ret = esp_hidd_dev_get_active_conn(hid_dev, conn_id);
    }
    ble_hid_unlock();
    return ret;
}

esp_err_t ble_hid_is_broadcast_mode(bool* enabled)
{
    if (enabled == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (ble_ready && hid_dev != NULL) {
        ret = esp_hidd_dev_is_broadcast_mode(hid_dev, enabled);
    }
    ble_hid_unlock();
    return ret;
}

esp_err_t ble_hid_set_broadcast_mode(bool enabled)
{
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (ble_ready && hid_dev != NULL) {
        ret = esp_hidd_dev_set_broadcast_mode(hid_dev, enabled);
    }
    ble_hid_unlock();
    return ret;
}

esp_err_t ble_hid_get_connections(esp_hidd_conn_info_t* conn_list, size_t max_count, size_t* count)
{
    if (conn_list == NULL || count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (ble_ready && hid_dev != NULL) {
        ret = esp_hidd_dev_get_connections(hid_dev, conn_list, max_count, count);
    }
    ble_hid_unlock();
    return ret;
}

static esp_hid_raw_report_map_t report_maps[HID_REPORT_DESC_MAX_NUM];

static esp_hid_device_config_t ble_hid_config = {
    .vendor_id          = 0x16C0,
    .product_id         = 0x05DF,
    .version            = 0x0100,
    .device_name        = "smart_keyboard",
    .manufacturer_name  = "Paradise Lab",
    .serial_number      = "1234567890"
};

static void ble_hidd_event_callback(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_hidd_event_t event = (esp_hidd_event_t)id;
    esp_hidd_event_data_t *param = (esp_hidd_event_data_t *)event_data;

    switch (event) {
    case ESP_HIDD_START_EVENT: {
        break;
    }
    case ESP_HIDD_CONNECT_EVENT: {
        break;
    }
    case ESP_HIDD_PROTOCOL_MODE_EVENT: {
        ESP_LOGI(TAG, "PROTOCOL MODE[%u]: %s", param->protocol_mode.map_index, param->protocol_mode.protocol_mode ? "REPORT" : "BOOT");
        break;
    }
    case ESP_HIDD_CONTROL_EVENT: {
        ESP_LOGI(TAG, "CONTROL[%u]: %sSUSPEND", param->control.map_index, param->control.control ? "EXIT_" : "");
        break;
    }
    case ESP_HIDD_OUTPUT_EVENT: {
        ESP_LOGI(TAG, "OUTPUT[%u]: %8s ID: %2u, Len: %d, Data:", param->output.map_index,
                 esp_hid_usage_str(param->output.usage), param->output.report_id, param->output.length);
        ESP_LOG_BUFFER_HEX(TAG, param->output.data, param->output.length);

        // Set keyboard LED e.g Capslock, Numlock etc...
        if (param->output.report_id == REPORT_ID_KEYBOARD)
        {
            // bufsize should be (at least) 1
            if (param->output.length < 1)
                return;

            uint8_t const kbd_leds = param->output.data[0];
            set_caps_state((kbd_leds & 0x2) != 0);
        }
        break;
    }
    case ESP_HIDD_FEATURE_EVENT: {
        ESP_LOGI(TAG, "FEATURE[%u]: %8s ID: %2u, Len: %d, Data:", param->feature.map_index, esp_hid_usage_str(param->feature.usage), param->feature.report_id, param->feature.length);
        ESP_LOG_BUFFER_HEX(TAG, param->feature.data, param->feature.length);
        break;
    }
    case ESP_HIDD_DISCONNECT_EVENT: {
        const char *reason = esp_hid_disconnect_reason_str(
            esp_hidd_dev_transport_get(param->disconnect.dev),
            param->disconnect.reason);
        ESP_LOGW(TAG, "DISCONNECT: reason=%d (0x%x, %s)",
                 param->disconnect.reason,
                 (unsigned)param->disconnect.reason,
                 reason);
        // Unexpected-disconnect recovery only: idle shutdown has already
        // disabled the recovery FSM, and user-disabled BLE cancels it.
        ble_gap_request_adv_recovery();
        break;
    }
    case ESP_HIDD_STOP_EVENT: {
        ESP_LOGI(TAG, "STOP");
        break;
    }
    default:
        break;
    }
    return;
}

bool is_ble_ready()
{
    return ble_ready;
}

bool ble_is_sleep_safe(void)
{
    return s_ble_teardown_safe;
}

esp_err_t ble_get_connection_count(uint32_t *count)
{
    if (count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *count = 0;

    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!ble_ready || hid_dev == NULL) {
        ble_hid_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    esp_hidd_conn_info_t connections[CONFIG_BT_ACL_CONNECTIONS];
    size_t connected = 0;
    esp_err_t ret = esp_hidd_dev_get_connections(
        hid_dev, connections, CONFIG_BT_ACL_CONNECTIONS, &connected);
    ble_hid_unlock();
    if (ret != ESP_OK) {
        return ret;
    }
    *count = (uint32_t)connected;
    return ESP_OK;
}

esp_err_t ble_set_adv_speed(bool slow)
{
    if (!ble_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *ble_name = get_ble_name();
    return ble_gap_adv_to_any(ble_name, slow);
}

esp_err_t ble_update_conn_params(bool fast)
{
    if (!ble_hid_lock()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!ble_ready || hid_dev == NULL) {
        ble_hid_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    esp_hidd_conn_info_t connections[CONFIG_BT_ACL_CONNECTIONS];
    size_t count = 0;
    esp_err_t ret = esp_hidd_dev_get_connections(
        hid_dev, connections, CONFIG_BT_ACL_CONNECTIONS, &count);
    ble_hid_unlock();
    if (ret != ESP_OK || count == 0) {
        return ret;
    }

    for (size_t i = 0; i < count; i++) {
        ret = ble_gap_update_conn_params_for_addr(connections[i].remote_bda, fast);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to update conn params for connection %zu: %s", i, esp_err_to_name(ret));
        }
    }
    return ESP_OK;
}

/**
 * @brief Intermediary GATTS event handler
 * Routes events between ESP-IDF HID and our custom layout service
 */
void top_gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param)
{
    if (event == ESP_GATTS_CONNECT_EVT && gatts_if == layout_service_get_gatts_if()) {
        // Restart advertising to allow additional connections (only once per physical connection)
        ble_gap_notify_connected();
    }
    if (event == ESP_GATTS_DISCONNECT_EVT) {
        ESP_LOGW(TAG, "GATTS DISCONNECT: conn_id=%u reason=0x%x (%s) bda=" ESP_BD_ADDR_STR,
                 (unsigned)param->disconnect.conn_id,
                 (unsigned)param->disconnect.reason,
                 esp_hid_disconnect_reason_str(ESP_HID_TRANSPORT_BLE, param->disconnect.reason),
                 ESP_BD_ADDR_HEX(param->disconnect.remote_bda));
        // Unexpected-disconnect recovery only; ignored after idle deinit/user disable.
        ble_gap_request_adv_recovery();
    }
    // Check if this is a registration event for our custom service
    if ((event == ESP_GATTS_REG_EVT && param->reg.app_id == LAYOUT_SERVICE_UUID) ||
        (event != ESP_GATTS_REG_EVT && gatts_if != ESP_GATT_IF_NONE && gatts_if == layout_service_get_gatts_if()))
    {
        // Pass to our layout service handler
        ESP_LOGI(TAG, "GATTS event: %d, GATTS interface: %d, to custom", event, gatts_if);
        layout_service_event_handler(event, gatts_if, param);
        return;
    }

    // For all other events, pass to ESP-IDF HID handler
    esp_hidd_gatts_event_handler(event, gatts_if, param);
}

/*
 * CONTROLLER INIT
 * */
static esp_err_t ble_teardown_stack_locked(void);

static esp_err_t init_bt_controller(uint8_t mode)
{
    esp_err_t ret;
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#if CONFIG_IDF_TARGET_ESP32
    bt_cfg.mode = mode;
#endif
    {
        ret = esp_bt_mem_release(ESP_BT_MODE_CLASSIC_BT);
        if (ret) {
            ESP_LOGE(TAG, "esp_bt_controller_mem_release failed: %d", ret);
            return ret;
        }
    }
    ret = esp_bt_controller_init(&bt_cfg);
    if (ret) {
        ESP_LOGE(TAG, "esp_bt_controller_init failed: %d", ret);
        return ret;
    }
    s_ble_controller_inited = true;

    ret = esp_bt_controller_enable(mode);
    if (ret) {
        ESP_LOGE(TAG, "esp_bt_controller_enable failed: %d", ret);
        return ret;
    }

    esp_bluedroid_config_t bluedroid_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
#if (CONFIG_EXAMPLE_SSP_ENABLED == false)
    bluedroid_cfg.ssp_en = false;
#endif
    ret = esp_bluedroid_init_with_cfg(&bluedroid_cfg);
    if (ret) {
        ESP_LOGE(TAG, "esp_bluedroid_init failed: %d", ret);
        return ret;
    }
    s_ble_bluedroid_inited = true;

    ret = esp_bluedroid_enable();
    if (ret) {
        ESP_LOGE(TAG, "esp_bluedroid_enable failed: %d", ret);
        return ret;
    }

    return ret;
}

/** @brief Main init function to start HID interface (C interface)
 * @see hid_ble */
esp_err_t init_ble_device(const char *adv_name)
{
    ble_hid_lock_init();
    if (!ble_hid_lock()) {
        return ESP_ERR_NO_MEM;
    }

    if (ble_ready) {
        ESP_LOGW(TAG, "BLE already initialized");
        ble_hid_unlock();
        return ESP_OK;
    }
    if (s_ble_deinit_in_progress) {
        ESP_LOGW(TAG, "BLE deinitialization in progress");
        ble_hid_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    /*
     * From here the stack may acquire controller/Bluedroid/HID resources.
     * Mark teardown unsafe BEFORE the first acquisition; lock-init/lock
     * failure above can still leave boot state sleep-safe.
     */
    s_ble_teardown_safe = false;
    s_ble_partial_init = true;

    ESP_LOGI(TAG, "setting hid gap, mode:%d", ESP_BT_MODE_BLE);
    esp_err_t ret = init_bt_controller(ESP_BT_MODE_BLE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "init_bt_controller failed: %d", ret);
        goto fail;
    }

    if ((ret = esp_ble_gap_register_callback(ble_gap_event_handler)) != ESP_OK) {
        ESP_LOGE(TAG, "esp_ble_gap_register_callback failed: %d", ret);
        goto fail;
    }

    // Register our intermediary GATTS event handler instead of ESP-IDF's handler directly
    if ((ret = esp_ble_gatts_register_callback(top_gatts_event_handler)) != ESP_OK) {
        ESP_LOGE(TAG, "GATTS register callback failed: %d", ret);
        goto fail;
    }

    ESP_LOGI(TAG, "setting hid service");
    const uint8_t* starts[HID_REPORT_DESC_MAX_NUM];
    size_t len[HID_REPORT_DESC_MAX_NUM];
    int report_num = get_hid_report_desc(starts, len, HID_REPORT_DESC_MAX_NUM);
    if (report_num != 1) {
        ESP_LOGE(TAG, "Expected one composite BLE HID report map, got %d", report_num);
        ret = ESP_ERR_INVALID_STATE;
        goto fail;
    }
    for (int i = 0; i < report_num; i++)
    {
        report_maps[i].data = starts[i];
        report_maps[i].len = len[i];
    }

    ble_hid_config.report_maps = &report_maps[0];
    ble_hid_config.report_maps_len = report_num;
    ret = esp_hidd_dev_init(&ble_hid_config, ESP_HID_TRANSPORT_BLE, ble_hidd_event_callback, &hid_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_hidd_dev_init failed: %d", ret);
        goto fail;
    }

    // Initialize the custom layout service
    ESP_LOGI(TAG, "setting custom service");
    ret = layout_service_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize layout service: %s", esp_err_to_name(ret));
        goto fail;
    }

    // Initialize BLE-specific events and register handlers
    ret = ble_events_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize BLE events: %s", esp_err_to_name(ret));
        goto fail;
    }

    ret = ble_gap_set_sec_params();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set BLE security parameters: %s", esp_err_to_name(ret));
        goto fail;
    }

    ret = ble_gap_recovery_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize BLE advertising recovery: %s", esp_err_to_name(ret));
        goto fail;
    }

    ret = ble_gap_adv_to_any(adv_name, false);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "GAP adv_start failed: %d", ret);
    }

    ESP_LOGI(TAG, "BLE event handlers registered");

    //set log level according to define
    esp_log_level_set(TAG, ESP_LOG_INFO);
    s_ble_partial_init = false;
    ble_ready = true;
    ble_hid_unlock();

    return ESP_OK;

fail:
    {
        esp_err_t cleanup_error = ble_teardown_stack_locked();
        if (cleanup_error != ESP_OK) {
            ESP_LOGE(TAG, "BLE partial-init cleanup failed: %s; sleep blocked until clean teardown",
                     esp_err_to_name(cleanup_error));
        }
    }
    ble_hid_unlock();
    return ret;
}

/** @brief Deinitialize BLE and free resources
 *
 * Shared teardown helper for full deinit and failed/partial init cleanup.
 * Caller must hold the recursive BLE HID lock. Stages run in reverse order and
 * only resources that may have been initialized are touched. Bluedroid and
 * controller progress is confirmed via their status APIs; ESP_ERR_INVALID_STATE
 * is not treated as release unless status confirms UNINITIALIZED/IDLE. A host
 * failure keeps retry metadata and skips controller teardown. The first real
 * error is preserved. Sleep-safety becomes true only when cleanup is clean.
 *
 * @return ESP_OK on clean teardown, first real error otherwise
 */
static esp_err_t ble_teardown_record_error(esp_err_t first_error, esp_err_t error)
{
    return (first_error == ESP_OK) ? error : first_error;
}

static esp_err_t ble_teardown_stack_locked(void)
{
    esp_err_t first_error = ESP_OK;
    esp_err_t ret;

    // Cancel advertising recovery (and any pending retry/action timers) first.
    // Idle power shutdown / init cleanup must never schedule retries.
    ble_gap_recovery_deinit();

    // Stop advertising if any BLE stack stage was reached. ESP_ERR_INVALID_STATE
    // here means no advertising is active (already stopped), which is safe.
    if (s_ble_controller_inited || s_ble_bluedroid_inited || hid_dev != NULL) {
        ret = esp_ble_gap_stop_advertising();
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Failed to stop advertising: %s", esp_err_to_name(ret));
            first_error = ble_teardown_record_error(first_error, ret);
        }
    }

    // Deinitialize HID device while holding the BLE HID lock so no sender or
    // queued event handler can observe a freed HID handle. Clear the pointer
    // only after the HID transport confirms release.
    if (hid_dev != NULL) {
        ret = esp_hidd_dev_deinit(hid_dev);
        if (ret == ESP_OK) {
            hid_dev = NULL;
        } else {
            ESP_LOGE(TAG, "Failed to deinit HID device: %s", esp_err_to_name(ret));
            first_error = ble_teardown_record_error(first_error, ret);
        }
    }

    // Note: layout_service and ble_events don't have deinit functions yet
    // If they are added in the future, call them here

    // Disable and deinitialize Bluedroid stack if it was initialized. Status
    // must confirm release before clearing the retry flag or touching the
    // controller; any real/invalid-state failure keeps retry metadata.
    if (s_ble_bluedroid_inited) {
        esp_bluedroid_status_t bd_status = esp_bluedroid_get_status();
        if (bd_status == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
            s_ble_bluedroid_inited = false;
        } else {
            bool disable_ok = true;
            if (bd_status == ESP_BLUEDROID_STATUS_ENABLED ||
                bd_status == ESP_BLUEDROID_STATUS_DISABLING) {
                ret = esp_bluedroid_disable();
                bd_status = esp_bluedroid_get_status();
                if (ret != ESP_OK) {
                    ESP_LOGE(TAG, "esp_bluedroid_disable failed: %s", esp_err_to_name(ret));
                    first_error = ble_teardown_record_error(first_error, ret);
                    disable_ok = false;
                } else if (bd_status != ESP_BLUEDROID_STATUS_INITIALIZED) {
                    ESP_LOGE(TAG, "esp_bluedroid_disable left status %d", (int)bd_status);
                    first_error = ble_teardown_record_error(first_error, ESP_ERR_INVALID_STATE);
                    disable_ok = false;
                }
            }
            if (disable_ok && bd_status == ESP_BLUEDROID_STATUS_INITIALIZED) {
                ret = esp_bluedroid_deinit();
                bd_status = esp_bluedroid_get_status();
                if (ret != ESP_OK) {
                    ESP_LOGE(TAG, "esp_bluedroid_deinit failed: %s", esp_err_to_name(ret));
                    first_error = ble_teardown_record_error(first_error, ret);
                }
                if (bd_status == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
                    s_ble_bluedroid_inited = false;
                } else {
                    ESP_LOGE(TAG, "esp_bluedroid_deinit left status %d", (int)bd_status);
                    if (ret == ESP_OK) {
                        first_error = ble_teardown_record_error(first_error, ESP_ERR_INVALID_STATE);
                    }
                }
            }
        }
    }

    // Controller teardown is dependency-gated on the Bluedroid host being released.
    if (!s_ble_bluedroid_inited) {
        // Disable and deinitialize BT controller if it was initialized. Clear
        // the retry flag only after controller status confirms IDLE.
        if (s_ble_controller_inited) {
            esp_bt_controller_status_t ctrl_status = esp_bt_controller_get_status();
            if (ctrl_status == ESP_BT_CONTROLLER_STATUS_IDLE) {
                s_ble_controller_inited = false;
            } else {
                bool disable_ok = true;
                if (ctrl_status == ESP_BT_CONTROLLER_STATUS_ENABLED) {
                    ret = esp_bt_controller_disable();
                    ctrl_status = esp_bt_controller_get_status();
                    if (ret != ESP_OK) {
                        ESP_LOGE(TAG, "esp_bt_controller_disable failed: %s", esp_err_to_name(ret));
                        first_error = ble_teardown_record_error(first_error, ret);
                        disable_ok = false;
                    } else if (ctrl_status != ESP_BT_CONTROLLER_STATUS_INITED) {
                        ESP_LOGE(TAG, "esp_bt_controller_disable left status %d", (int)ctrl_status);
                        first_error = ble_teardown_record_error(first_error, ESP_ERR_INVALID_STATE);
                        disable_ok = false;
                    }
                }
                if (disable_ok && ctrl_status == ESP_BT_CONTROLLER_STATUS_INITED) {
                    ret = esp_bt_controller_deinit();
                    ctrl_status = esp_bt_controller_get_status();
                    if (ret != ESP_OK) {
                        ESP_LOGE(TAG, "esp_bt_controller_deinit failed: %s", esp_err_to_name(ret));
                        first_error = ble_teardown_record_error(first_error, ret);
                    }
                    if (ctrl_status == ESP_BT_CONTROLLER_STATUS_IDLE) {
                        s_ble_controller_inited = false;
                    } else {
                        ESP_LOGE(TAG, "esp_bt_controller_deinit left status %d", (int)ctrl_status);
                        if (ret == ESP_OK) {
                            first_error = ble_teardown_record_error(first_error, ESP_ERR_INVALID_STATE);
                        }
                    }
                }
            }
        }
    } else {
        ESP_LOGW(TAG, "Skipping controller teardown: Bluedroid host still initialized");
        if (first_error == ESP_OK) {
            first_error = ESP_ERR_INVALID_STATE;
        }
    }

    if (first_error == ESP_OK) {
        s_ble_partial_init = false;
        s_ble_teardown_safe = true;
    } else {
        s_ble_partial_init = true;
        s_ble_teardown_safe = false;
    }
    return first_error;
}

esp_err_t deinit_ble_device(void)
{
    ble_hid_lock_init();
    if (!ble_hid_begin_deinit()) {
        ESP_LOGW(TAG, "BLE not initialized, nothing to deinit");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Deinitializing BLE device");

    // BLE delivery is already suppressed (ble_ready=false): clear mouse state and
    // flush any release to the remaining old route without posting BLE events.
    keyboard_mouse_lock();
    keyboard_mouse_release_locked();
    keyboard_mouse_unlock();

    if (!ble_hid_lock()) {
        ESP_LOGE(TAG, "BLE HID lock unavailable during deinit");
        s_ble_deinit_in_progress = false;
        s_ble_partial_init = true;
        s_ble_teardown_safe = false;
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t first_error = ble_teardown_stack_locked();
    s_ble_deinit_in_progress = false;
    ble_hid_unlock();

    if (first_error == ESP_OK) {
        ESP_LOGI(TAG, "BLE device deinitialized");
    } else {
        ESP_LOGW(TAG, "BLE device deinit incomplete (first error: %s); sleep blocked until clean teardown",
                 esp_err_to_name(first_error));
    }

    return first_error;
}
