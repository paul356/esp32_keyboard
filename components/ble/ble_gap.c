/*
 * SPDX-FileCopyrightText: 2021-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>
#include <stdbool.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "ble_gap.h"
#include "hal_ble.h"
#include "esp_bt_device.h"
#include "esp_timer.h"
#include "function_control.h"

static const char *TAG = "BLE_GAP";

#define SIZEOF_ARRAY(a) (sizeof(a)/sizeof(*a))

static const char *ble_gap_evt_names[] = { "ADV_DATA_SET_COMPLETE", "SCAN_RSP_DATA_SET_COMPLETE", "SCAN_PARAM_SET_COMPLETE", "SCAN_RESULT", "ADV_DATA_RAW_SET_COMPLETE", "SCAN_RSP_DATA_RAW_SET_COMPLETE", "ADV_START_COMPLETE", "SCAN_START_COMPLETE", "AUTH_CMPL", "KEY", "SEC_REQ", "PASSKEY_NOTIF", "PASSKEY_REQ", "OOB_REQ", "LOCAL_IR", "LOCAL_ER", "NC_REQ", "ADV_STOP_COMPLETE", "SCAN_STOP_COMPLETE", "SET_STATIC_RAND_ADDR", "UPDATE_CONN_PARAMS", "SET_PKT_LENGTH_COMPLETE", "SET_LOCAL_PRIVACY_COMPLETE", "REMOVE_BOND_DEV_COMPLETE", "CLEAR_BOND_DEV_COMPLETE", "GET_BOND_DEV_COMPLETE", "READ_RSSI_COMPLETE", "UPDATE_WHITELIST_COMPLETE"};
static const char *bt_gap_evt_names[] = { "DISC_RES", "DISC_STATE_CHANGED", "RMT_SRVCS", "RMT_SRVC_REC", "AUTH_CMPL", "PIN_REQ", "CFM_REQ", "KEY_NOTIF", "KEY_REQ", "READ_RSSI_DELTA"};
static const char *ble_addr_type_names[] = {"PUBLIC", "RANDOM", "RPA_PUBLIC", "RPA_RANDOM"};

static ble_passkey_callback passkey_callback = NULL;
static void *passkey_callback_arg = NULL;

static esp_ble_adv_params_t hidd_adv_params = {
    .adv_int_min        = 0x50,
    .adv_int_max        = 0xA0,
    .adv_type           = ADV_TYPE_IND,
    .own_addr_type      = BLE_ADDR_TYPE_PUBLIC,
    .channel_map        = ADV_CHNL_ALL,
    .adv_filter_policy  = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

static esp_err_t ble_gap_config_adv_data(const char* adv_name);

static ble_adv_recovery_state_t s_adv_state;
static SemaphoreHandle_t s_adv_mutex;
static SemaphoreHandle_t s_api_mutex;
static esp_timer_handle_t s_adv_timer;
static bool s_gap_ready;
static bool s_config_in_flight;
static bool s_start_api_pending;
static bool s_start_in_flight;
static bool s_stop_restart;
static bool s_stop_in_flight;
static bool s_desired_slow;
static bool s_applied_slow;
static uint32_t s_config_generation;
static uint32_t s_start_generation;
static char s_adv_name[64];

static void ble_adv_lock(void)
{
    if (s_adv_mutex != NULL) {
        xSemaphoreTakeRecursive(s_adv_mutex, portMAX_DELAY);
    }
}

static void ble_adv_unlock(void)
{
    if (s_adv_mutex != NULL) {
        xSemaphoreGiveRecursive(s_adv_mutex);
    }
}

/*
 * Serialises BLE API calls (timer task) against stack teardown (deinit) without
 * waiting for BTC event callbacks, which only take s_adv_mutex for state.
 */
static void ble_adv_api_lock(void)
{
    if (s_api_mutex != NULL) {
        xSemaphoreTakeRecursive(s_api_mutex, portMAX_DELAY);
    }
}

static void ble_adv_api_unlock(void)
{
    if (s_api_mutex != NULL) {
        xSemaphoreGiveRecursive(s_api_mutex);
    }
}

