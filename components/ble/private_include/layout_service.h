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
 * Copyright 2025 panhao356@gmail.com
 */

/** @file
 * @brief This file provides the BLE custom service (0x181C) for keyboard
 * layout/keycode configuration, macros and read-only encrypted vault backup.
 *
 * Vault backup characteristics are encrypted-link only and expose raw/virtual
 * NVS blobs without unlocking or decrypting. There are no numeric record IDs
 * and no legacy index/bitmask characteristic:
 * - 0xE102 PASSWORD_BACKUP_SELECT_CHAR_UUID (write, max 19 bytes):
 *   [kind, offset_lo, offset_hi, name_len, name bytes...].
 *   kind 0 = raw metadata blob, kind 1 = sorted virtual name-list blob,
 *   kind 2 = raw v3 record blob selected by trimmed plaintext name.
 *   Kind 0/1 require a 4-byte frame with name_len 0; kind 2 requires
 *   name_len 1..15 and frame length 4+name_len. Invalid frames/names/offsets
 *   clear any previous selection (fail closed).
 * - 0xE101 PASSWORD_BACKUP_DATA_CHAR_UUID (read): chunk of the selected blob
 *   from the selected absolute offset. Reads do not auto-advance; write a new
 *   SELECT with the next offset before each DATA read. Reads with a non-zero
 *   ATT offset return empty. Offset at/past EOF or no valid selection returns
 *   empty.
 *
 * Authenticated vault management characteristics are also encrypted-link only:
 * - 0xE104 PASSWORD_ADMIN_COMMAND_CHAR_UUID (write-only): one complete binary
 *   command frame (max 168 bytes, 10-byte header) per write. Opcodes are
 *   SETUP/ADD/UPDATE/DELETE only; there is no input/typing opcode and Report
 *   Target is never touched. The command executes synchronously and its final
 *   result is stored before the write response.
 * - 0xE105 PASSWORD_ADMIN_RESULT_CHAR_UUID (read-only): latest 8-byte result
 *   [version=1, opcode, status 0..11, 0, lockout_remaining_s LE, 0, 0].
 *   Initial value is all zero. Manual/generated passwords never appear in the
 *   result; existing plaintext passwords are never returned.
 */
#ifndef _LAYOUT_SERVICE_H_
#define _LAYOUT_SERVICE_H_

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

#include "esp_err.h"
#include "esp_log.h"

#include "esp_bt.h"
#include "esp_bt_defs.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_gatt_defs.h"
#include "esp_gattc_api.h"
#include "esp_gatts_api.h"
#include "esp_hid_common.h"

#ifdef __cplusplus
extern "C" {
#endif

// Maximum size for JSON data
#define LAYOUT_JSON_MAX_SIZE  2048

// UUIDs for the custom service and characteristics
#define LAYOUT_SERVICE_UUID      0x181C  // Custom service UUID
#define LAYOUT_CHAR_UUID         0xDEF1  // Layout characteristic UUID
#define LAYOUT_OFFSET_CHAR_UUID  0xDEF2  // Layout offset characteristic UUID
#define KEYCODE_CHAR_UUID        0xDEF3  // Keycode characteristic UUID
#define KEYCODE_OFFSET_CHAR_UUID 0xDEF4  // Keycode offset characteristic UUID
#define LAYOUT_UPDATE_CHAR_UUID  0xDFF1  // Layout update characteristic UUID (write-only)
#define MACRO_ID_CHAR_UUID       0xE001  // Macro ID characteristic UUID (write-only)
#define MACRO_CHAR_UUID          0xE002  // Macro characteristic UUID (read-only)
#define MACRO_OFFSET_CHAR_UUID   0xE003  // Macro offset characteristic UUID (write-only)
#define MACRO_UPDATE_CHAR_UUID   0xE004  // Macro update characteristic UUID (write-only)
#define PASSWORD_BACKUP_DATA_CHAR_UUID   0xE101  // Raw vault blob chunk (read-only)
#define PASSWORD_BACKUP_SELECT_CHAR_UUID 0xE102  // Vault blob select frame (write-only)
#define PASSWORD_ADMIN_COMMAND_CHAR_UUID 0xE104  // Vault admin command frame (write-only, encrypted)
#define PASSWORD_ADMIN_RESULT_CHAR_UUID  0xE105  // Latest vault admin result (read-only, encrypted)

/**
 * @brief Initialize the layout service
 */
esp_err_t layout_service_init(void);

/**
 * @brief GATT event handler for the layout service
 *
 * @param event GATT event
 * @param gatts_if GATT interface
 * @param param Event parameters
 */
void layout_service_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param);

/** @brief Get the GATTS interface for the layout service
 * @return GATTS interface handle
 */
esp_gatt_if_t layout_service_get_gatts_if(void);

#ifdef __cplusplus
}
#endif

#endif /* _LAYOUT_SERVICE_H_ */