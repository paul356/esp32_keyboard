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
#include "ble_adv_sequencer.h"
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

static ble_adv_sequencer_t s_adv_seq;
static SemaphoreHandle_t s_adv_mutex;
static SemaphoreHandle_t s_api_mutex;
static esp_timer_handle_t s_retry_timer;
static esp_timer_handle_t s_action_timer;
static bool s_gap_ready;
static bool s_retry_timer_armed;
static bool s_action_timer_armed;
static uint64_t s_retry_timer_token;
static uint64_t s_adv_generation_seed;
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
    if (s_adv_seq.fsm.applied_adv_slow) {
        hidd_adv_params.adv_int_min = 0x320; // 500ms
        hidd_adv_params.adv_int_max = 0x640; // 1s
    } else {
        hidd_adv_params.adv_int_min = 0x50;  // 50ms
        hidd_adv_params.adv_int_max = 0xA0;  // 100ms
    }
}

static void ble_adv_stop_retry_timer_locked(void)
{
    if (s_retry_timer != NULL) {
        esp_timer_stop(s_retry_timer);
    }
    s_retry_timer_armed = false;
}

static void ble_adv_stop_action_timer_locked(void)
{
    if (s_action_timer != NULL) {
        esp_timer_stop(s_action_timer);
    }
    s_action_timer_armed = false;
}

static void ble_adv_arm_retry_timer_locked(uint64_t delay_ms)
{
    if (!s_gap_ready || s_retry_timer == NULL) {
        return;
    }

    uint64_t delay_us = delay_ms * 1000ULL;
    if (delay_us == 0) {
        delay_us = 1000ULL;
    }

    s_retry_timer_token = s_adv_seq.fsm.generation;
    ble_adv_stop_retry_timer_locked();
    esp_err_t ret = esp_timer_start_once(s_retry_timer, delay_us);
    if (ret == ESP_OK) {
        s_retry_timer_armed = true;
    } else {
        ESP_LOGE(TAG, "Failed to schedule advertising retry timer: %s", esp_err_to_name(ret));
    }
}

/* Deferred controller operations use a dedicated timer, never the retry timer. */
static void ble_adv_kick_action_timer_locked(void)
{
    if (!s_gap_ready || s_action_timer == NULL || s_action_timer_armed) {
        return;
    }
    if (!ble_adv_seq_deferred_pending(&s_adv_seq)) {
        return;
    }

    esp_err_t ret = esp_timer_start_once(s_action_timer, 1000ULL);
    if (ret == ESP_OK) {
        s_action_timer_armed = true;
    } else {
        ESP_LOGE(TAG, "Failed to schedule advertising action timer: %s", esp_err_to_name(ret));
    }
}

static void ble_adv_apply_actions_locked(uint32_t actions)
{
    if (actions & BLE_ADV_ACTION_CANCEL_RETRY_TIMER) {
        ble_adv_stop_retry_timer_locked();
    }
    if (actions & BLE_ADV_ACTION_ARM_RETRY_TIMER) {
        ESP_LOGI(TAG, "Advertising recovery retry scheduled in %lu ms (attempt %lu/%u)",
                 (unsigned long)s_adv_seq.fsm.retry_delay_ms,
                 (unsigned long)s_adv_seq.fsm.retry_attempt,
                 (unsigned)BLE_ADV_RETRY_MAX_ATTEMPTS);
        ble_adv_arm_retry_timer_locked(s_adv_seq.fsm.retry_delay_ms);
    }
    if (actions & (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
                   BLE_ADV_ACTION_START_ADVERTISING |
                   BLE_ADV_ACTION_STOP_ADVERTISING)) {
        ble_adv_kick_action_timer_locked();
    }
}

static uint32_t ble_adv_dispatch_event_locked(ble_adv_event_t event,
                                              uint64_t token,
                                              bool adv_slow)
{
    ble_adv_event_data_t ev = {
        .event = event,
        .token = token,
        .adv_slow = adv_slow,
    };
    return ble_adv_seq_event(&s_adv_seq, &ev);
}

/* Retry timer exists only in RETRY_WAIT; lost/duplicate callbacks are no-ops. */
static void ble_adv_retry_timer_cb(void *arg)
{
    (void)arg;

    ble_adv_lock();
    s_retry_timer_armed = false;
    if (!s_gap_ready || !is_ble_enabled()) {
        ble_adv_unlock();
        return;
    }

    uint64_t token = s_retry_timer_token;
    uint32_t actions = ble_adv_seq_retry_expired(&s_adv_seq, token);
    if (actions == 0) {
        ble_adv_unlock();
        return;
    }

    ESP_LOGI(TAG, "Advertising recovery retry %lu/%u starting",
             (unsigned long)s_adv_seq.fsm.retry_attempt,
             (unsigned)BLE_ADV_RETRY_MAX_ATTEMPTS);
    ble_adv_apply_actions_locked(actions);
    ble_adv_unlock();
}