static void ble_gap_apply_adv_params_locked(void)
{
    if (s_desired_slow) {
        hidd_adv_params.adv_int_min = 0x320; // 500ms
        hidd_adv_params.adv_int_max = 0x640; // 1s
    } else {
        hidd_adv_params.adv_int_min = 0x50;  // 50ms
        hidd_adv_params.adv_int_max = 0xA0;  // 100ms
    }
}

static void ble_adv_schedule_timer_locked(uint32_t delay_ms)
{
    if (!s_gap_ready || s_adv_timer == NULL) {
        return;
    }

    esp_timer_stop(s_adv_timer);

    uint64_t timeout_us = (uint64_t)delay_ms * 1000ULL;
    if (timeout_us == 0) {
        timeout_us = 1000ULL;
    }

    esp_err_t ret = esp_timer_start_once(s_adv_timer, timeout_us);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to schedule advertising timer: %s", esp_err_to_name(ret));
    }
}

static void ble_adv_schedule_failure_retry_locked(void)
{
    s_config_in_flight = false;
    s_start_api_pending = false;
    s_start_in_flight = false;

    if (!is_ble_enabled()) {
        ble_adv_recovery_cancel(&s_adv_state);
        if (s_adv_timer != NULL) {
            esp_timer_stop(s_adv_timer);
        }
        return;
    }

    uint32_t delay_ms = 0;
    if (ble_adv_recovery_start_failed(&s_adv_state, &delay_ms)) {
        ESP_LOGW(TAG, "Advertising start failed; retry in %lu ms (attempt %lu/%u)",
                 (unsigned long)delay_ms,
                 (unsigned long)s_adv_state.retry_attempt,
                 (unsigned)BLE_ADV_RETRY_MAX_ATTEMPTS);
        ble_adv_schedule_timer_locked(delay_ms);
    }
}

static void ble_adv_timer_cb(void *arg)
{
    (void)arg;

    enum {
        ADV_OP_NONE = 0,
        ADV_OP_STOP,
        ADV_OP_START,
        ADV_OP_CONFIG,
    } op = ADV_OP_NONE;
    esp_ble_adv_params_t adv_params = { 0 };
    char adv_name[sizeof(s_adv_name)] = { 0 };

    // Hold the API mutex across the BLE API call, but never across s_adv_mutex.
    ble_adv_api_lock();
    ble_adv_lock();
    if (!s_gap_ready || !is_ble_enabled()) {
        ble_adv_unlock();
        ble_adv_api_unlock();
        return;
    }

    if (s_adv_state.retry_scheduled &&
        ble_adv_recovery_timer_expired(&s_adv_state)) {
        ESP_LOGI(TAG, "Advertising recovery retry %lu/%u starting",
                 (unsigned long)s_adv_state.retry_attempt,
                 (unsigned)BLE_ADV_RETRY_MAX_ATTEMPTS);
    }

    if (s_stop_restart && s_adv_state.adv_active && !s_stop_in_flight) {
        s_stop_in_flight = true;
        op = ADV_OP_STOP;
    } else if (s_stop_restart && !s_adv_state.adv_active) {
        s_stop_restart = false;
        ble_adv_recovery_request_start(&s_adv_state);
    }

    if (op == ADV_OP_NONE && s_start_api_pending) {
        s_start_api_pending = false;
        s_start_in_flight = true;
        s_start_generation = s_adv_state.generation;
        ble_gap_apply_adv_params_locked();
        adv_params = hidd_adv_params;
        op = ADV_OP_START;
    } else if (op == ADV_OP_NONE && s_adv_state.start_pending && !s_config_in_flight) {
        s_config_in_flight = true;
        s_config_generation = s_adv_state.generation;
        snprintf(adv_name, sizeof(adv_name), "%s", s_adv_name);
        op = ADV_OP_CONFIG;
    }

    ble_adv_unlock();

    if (op == ADV_OP_STOP) {
        esp_err_t ret = esp_ble_gap_stop_advertising();
        if (ret != ESP_OK) {
            if (ret == ESP_ERR_INVALID_STATE) {
                ESP_LOGD(TAG, "Advertising already stopped; restarting");
            } else {
                ESP_LOGW(TAG, "Failed to stop advertising for restart: %s", esp_err_to_name(ret));
            }
            ble_adv_lock();
            s_stop_in_flight = false;
            s_stop_restart = false;
            s_config_in_flight = false;
            s_start_api_pending = false;
            s_start_in_flight = false;
            ble_adv_recovery_note_stopped(&s_adv_state);
            if (ble_adv_recovery_request_start(&s_adv_state)) {
                ble_adv_schedule_timer_locked(1);
            }
            ble_adv_unlock();
        }
        // On success wait for ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT to restart.
    } else if (op == ADV_OP_START) {
        esp_err_t ret = esp_ble_gap_start_advertising(&adv_params);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to start advertising: %s", esp_err_to_name(ret));
            ble_adv_lock();
            if (s_gap_ready) {
                ble_adv_schedule_failure_retry_locked();
            }
            ble_adv_unlock();
        }
    } else if (op == ADV_OP_CONFIG) {
        esp_err_t ret = ble_gap_config_adv_data(adv_name);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to configure advertising data: %s", esp_err_to_name(ret));
            ble_adv_lock();
            if (s_gap_ready) {
                ble_adv_schedule_failure_retry_locked();
            }
            ble_adv_unlock();
        }
    }

    ble_adv_api_unlock();
}

