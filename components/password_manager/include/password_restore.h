/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable encrypted vault restore protocol engine for the BLE
 * 0xE104 command / 0xE105 result characteristics (opcodes 5..9).
 *
 * The client stages a raw 84-byte metadata blob and raw v3 record blobs
 * byte-for-byte into the inactive vault namespace, then commits atomically by
 * switching the control-state detailed active namespace slot and revision.
 * No plaintext password, decryption, key derivation or vault unlock happens
 * here, and no frames/names/blobs are logged. Existing admin opcodes 1..4 and
 * backup kinds 0..2 keep their exact result/read layouts.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_RESTORE_VERSION                 1u
#define PM_RESTORE_RESULT_LEN              8u
#define PM_RESTORE_FRAME_MAX_LEN           168u
#define PM_RESTORE_MAX_RECORDS             255u
#define PM_RESTORE_META_FRAME_LEN          86u
#define PM_RESTORE_BEGIN_FRAME_LEN         12u
#define PM_RESTORE_BEGIN_SHORT_FRAME_LEN   4u
#define PM_RESTORE_RECORD_HEADER_LEN       5u
#define PM_RESTORE_RECORD_FRAME_MAX_LEN    116u
#define PM_RESTORE_COMMIT_FRAME_LEN        10u
#define PM_RESTORE_COMMIT_SHORT_FRAME_LEN  2u
#define PM_RESTORE_ABORT_FRAME_LEN         2u

#define PM_RESTORE_OPCODE_BEGIN            5u
#define PM_RESTORE_OPCODE_META             6u
#define PM_RESTORE_OPCODE_RECORD           7u
#define PM_RESTORE_OPCODE_COMMIT           8u
#define PM_RESTORE_OPCODE_ABORT            9u

#define PM_RESTORE_STATUS_OK               0u
#define PM_RESTORE_STATUS_INVALID_ARG      1u
#define PM_RESTORE_STATUS_FULL             5u
#define PM_RESTORE_STATUS_BUSY             8u
#define PM_RESTORE_STATUS_INTERNAL         9u
#define PM_RESTORE_STATUS_REVISION_STALE   12u
#define PM_RESTORE_STATUS_REVISION_REQUIRED 13u
#define PM_RESTORE_STATUS_NOT_ACTIVE       14u
#define PM_RESTORE_STATUS_SEQUENCE         15u
#define PM_RESTORE_STATUS_INCOMPLETE       16u

/*
 * Storage/control callbacks supplied by the firmware adapter or host tests.
 * Slots are PM_VAULT_SLOT_A (namespace "pwvault") and PM_VAULT_SLOT_B
 * (namespace "pwvault_b"). control_* operates on the single 16-byte control
 * blob; control_read returns 0 with out->present=false when the blob is
 * missing (legacy vault => active slot A, revision 0).
 */
typedef struct {
    void *ctx;

    /* Erase all keys in one vault namespace. 0 on success, <0 on error. */
    int (*clear_namespace)(void *ctx, uint8_t slot);

    /* Same contracts as pm_vault_ops_t kv_* but for an explicit slot. */
    int (*kv_read)(void *ctx, uint8_t slot, const char *key,
                   uint8_t *out, size_t cap, size_t *out_len);
    int (*kv_write)(void *ctx, uint8_t slot, const char *key,
                    const uint8_t *data, size_t len);
    int (*kv_iterate)(void *ctx, uint8_t slot,
                      int (*cb)(void *cb_ctx, const char *key), void *cb_ctx);

    /* Read the control state. 0 on success (present=false when missing),
     * <0 on storage/corrupt-control error. */
    int (*control_read)(void *ctx, pm_vault_control_t *out);
    /* Atomically replace the control blob with active_slot/revision.
     * 0 on success, PM_KV_ERR_FULL when storage is full, <0 otherwise. */
    int (*control_write)(void *ctx, uint8_t active_slot, uint64_t revision);
    /* Erase the control blob (factory reset). 0 on success, <0 on error. */
    int (*control_clear)(void *ctx);
} pm_restore_ops_t;

typedef struct {
    pm_restore_ops_t ops;
    bool active;
    bool meta_received;
    uint8_t expected_count;
    uint8_t next_index;
    uint8_t staging_slot;
    uint8_t begin_active_slot;
    uint64_t requested_revision;
    /* Trimmed staged record names in slot order (plaintext metadata only). */
    char staged_names[PM_RESTORE_MAX_RECORDS][PM_NVS_KEY_SIZE];
} pm_restore_t;

/* Initialize the restore engine and clear any in-RAM session state. */
pm_status_t pm_restore_init(pm_restore_t *restore, const pm_restore_ops_t *ops);

/* Clear the RAM session and best-effort clear the inactive/staging namespace.
 * Called on BLE disconnect, service/init reset, and boot cleanup. */
void pm_restore_reset(pm_restore_t *restore);

/* Erase both vault namespaces and the control blob (factory reset/clear),
 * and drop any session state. Returns PM_ERR_STORAGE if any erase failed. */
pm_status_t pm_restore_factory_reset(pm_restore_t *restore);

/*
 * Execute one complete restore command frame synchronously and fill the final
 * 8-byte result:
 *   [version=1, opcode_echo, status, 0, value_lo, value_hi, 0, 0]
 * value is 0 for BEGIN, the next expected record index after META/RECORD,
 * and the expected record count on COMMIT OK; zero on errors. `busy` is the
 * non-blocking shared admin busy flag (ABORT still clears staging).
 */
void pm_restore_execute(pm_restore_t *restore, pm_vault_t *vault,
                        const uint8_t *frame, size_t frame_len,
                        bool busy,
                        uint8_t result[PM_RESTORE_RESULT_LEN]);

#ifdef __cplusplus
}
#endif
