/*
 * SPDX-FileCopyrightText: 2021-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef _BLE_GAP_H_
#define _BLE_GAP_H_

#define HIDD_IDLE_MODE 0x00
#define HIDD_BLE_MODE 0x01
#define HIDD_BT_MODE 0x02
#define HIDD_BTDM_MODE 0x03

#include "esp_err.h"
#include "esp_log.h"

#include "esp_bt.h"
#include "esp_bt_defs.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hid_common.h"
#include "esp_gattc_api.h"
#include "esp_gatt_defs.h"
#include "esp_gap_ble_api.h"
#include "ble_recovery_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ble_gap_set_sec_params(void);
void ble_gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);
/* Start connectable advertising (or request a speed change) through the FSM. */
esp_err_t ble_gap_adv_to_any(const char* adv_name, bool slow);
/*
 * Initialize/deinitialize the pure-C advertising FSM/sequencer adapter.
 * Generation tokens are seeded monotonically across wake/reinit; deinit
 * cancels retry and deferred-action timers and drains any in-flight API call.
 */
esp_err_t ble_gap_recovery_init(void);
void ble_gap_recovery_deinit(void);
/* Connection established: cancel retries, rebind pending op token, restart advertising. */
void ble_gap_notify_connected(void);
/* Unexpected disconnect/auth failure: bounded retry (never for idle shutdown). */
void ble_gap_request_adv_recovery(void);
esp_err_t ble_gap_update_conn_params_for_addr(esp_bd_addr_t bda, bool fast);
esp_err_t ble_clear_all_bonds(void);


#ifdef __cplusplus
}
#endif

#endif /* _BLE_GAP_H_ */