esp_err_t ble_gap_recovery_init(void)
{
    if (s_adv_mutex == NULL) {
        s_adv_mutex = xSemaphoreCreateRecursiveMutex();
        if (s_adv_mutex == NULL) {
            ESP_LOGE(TAG, "Failed to create advertising state mutex");
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_api_mutex == NULL) {
        s_api_mutex = xSemaphoreCreateRecursiveMutex();
        if (s_api_mutex == NULL) {
            ESP_LOGE(TAG, "Failed to create advertising API mutex");
            return ESP_ERR_NO_MEM;
        }
    }

    if (s_adv_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = ble_adv_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "ble_adv_recover",
        };
        esp_err_t ret = esp_timer_create(&args, &s_adv_timer);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create advertising timer: %s", esp_err_to_name(ret));
            return ret;
        }
    }

    ble_adv_lock();
    ble_adv_recovery_init(&s_adv_state);
    s_gap_ready = true;
    s_config_in_flight = false;
    s_start_api_pending = false;
    s_start_in_flight = false;
    s_stop_restart = false;
    s_stop_in_flight = false;
    s_desired_slow = false;
    s_applied_slow = false;
    s_config_generation = 0;
    s_start_generation = 0;
    s_adv_name[0] = '\0';
    ble_adv_unlock();

    return ESP_OK;
}

void ble_gap_recovery_deinit(void)
{
    if (s_adv_mutex == NULL) {
        return;
    }

    ble_adv_lock();
    s_gap_ready = false;
    ble_adv_recovery_cancel(&s_adv_state);
    s_config_in_flight = false;
    s_start_api_pending = false;
    s_start_in_flight = false;
    s_stop_restart = false;
    s_stop_in_flight = false;
    esp_timer_handle_t timer = s_adv_timer;
    s_adv_timer = NULL;
    ble_adv_unlock();

    // Drain any BLE API call already running in the timer task.
    ble_adv_api_lock();
    ble_adv_api_unlock();

    if (timer != NULL) {
        bool deleted = false;
        for (int attempt = 0; attempt < 3 && !deleted; attempt++) {
            esp_err_t stop_ret = esp_timer_stop(timer);
            if (stop_ret != ESP_OK && stop_ret != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "Failed to stop advertising timer: %s", esp_err_to_name(stop_ret));
            }

            esp_err_t del_ret = esp_timer_delete(timer);
            if (del_ret == ESP_OK) {
                deleted = true;
            } else if (del_ret == ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "Advertising timer still armed; retrying delete (%d/3)", attempt + 1);
            } else {
                ESP_LOGE(TAG, "Failed to delete advertising timer: %s", esp_err_to_name(del_ret));
                break;
            }
        }
        if (!deleted) {
            ESP_LOGE(TAG, "Advertising timer cleanup failed; timer resources may leak");
        }
    }
}