/*
 * Dedicated action timer. It claims the pending deferred op atomically under
 * s_adv_mutex; a duplicate/kicked callback that loses the claim is a no-op.
 */
static void ble_adv_action_timer_cb(void *arg)
{
    (void)arg;

    ble_adv_op_t op = BLE_ADV_OP_NONE;
    uint64_t op_token = 0;
    uint64_t op_id = 0;
    esp_ble_adv_params_t adv_params = { 0 };
    char adv_name[sizeof(s_adv_name)] = { 0 };

    // Hold the API mutex across BLE API calls, but never across s_adv_mutex.
    ble_adv_api_lock();
    ble_adv_lock();
    s_action_timer_armed = false;
    if (!s_gap_ready || !is_ble_enabled()) {
        ble_adv_unlock();
        ble_adv_api_unlock();
        return;
    }

    if (!ble_adv_seq_take_deferred_op(&s_adv_seq, &op, &op_token, &op_id)) {
        ble_adv_unlock();
        ble_adv_api_unlock();
        return;
    }
    (void)op_token;

    switch (op) {
    case BLE_ADV_OP_CONFIG:
        snprintf(adv_name, sizeof(adv_name), "%s", s_adv_name);
        break;
    case BLE_ADV_OP_START:
        ble_gap_apply_adv_params_locked();
        adv_params = hidd_adv_params;
        break;
    case BLE_ADV_OP_STOP:
    case BLE_ADV_OP_NONE:
    default:
        break;
    }

    ble_adv_unlock();

    esp_err_t ret = ESP_OK;
    if (op == BLE_ADV_OP_STOP) {
        ret = esp_ble_gap_stop_advertising();
        if (ret == ESP_ERR_INVALID_STATE) {
            ESP_LOGD(TAG, "Advertising already stopped; restarting");
        } else if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to stop advertising for restart: %s", esp_err_to_name(ret));
        }
    } else if (op == BLE_ADV_OP_START) {
        ret = esp_ble_gap_start_advertising(&adv_params);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to start advertising: %s", esp_err_to_name(ret));
        }
    } else if (op == BLE_ADV_OP_CONFIG) {
        ret = ble_gap_config_adv_data(adv_name);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to configure advertising data: %s", esp_err_to_name(ret));
        }
    }

    if (op != BLE_ADV_OP_NONE && ret != ESP_OK) {
        ble_adv_lock();
        if (s_gap_ready) {
            uint32_t actions = 0;
            if (ble_adv_seq_sync_fail(&s_adv_seq, op, op_id, &actions)) {
                ble_adv_apply_actions_locked(actions);
            } else {
                ESP_LOGD(TAG, "Ignoring stale advertising controller failure");
            }
        }
        ble_adv_unlock();
    }
    // On success wait for the corresponding ESP_GAP_BLE_*_COMPLETE_EVT.

    ble_adv_api_unlock();
}

static void ble_adv_delete_timer(esp_timer_handle_t timer, const char *name)
{
    if (timer == NULL) {
        return;
    }

    bool deleted = false;
    for (int attempt = 0; attempt < 3 && !deleted; attempt++) {
        esp_err_t stop_ret = esp_timer_stop(timer);
        if (stop_ret != ESP_OK && stop_ret != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Failed to stop %s timer: %s", name, esp_err_to_name(stop_ret));
        }

        esp_err_t del_ret = esp_timer_delete(timer);
        if (del_ret == ESP_OK) {
            deleted = true;
        } else if (del_ret == ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "%s timer still armed; retrying delete (%d/3)", name, attempt + 1);
        } else {
            ESP_LOGE(TAG, "Failed to delete %s timer: %s", name, esp_err_to_name(del_ret));
            break;
        }
    }
    if (!deleted) {
        ESP_LOGE(TAG, "%s timer cleanup failed; timer resources may leak", name);
    }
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

    if (s_retry_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = ble_adv_retry_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "ble_adv_retry",
        };
        esp_err_t ret = esp_timer_create(&args, &s_retry_timer);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create advertising retry timer: %s", esp_err_to_name(ret));
            return ret;
        }
    }
    if (s_action_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = ble_adv_action_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "ble_adv_action",
        };
        esp_err_t ret = esp_timer_create(&args, &s_action_timer);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create advertising action timer: %s", esp_err_to_name(ret));
            return ret;
        }
    }

    ble_adv_lock();
    s_retry_timer_armed = false;
    s_action_timer_armed = false;
    s_retry_timer_token = 0;
    ble_adv_seq_init(&s_adv_seq, s_adv_generation_seed);
    uint32_t actions = ble_adv_dispatch_event_locked(BLE_ADV_EVT_INIT, 0, false);
    s_adv_generation_seed = s_adv_seq.fsm.generation;
    s_gap_ready = true;
    s_adv_name[0] = '\0';
    ble_adv_apply_actions_locked(actions);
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
    (void)ble_adv_dispatch_event_locked(BLE_ADV_EVT_DEINIT, 0, false);
    if (s_adv_seq.fsm.generation != 0u) {
        s_adv_generation_seed = s_adv_seq.fsm.generation;
    }
    ble_adv_stop_retry_timer_locked();
    ble_adv_stop_action_timer_locked();
    s_retry_timer_token = 0;
    esp_timer_handle_t retry_timer = s_retry_timer;
    esp_timer_handle_t action_timer = s_action_timer;
    s_retry_timer = NULL;
    s_action_timer = NULL;
    ble_adv_unlock();

    // Drain any BLE API call already running in the action timer task.
    ble_adv_api_lock();
    ble_adv_api_unlock();

    ble_adv_delete_timer(retry_timer, "advertising retry");
    ble_adv_delete_timer(action_timer, "advertising action");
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

    uint32_t actions = ble_adv_dispatch_event_locked(BLE_ADV_EVT_CONNECTED, 0, false);
    ble_adv_apply_actions_locked(actions);
    ble_adv_unlock();
}

