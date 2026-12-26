/*
 * BLE HID GATT attribute permission hardening.
 *
 * See ble_hid_security.h for the rationale.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_gatt_defs.h"
#include "esp_gatts_api.h"
#include "ble_hid_security.h"

#define TAG "ble_hid_security"

static uint16_t read_uuid16(const uint8_t *uuid)
{
    return (uint16_t)((uint16_t)uuid[0] | ((uint16_t)uuid[1] << 8));
}

bool ble_hid_attr_db_is_hid_service(const esp_gatts_attr_db_t *attr_db, uint16_t attr_count)
{
    if (attr_db == NULL || attr_count == 0) {
        return false;
    }

    const esp_attr_desc_t *service = &attr_db[0].att_desc;
    if (service->uuid_length != ESP_UUID_LEN_16 || service->uuid_p == NULL ||
        service->length != sizeof(uint16_t) || service->value == NULL) {
        return false;
    }

    return read_uuid16(service->uuid_p) == ESP_GATT_UUID_PRI_SERVICE &&
           read_uuid16(service->value) == ESP_GATT_UUID_HID_SVC;
}

static bool is_hid_characteristic_value(uint16_t uuid)
{
    switch (uuid) {
    case ESP_GATT_UUID_HID_INFORMATION:
    case ESP_GATT_UUID_HID_REPORT_MAP:
    case ESP_GATT_UUID_HID_CONTROL_POINT:
    case ESP_GATT_UUID_HID_REPORT:
    case ESP_GATT_UUID_HID_PROTO_MODE:
    case ESP_GATT_UUID_HID_BT_KB_INPUT:
    case ESP_GATT_UUID_HID_BT_KB_OUTPUT:
    case ESP_GATT_UUID_HID_BT_MOUSE_INPUT:
    case ESP_GATT_UUID_RPT_REF_DESCR:
    case ESP_GATT_UUID_EXT_RPT_REF_DESCR:
    case ESP_GATT_UUID_CHAR_CLIENT_CONFIG:
        return true;
    default:
        return false;
    }
}

static uint16_t encrypt_perm(uint16_t perm)
{
    uint16_t encrypted = perm;
    if (perm & ESP_GATT_PERM_READ) {
        encrypted &= (uint16_t)~ESP_GATT_PERM_READ;
        encrypted |= ESP_GATT_PERM_READ_ENCRYPTED;
    }
    if (perm & ESP_GATT_PERM_WRITE) {
        encrypted &= (uint16_t)~ESP_GATT_PERM_WRITE;
        encrypted |= ESP_GATT_PERM_WRITE_ENCRYPTED;
    }
    return encrypted;
}

void ble_hid_attr_db_encrypt_permissions(esp_gatts_attr_db_t *attr_db, uint16_t attr_count)
{
    if (attr_db == NULL) {
        return;
    }

    for (uint16_t i = 0; i < attr_count; i++) {
        esp_attr_desc_t *attr = &attr_db[i].att_desc;
        if (attr->uuid_length != ESP_UUID_LEN_16 || attr->uuid_p == NULL) {
            continue;
        }
        if (is_hid_characteristic_value(read_uuid16(attr->uuid_p))) {
            attr->perm = encrypt_perm(attr->perm);
        }
    }
}

esp_err_t __real_esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *gatts_attr_db,
                                               esp_gatt_if_t gatts_if,
                                               uint16_t max_nb_attr,
                                               uint8_t srvc_inst_id);

esp_err_t __wrap_esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *gatts_attr_db,
                                               esp_gatt_if_t gatts_if,
                                               uint16_t max_nb_attr,
                                               uint8_t srvc_inst_id)
{
    const esp_gatts_attr_db_t *attr_db = gatts_attr_db;
    esp_gatts_attr_db_t *patched = NULL;

    if (ble_hid_attr_db_is_hid_service(gatts_attr_db, max_nb_attr)) {
        patched = (esp_gatts_attr_db_t *)malloc(sizeof(*patched) * max_nb_attr);
        if (patched != NULL) {
            memcpy(patched, gatts_attr_db, sizeof(*patched) * max_nb_attr);
            ble_hid_attr_db_encrypt_permissions(patched, max_nb_attr);
            attr_db = patched;
        } else {
            ESP_LOGW(TAG, "Failed to allocate HID attribute table; keeping original permissions");
        }
    }

    esp_err_t ret = __real_esp_ble_gatts_create_attr_tab(attr_db, gatts_if, max_nb_attr, srvc_inst_id);
    free(patched);
    return ret;
}