void ble_gap_notify_connected(void)
{
    if (s_adv_mutex == NULL) {
        return;
    }

    ble_adv_lock();
    if (!s_gap_ready || !is_ble_enabled()) {
        ble_adv_unlock();
        return;
    }

    ble_adv_recovery_on_connect(&s_adv_state);

    // Rebind any still-pending config/start operation to the new generation so
    // its completion is accepted, while older stale completions are rejected.
    if (s_adv_state.start_pending) {
        if (s_config_in_flight) {
            s_config_generation = s_adv_state.generation;
        }
        if (s_start_in_flight) {
            s_start_generation = s_adv_state.generation;
        }
    }

    if (!s_stop_in_flight) {
        s_stop_restart = false;
    }

    // Restart advertising so additional hosts can connect (idempotent).
    if (!s_adv_state.start_pending && !s_stop_in_flight &&
        ble_adv_recovery_request_start(&s_adv_state)) {
        ble_adv_schedule_timer_locked(1);
    }
    ble_adv_unlock();
}

void ble_gap_request_adv_recovery(void)
{
    if (s_adv_mutex == NULL) {
        return;
    }

    ble_adv_lock();
    if (!s_gap_ready) {
        ble_adv_unlock();
        return;
    }
    if (!is_ble_enabled()) {
        // User disabled BLE: stop pending recovery advertising.
        ble_adv_recovery_cancel(&s_adv_state);
        s_config_in_flight = false;
        s_start_api_pending = false;
        s_start_in_flight = false;
        s_stop_restart = false;
        s_stop_in_flight = false;
        if (s_adv_timer != NULL) {
            esp_timer_stop(s_adv_timer);
        }
        ble_adv_unlock();
        return;
    }

    uint32_t delay_ms = 0;
    if (ble_adv_recovery_request_retry(&s_adv_state, &delay_ms)) {
        ESP_LOGI(TAG, "BLE advertising stopped; restarting in %lu ms (attempt %lu/%u)",
                 (unsigned long)delay_ms,
                 (unsigned long)s_adv_state.retry_attempt,
                 (unsigned)BLE_ADV_RETRY_MAX_ATTEMPTS);
        ble_adv_schedule_timer_locked(delay_ms);
    }
    ble_adv_unlock();
}

void ble_gap_set_passkey_callback(ble_passkey_callback callback, void* arg)
{
    passkey_callback = callback;
    passkey_callback_arg = arg;
}

const char *ble_addr_type_str(esp_ble_addr_type_t ble_addr_type)
{
    if (ble_addr_type > BLE_ADDR_TYPE_RPA_RANDOM) {
        return "UNKNOWN";
    }
    return ble_addr_type_names[ble_addr_type];
}

const char *ble_gap_evt_str(uint8_t event)
{
    if (event >= SIZEOF_ARRAY(ble_gap_evt_names)) {
        return "UNKNOWN";
    }
    return ble_gap_evt_names[event];
}

const char *bt_gap_evt_str(uint8_t event)
{
    if (event >= SIZEOF_ARRAY(bt_gap_evt_names)) {
        return "UNKNOWN";
    }
    return bt_gap_evt_names[event];
}

static const char *esp_ble_key_type_str(esp_ble_key_type_t key_type)
{
    const char *key_str = NULL;
    switch (key_type) {
    case ESP_LE_KEY_NONE:
        key_str = "ESP_LE_KEY_NONE";
        break;
    case ESP_LE_KEY_PENC:
        key_str = "ESP_LE_KEY_PENC";
        break;
    case ESP_LE_KEY_PID:
        key_str = "ESP_LE_KEY_PID";
        break;
    case ESP_LE_KEY_PCSRK:
        key_str = "ESP_LE_KEY_PCSRK";
        break;
    case ESP_LE_KEY_PLK:
        key_str = "ESP_LE_KEY_PLK";
        break;
    case ESP_LE_KEY_LLK:
        key_str = "ESP_LE_KEY_LLK";
        break;
    case ESP_LE_KEY_LENC:
        key_str = "ESP_LE_KEY_LENC";
        break;
    case ESP_LE_KEY_LID:
        key_str = "ESP_LE_KEY_LID";
        break;
    case ESP_LE_KEY_LCSRK:
        key_str = "ESP_LE_KEY_LCSRK";
        break;
    default:
        key_str = "INVALID BLE KEY TYPE";
        break;

    }
    return key_str;
}

/*
 * BLE GAP
 * */
