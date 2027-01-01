/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable authenticated vault management command codec for the
 * BLE PASSWORD_ADMIN_COMMAND (0xE104) / PASSWORD_ADMIN_RESULT (0xE105)
 * characteristics of service 0x181C.
 *
 * The keypad's Input Password / typing path is intentionally not part of this
 * protocol: there is no input/typing opcode and Report Target is never touched.
 * Plaintext passwords never appear in the 8-byte result frame.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_ADMIN_VERSION              1u
#define PM_ADMIN_FRAME_HEADER_LEN     10u
#define PM_ADMIN_FRAME_MAX_LEN        168u
#define PM_ADMIN_RESULT_LEN           8u

#define PM_ADMIN_OPCODE_SETUP         1u
#define PM_ADMIN_OPCODE_ADD           2u
#define PM_ADMIN_OPCODE_UPDATE        3u
#define PM_ADMIN_OPCODE_DELETE        4u

#define PM_ADMIN_FLAG_CHANGE_NAME     0x01u
#define PM_ADMIN_FLAG_REPLACE_PASSWORD 0x02u

#define PM_ADMIN_MODE_GENERATE        0u
#define PM_ADMIN_MODE_MANUAL          1u

#define PM_ADMIN_STATUS_OK                 0u
#define PM_ADMIN_STATUS_INVALID_ARG        1u
#define PM_ADMIN_STATUS_BAD_AUTH           2u
#define PM_ADMIN_STATUS_LOCKED             3u
#define PM_ADMIN_STATUS_NOT_FOUND          4u
#define PM_ADMIN_STATUS_FULL               5u
#define PM_ADMIN_STATUS_NOT_INITIALIZED    6u
#define PM_ADMIN_STATUS_ALREADY_INITIALIZED 7u
#define PM_ADMIN_STATUS_BUSY               8u
#define PM_ADMIN_STATUS_INTERNAL           9u
#define PM_ADMIN_STATUS_DUPLICATE_NAME     10u
#define PM_ADMIN_STATUS_RESERVED_NAME      11u

/*
 * Execute one complete binary command frame synchronously and fill the final
 * 8-byte result:
 *   [version=1, opcode echo, status, 0, remaining_s_lo, remaining_s_hi, 0, 0]
 *
 * Status precedence (locked by tests):
 *   1. malformed frame/length/fields/local-password/name format -> INVALID_ARG
 *   2. reserved canonical name ("meta")                        -> RESERVED_NAME
 *   3. vault state (SETUP initialized / others uninitialized)  -> ALREADY_INITIALIZED / NOT_INITIALIZED
 *   4. concurrent admin command (busy)                         -> BUSY
 *   5. active shared lockout (fixed 60 s cap, RAM only)        -> LOCKED
 *   6. shared PBKDF2 authentication/lockout                    -> BAD_AUTH (or LOCKED)
 *   7. vault integrity check (ambiguous names/malformed v3 keys) -> INTERNAL
 *   8. semantic checks (target, duplicate, FULL) and execution -> status
 *
 * The integrity check runs before any scenario mutation or metadata write;
 * ambiguous canonical names or malformed name-key v3 records fail closed
 * without repairing/overwriting/erasing.
 * Malformed frames and reserved names never invoke PBKDF2 or touch lockout.
 * `busy` is supplied by the firmware facade's non-blocking admin mutex; the
 * pure core still validates the frame and reserved names first.
 */
void pm_admin_execute(pm_vault_t *vault,
                      const uint8_t *frame, size_t frame_len,
                      bool busy,
                      uint8_t result[PM_ADMIN_RESULT_LEN]);

#ifdef __cplusplus
}
#endif
