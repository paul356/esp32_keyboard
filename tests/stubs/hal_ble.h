#ifndef TEST_STUB_HAL_BLE_H
#define TEST_STUB_HAL_BLE_H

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

#endif