void ble_gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    switch (event) {
    /*
     * ADVERTISEMENT
     * */
    case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT:
        ESP_LOGV(TAG, "BLE GAP ADV_DATA_SET_COMPLETE");
        ble_adv_lock();
        if (s_gap_ready && s_adv_state.start_pending && s_config_in_flight &&
            s_config_generation == s_adv_state.generation) {
            if (param->adv_data_cmpl.status == ESP_BT_STATUS_SUCCESS) {
                s_config_in_flight = false;
                s_start_api_pending = true;
                ble_adv_schedule_timer_locked(1);
            } else {
                ESP_LOGW(TAG, "BLE GAP ADV_DATA_SET failed: status=%d",
                         (int)param->adv_data_cmpl.status);
                ble_adv_schedule_failure_retry_locked();
            }
        } else {
            ESP_LOGD(TAG, "Ignoring stale ADV_DATA_SET_COMPLETE");
        }
        ble_adv_unlock();
        break;

    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
        ESP_LOGV(TAG, "BLE GAP ADV_START_COMPLETE status=%d",
                 (int)param->adv_start_cmpl.status);
        ble_adv_lock();
        if (s_gap_ready && s_adv_state.start_pending && s_start_in_flight &&
            s_start_generation == s_adv_state.generation) {
            if (param->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS) {
                ESP_LOGI(TAG, "BLE advertising started");
                s_start_in_flight = false;
                ble_adv_recovery_note_active(&s_adv_state);
                s_config_in_flight = false;
                s_start_api_pending = false;
                s_applied_slow = s_desired_slow;
            } else {
                ESP_LOGW(TAG, "BLE GAP ADV_START failed: status=%d",
                         (int)param->adv_start_cmpl.status);
                ble_adv_schedule_failure_retry_locked();
            }
        } else {
            ESP_LOGD(TAG, "Ignoring stale ADV_START_COMPLETE");
        }
        ble_adv_unlock();
        break;

    case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
        ESP_LOGV(TAG, "BLE GAP ADV_STOP_COMPLETE status=%d",
                 (int)param->adv_stop_cmpl.status);
        ble_adv_lock();
        if (s_gap_ready && (s_stop_in_flight || s_stop_restart)) {
            s_stop_in_flight = false;
            s_stop_restart = false;
            s_config_in_flight = false;
            s_start_api_pending = false;
            s_start_in_flight = false;
            ble_adv_recovery_note_stopped(&s_adv_state);
            // Restart connectable advertising with the new parameters.
            if (ble_adv_recovery_request_start(&s_adv_state)) {
                ble_adv_schedule_timer_locked(1);
            }
        } else {
            ESP_LOGD(TAG, "Ignoring unsolicited ADV_STOP_COMPLETE");
        }
        ble_adv_unlock();
        break;

    /*
     * AUTHENTICATION
     * */
    case ESP_GAP_BLE_AUTH_CMPL_EVT:
        if (!param->ble_security.auth_cmpl.success) {
            // if AUTH ERROR,hid maybe don't work.
            ESP_LOGE(TAG, "BLE GAP AUTH ERROR: 0x%x", param->ble_security.auth_cmpl.fail_reason);
            if (passkey_callback) {
                passkey_callback(passkey_callback_arg, PASSKEY_FAILURE, param->ble_security.auth_cmpl.bd_addr);
            }

            // Schedule connectable advertising recovery with bounded backoff.
            ble_gap_request_adv_recovery();
        } else {
            ESP_LOGI(TAG, "BLE GAP AUTH SUCCESS");
            if (passkey_callback) {
                passkey_callback(passkey_callback_arg, PASSKEY_SUCCESS, param->ble_security.auth_cmpl.bd_addr);
            }
        }

        break;

    case ESP_GAP_BLE_KEY_EVT: //shows the ble key info share with peer device to the user.
        ESP_LOGI(TAG, "BLE GAP KEY type = %s", esp_ble_key_type_str(param->ble_security.ble_key.key_type));
        break;

    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT: // ESP_IO_CAP_OUT
        // The app will receive this evt when the IO has Output capability and the peer device IO has Input capability.
        // Show the passkey number to the user to input it in the peer device.
        ESP_LOGI(TAG, "BLE GAP PASSKEY_NOTIF passkey:%"PRIu32, param->ble_security.key_notif.passkey);
        //esp_ble_passkey_reply(param->ble_security.ble_notif.bda, true, 123456);
        break;

    case ESP_GAP_BLE_NC_REQ_EVT: // ESP_IO_CAP_IO
        // The app will receive this event when the IO has DisplayYesNO capability and the peer device IO also has DisplayYesNo capability.
        // show the passkey number to the user to confirm it with the number displayed by peer device.
        ESP_LOGI(TAG, "BLE GAP NC_REQ passkey:%"PRIu32, param->ble_security.key_notif.passkey);
        esp_ble_confirm_reply(param->ble_security.key_notif.bd_addr, true);
        break;

    case ESP_GAP_BLE_PASSKEY_REQ_EVT: // ESP_IO_CAP_IN
        // The app will receive this evt when the IO has Input capability and the peer device IO has Output capability.
        // See the passkey number on the peer device and send it back.
        ESP_LOGI(TAG, "BLE GAP PASSKEY_REQ");
        //esp_ble_passkey_reply(param->ble_security.ble_req.bd_addr, true, 123456);
        if (passkey_callback) {
            passkey_callback(passkey_callback_arg, PASSKEY_CHALLENGE, param->ble_security.ble_req.bd_addr);
        }
        break;

    case ESP_GAP_BLE_SEC_REQ_EVT:
        ESP_LOGI(TAG, "BLE GAP SEC_REQ");
        // Send the positive(true) security response to the peer device to accept the security request.
        // If not accept the security request, should send the security response with negative(false) accept value.
        esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
        break;

    default:
        ESP_LOGV(TAG, "BLE GAP EVENT %s", ble_gap_evt_str(event));
        break;
    }
}

