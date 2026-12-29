#ifndef TEST_STUB_HAL_BLE_H
#define TEST_STUB_HAL_BLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef uint8_t esp_bd_addr_t[6];

enum passkey_event_e {
    PASSKEY_CHALLENGE = 0,
    PASSKEY_FAILURE,
    PASSKEY_SUCCESS,
};

typedef void (*ble_passkey_callback)(void *arg, enum passkey_event_e event,
                                     esp_bd_addr_t bd_addr);

void ble_gap_set_passkey_callback(ble_passkey_callback callback, void *arg);

esp_err_t init_ble_device(const char *adv_name);
esp_err_t deinit_ble_device(void);
bool is_ble_ready(void);
bool ble_is_sleep_safe(void);
bool ble_hid_host_connected(void);
esp_err_t ble_hid_send_mouse_report(const uint8_t *report_data, size_t report_len);
esp_err_t ble_hid_set_active_connection(uint16_t conn_id);
esp_err_t ble_hid_is_broadcast_mode(bool *enabled);
esp_err_t ble_hid_set_broadcast_mode(bool enabled);

#endif