void ble_gap_request_adv_recovery(void)
{
    if (s_adv_mutex == NULL) {
        return;
    }

    ble_adv_lock();
    if (!s_gap_ready) {
        // Idle shutdown/deinit has already disabled the recovery FSM.
        ble_adv_unlock();
        return;
    }
    if (!is_ble_enabled()) {
        // User disabled BLE: cancel pending recovery advertising.
        uint32_t actions = ble_adv_dispatch_event_locked(BLE_ADV_EVT_USER_DISABLE, 0, false);
        ble_adv_apply_actions_locked(actions);
        ble_adv_unlock();
        return;
    }

    uint32_t actions = ble_adv_dispatch_event_locked(BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false);
    ble_adv_apply_actions_locked(actions);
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
    case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT: {
        ESP_LOGV(TAG, "BLE GAP ADV_DATA_SET_COMPLETE");
        bool status_ok = (param->adv_data_cmpl.status == ESP_BT_STATUS_SUCCESS);
        if (!status_ok) {
            ESP_LOGW(TAG, "BLE GAP ADV_DATA_SET failed: status=%d",
                     (int)param->adv_data_cmpl.status);
        }
        uint32_t actions = 0;
        ble_adv_lock();
        if (s_gap_ready &&
            ble_adv_seq_async_done(&s_adv_seq, BLE_ADV_OP_CONFIG, status_ok, &actions)) {
            ble_adv_apply_actions_locked(actions);
        } else {
            ESP_LOGD(TAG, "Ignoring stale or duplicate ADV_DATA_SET_COMPLETE");
        }
        ble_adv_unlock();
        break;
    }

    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT: {
        ESP_LOGV(TAG, "BLE GAP ADV_START_COMPLETE status=%d",
                 (int)param->adv_start_cmpl.status);
        bool status_ok = (param->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS);
        if (!status_ok) {
            ESP_LOGW(TAG, "BLE GAP ADV_START failed: status=%d",
                     (int)param->adv_start_cmpl.status);
        }
        uint32_t actions = 0;
        ble_adv_lock();
        if (s_gap_ready &&
            ble_adv_seq_async_done(&s_adv_seq, BLE_ADV_OP_START, status_ok, &actions)) {
            if (status_ok && s_adv_seq.fsm.state == BLE_ADV_STATE_ADVERTISING) {
                ESP_LOGI(TAG, "BLE advertising started");
            }
            ble_adv_apply_actions_locked(actions);
        } else {
            ESP_LOGD(TAG, "Ignoring stale or duplicate ADV_START_COMPLETE");
        }
        ble_adv_unlock();
        break;
    }

    case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT: {
        ESP_LOGV(TAG, "BLE GAP ADV_STOP_COMPLETE status=%d",
                 (int)param->adv_stop_cmpl.status);
        bool status_ok = (param->adv_stop_cmpl.status == ESP_BT_STATUS_SUCCESS);
        if (!status_ok) {
            ESP_LOGW(TAG, "BLE GAP ADV_STOP failed: status=%d",
                     (int)param->adv_stop_cmpl.status);
        }
        uint32_t actions = 0;
        ble_adv_lock();
        if (s_gap_ready &&
            ble_adv_seq_async_done(&s_adv_seq, BLE_ADV_OP_STOP, status_ok, &actions)) {
            ble_adv_apply_actions_locked(actions);
        } else {
            ESP_LOGD(TAG, "Ignoring stale or unsolicited ADV_STOP_COMPLETE");
        }
        ble_adv_unlock();
        break;
    }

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
            // No-op during idle shutdown/deinit or when user disabled BLE.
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

    uint32_t actions = ble_adv_dispatch_event_locked(BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, slow);

    // Initial/wake start from STOPPED: request connectable advertising.
    if (s_adv_seq.fsm.state == BLE_ADV_STATE_STOPPED) {
        actions |= ble_adv_dispatch_event_locked(BLE_ADV_EVT_REQUEST_START, 0, false);
    }

    ble_adv_apply_actions_locked(actions);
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