esp_err_t ble_gap_set_sec_params(void)
{
    esp_err_t ret;

    esp_ble_auth_req_t auth_req = ESP_LE_AUTH_REQ_SC_MITM_BOND;
    //esp_ble_io_cap_t iocap = ESP_IO_CAP_OUT;//you have to enter the key on the host
    esp_ble_io_cap_t iocap = ESP_IO_CAP_IN;//you have to enter the key on the device
    //esp_ble_io_cap_t iocap = ESP_IO_CAP_IO;//you have to agree that key matches on both
    //esp_ble_io_cap_t iocap = ESP_IO_CAP_NONE;//device is not capable of input or output, insecure
    uint8_t init_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t rsp_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t key_size = 16; //the key size should be 7~16 bytes
    //uint32_t passkey = 27784280; //ESP_IO_CAP_OUT

    if ((ret = esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth_req, 1)) != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_security_param AUTHEN_REQ_MODE failed: %d", ret);
        return ret;
    }

    if ((ret = esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, 1)) != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_security_param IOCAP_MODE failed: %d", ret);
        return ret;
    }

    if ((ret = esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &init_key, 1)) != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_security_param SET_INIT_KEY failed: %d", ret);
        return ret;
    }

    if ((ret = esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rsp_key, 1)) != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_security_param SET_RSP_KEY failed: %d", ret);
        return ret;
    }

    if ((ret = esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size, 1)) != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_security_param MAX_KEY_SIZE failed: %d", ret);
        return ret;
    }

    /*if ((ret = esp_ble_gap_set_security_param(ESP_BLE_SM_SET_STATIC_PASSKEY, &passkey, sizeof(uint32_t))) != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_security_param SET_STATIC_PASSKEY failed: %d", ret);
        return ret;
    }*/

    return ret;
}

