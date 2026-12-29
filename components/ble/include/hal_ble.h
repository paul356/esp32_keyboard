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
#ifndef _HAL_BLE_H_
#define _HAL_BLE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <esp_err.h>
#include "esp_gap_ble_api.h"
#include "esp_hidd.h"

// Forward declaration
struct esp_hidd_dev_s;

enum passkey_event_e {
    PASSKEY_CHALLENGE = 0,  // Passkey challenge event
    PASSKEY_FAILURE,        // Passkey failure event
    PASSKEY_SUCCESS,        // Passkey success event
};

typedef void (*ble_passkey_callback)(void* arg, enum passkey_event_e event, esp_bd_addr_t bd_addr);

/** @brief Initialize BLE device and start HID interface
 *
 * Initializes the BT controller, Bluedroid stack, HID device, and custom services.
 * Can be called multiple times safely (will return immediately if already initialized).
 *
 * @param adv_name The advertising name for the BLE device
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t init_ble_device(const char *adv_name);

/** @brief Deinitialize BLE device and free resources
 *
 * Properly shuts down the BLE stack to allow dynamic on/off control. Also
 * accepts cleanup of a failed/partial initialization even when BLE was never
 * fully ready. Can be called multiple times safely (returns ESP_OK with nothing
 * to do at boot/never-initialized state).
 * All available teardown stages are attempted in reverse order; Bluedroid and
 * controller release is confirmed through their status APIs before retry
 * metadata is cleared or lower stages run. The first real error is returned;
 * partial teardown keeps retry metadata and ble_is_sleep_safe() false.
 *
 * @return ESP_OK on clean teardown, first real error code on partial teardown
 */
esp_err_t deinit_ble_device(void);

/** @brief Set passkey callback for BLE pairing
 *
 * Registers a callback function to handle passkey events during BLE pairing.
 *
 * @param callback The callback function to handle passkey events
 * @param arg User-defined argument passed to the callback
 */
void ble_gap_set_passkey_callback(ble_passkey_callback callback, void* arg);

/** @brief Check if BLE is initialized and ready
 *
 * Returns the initialization status of the BLE device.
 *
 * @return true if BLE is initialized and ready, false otherwise
 */
bool is_ble_ready(void);

/** @brief Check whether BLE is safe to enter light sleep
 *
 * Sleep-safe only at boot (BLE never initialized/attempted) or after a clean
 * teardown/deinit completed with every stage succeeding. False while BLE is
 * initialized (including after a successful init or re-init) and after any
 * partial/failed init or deinit cleanup. A successful init requires a later
 * clean deinit before light sleep is allowed; failed init attempts run shared
 * cleanup and remain unsafe unless that cleanup completes cleanly.
 */
bool ble_is_sleep_safe(void);

/** @brief Get the HID device handle
 *
 * Returns the esp_hidd_dev_t handle for accessing connection information.
 *
 * @return esp_hidd_dev_t* pointer, or NULL if BLE is not initialized
 */
struct esp_hidd_dev_s* ble_get_hid_dev(void);

/** @brief Whether the BLE HID stack is ready and an active host is connected
 *
 * Serialized with BLE lifecycle/route changes. Fails closed (false) if the
 * BLE HID lock is unavailable, the stack is not ready, there is no HID device,
 * or esp_hidd_dev_connected() reports no active connection.
 */
bool ble_hid_host_connected(void);

/** @brief Send a packed mouse report synchronously to the active BLE route
 *
 * The report uses HID report ID 2 (`REPORT_ID_MOUSE`). Delivery is serialized
 * with BLE init/deinit and connection-route changes.
 */
esp_err_t ble_hid_send_mouse_report(const uint8_t* report_data, size_t report_len);

/** @brief Serialized BLE HID route operations used by report-target changes */
esp_err_t ble_hid_set_active_connection(uint16_t conn_id);
esp_err_t ble_hid_get_active_connection(uint16_t* conn_id);
esp_err_t ble_hid_is_broadcast_mode(bool* enabled);
esp_err_t ble_hid_set_broadcast_mode(bool enabled);
esp_err_t ble_hid_get_connections(esp_hidd_conn_info_t* conn_list, size_t max_count, size_t* count);

/** @brief Get the number of active BLE connections
 *
 * Fails closed: a non-ESP_OK return means "connections unknown". This count
 * is informational only; battery long-idle power policy still deinitializes
 * BLE even when connections are active or unknown.
 *
 * @param count Output for the number of active BLE connections
 * @return ESP_OK on success, error code if BLE is not ready or the query fails
 */
esp_err_t ble_get_connection_count(uint32_t *count);

/** @brief Set BLE advertising speed
 *
 * Reconfigures and restarts BLE advertising with either fast or slow interval.
 * Fast: 50-100ms (for initial connection/discovery)
 * Slow: 500-1000ms (for idle battery SHORT profile while still discoverable)
 * Battery long idle deinitializes BLE instead of keeping slow advertising alive.
 *
 * @param slow true for slow advertising (power saving), false for fast
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE if BLE not initialized
 */
esp_err_t ble_set_adv_speed(bool slow);

/** @brief Update BLE connection parameters for all active connections
 *
 * Requests connection interval update for every connected device.
 * Fast: 20-40ms (active typing)
 * Slow: 100-200ms (battery SHORT idle; battery LONG deinitializes BLE instead)
 *
 * @param fast true for fast parameters (active use), false for slow (idle)
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE if BLE not initialized
 */
esp_err_t ble_update_conn_params(bool fast);

#endif /* _HAL_BLE_H_ */
