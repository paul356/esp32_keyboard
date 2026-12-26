/*
 * BLE HID GATT attribute permission hardening for HOGP compatibility.
 *
 * The BLE HID transport previously created one HID service per report map
 * rather than a single composite HID service. In the ESP-IDF fork's
 * ble_hidd.c, the HID service declaration is registered READ_ENCRYPTED and
 * input Report CCC writes are registered WRITE_ENCRYPTED, but the remaining
 * HID characteristic values, boot CCC and report reference/descriptor
 * attributes still use plaintext permissions. These are HOGP compatibility
 * gaps that may explain issue #55, where iOS/iPadOS pairs/bonds but key
 * reports are not delivered; iOS behavior has not been verified on hardware.
 *
 * This wrapper upgrades the remaining HID characteristic/descriptor
 * permissions in the attribute table before Bluedroid creates the service,
 * without modifying ESP-IDF itself.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef BLE_HID_SECURITY_H
#define BLE_HID_SECURITY_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_gatts_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True when attr_db creates the HOGP HID primary service (0x1812). */
bool ble_hid_attr_db_is_hid_service(const esp_gatts_attr_db_t *attr_db, uint16_t attr_count);

/* Upgrade remaining HID characteristic values, CCC and report descriptor
 * permissions to encrypted read/write. Characteristic declarations and
 * non-HID attributes are left unchanged. */
void ble_hid_attr_db_encrypt_permissions(esp_gatts_attr_db_t *attr_db, uint16_t attr_count);

#ifdef __cplusplus
}
#endif

#endif /* BLE_HID_SECURITY_H */