static esp_err_t ble_gap_config_adv_data(const char* adv_name)
{
    static const uint8_t hidd_service_uuid128[] = {
        0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, 0x12, 0x18, 0x00, 0x00,
    };

    static esp_ble_adv_data_t ble_adv_data = {
        .set_scan_rsp = false,
        .include_name = true,
        .include_txpower = true,
        .min_interval = 0x0010, //slave connection min interval, Time = min_interval * 1.25 msec = 20ms
        .max_interval = 0x0020, //slave connection max interval, Time = max_interval * 1.25 msec = 40ms
        .appearance = ESP_HID_APPEARANCE_KEYBOARD,
        .manufacturer_len = 0,
        .p_manufacturer_data =  NULL,
        .service_data_len = 0,
        .p_service_data = NULL,
        .service_uuid_len = sizeof(hidd_service_uuid128),
        .p_service_uuid = (uint8_t *)hidd_service_uuid128,
        .flag = 0x6,
    };

    esp_err_t ret = esp_ble_gap_set_device_name(adv_name);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GAP set_device_name failed: %d", ret);
        return ret;
    }

    if ((ret = esp_ble_gap_config_adv_data(&ble_adv_data)) != ESP_OK) {
        ESP_LOGE(TAG, "GAP config_adv_data failed: %d", ret);
        return ret;
    }

    return ESP_OK;
}

esp_err_t ble_gap_adv_to_any(const char* adv_name, bool slow)
{
    if (s_adv_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    ble_adv_lock();
    if (!s_gap_ready || !is_ble_enabled()) {
        ble_adv_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    if (adv_name != NULL && adv_name[0] != '\0') {
        snprintf(s_adv_name, sizeof(s_adv_name), "%s", adv_name);
    }
    s_desired_slow = slow;

    if (s_adv_state.adv_active) {
        if (s_applied_slow == slow) {
            // Already advertising with the requested interval: idempotent no-op.
            ble_adv_unlock();
            return ESP_OK;
        }
        if (!s_stop_in_flight) {
            // Stop first, then restart from ADV_STOP_COMPLETE_EVT.
            s_stop_restart = true;
            ble_adv_schedule_timer_locked(1);
        }
        ble_adv_unlock();
        return ESP_OK;
    }

    if (s_adv_state.start_pending || s_adv_state.retry_scheduled) {
        // Pending config/start/retry will use the updated desired interval.
        ble_adv_unlock();
        return ESP_OK;
    }

    if (ble_adv_recovery_request_start(&s_adv_state)) {
        // Deferred to the timer task so BLE event handlers stay non-blocking.
        ble_adv_schedule_timer_locked(1);
    }
    ble_adv_unlock();
    return ESP_OK;
}

esp_err_t ble_gap_update_conn_params_for_addr(esp_bd_addr_t bda, bool fast)
{
    esp_ble_conn_update_params_t params = {
        .latency  = 0,
    };
    if (fast) {
        params.min_int = 0x10;   // 20ms
        params.max_int = 0x20;   // 40ms
        params.timeout = 0xC8;   // 2000ms supervision timeout
    } else {
        params.min_int = 0x50;   // 100ms
        params.max_int = 0xA0;   // 200ms
        params.timeout = 0x1F4;  // 5000ms supervision timeout
    }
    memcpy(params.bda, bda, ESP_BD_ADDR_LEN);
    return esp_ble_gap_update_conn_params(&params);
}

esp_err_t ble_clear_all_bonds(void)
{
    int dev_num = esp_ble_get_bond_device_num();

    if (dev_num < 0) {
        ESP_LOGE(TAG, "Failed to get bonded device number");
        return ESP_FAIL;
    }

    if (dev_num == 0) {
        ESP_LOGI(TAG, "No bonded devices to clear");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Clearing %d bonded device(s)", dev_num);

    esp_ble_bond_dev_t *dev_list = (esp_ble_bond_dev_t *)malloc(sizeof(esp_ble_bond_dev_t) * dev_num);
    if (!dev_list) {
        ESP_LOGE(TAG, "Failed to allocate memory for bonded device list");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = esp_ble_get_bond_device_list(&dev_num, dev_list);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get bonded device list: %s", esp_err_to_name(ret));
        free(dev_list);
        return ret;
    }

    // Remove each bonded device
    for (int i = 0; i < dev_num; i++) {
        ret = esp_ble_remove_bond_device(dev_list[i].bd_addr);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to remove bond device %d: %s", i, esp_err_to_name(ret));
        } else {
            ESP_LOGI(TAG, "Removed bonded device %d: " ESP_BD_ADDR_STR,
                     i, ESP_BD_ADDR_HEX(dev_list[i].bd_addr));
        }
    }

    free(dev_list);
    ESP_LOGI(TAG, "Successfully cleared all bonded devices");

    return ESP_OK;
}
