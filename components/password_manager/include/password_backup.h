/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable read-only encrypted vault backup selection helper.
 * Stores a snapshot of one virtual/raw blob (metadata, sorted name list or
 * one record) per BLE connection and serves bounded chunks without
 * decrypting or unlocking.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_BACKUP_SELECT_PAYLOAD_MAX 19u

#define PM_BACKUP_KIND_META      0u
#define PM_BACKUP_KIND_NAME_LIST 1u
#define PM_BACKUP_KIND_RECORD    2u
#define PM_BACKUP_KIND_REVISION  3u
#define PM_BACKUP_REVISION_LEN   8u

#define PM_BACKUP_MAX_BLOB_LEN \
    ((PM_RECORD_BLOB_MAX > PM_META_BLOB_LEN) ? PM_RECORD_BLOB_MAX : PM_META_BLOB_LEN)

/* Parsed 0xE102 select frame:
 * [0]=kind, [1]=offset_lo, [2]=offset_hi, [3]=name_len, [4..]=name bytes.
 * kind 0 (raw meta), 1 (name-list) and 3 (8-byte little-endian
 * vault_revision) require a 4-byte frame with name_len=0. kind 2 (raw
 * record) requires a valid trimmed 1..15-byte non-reserved plaintext name
 * and frame length 4+name_len (<= 19). */
typedef struct {
    uint8_t kind;
    uint16_t offset;
    uint8_t name_len;
    char name[PM_NAME_MAX_LEN + 1];
} pm_backup_select_t;

typedef struct {
    bool valid;
    uint8_t kind;
    uint16_t offset;
    uint8_t *data;
    size_t data_len;
    uint64_t magic; /* set only for an allocated snapshot after safe init */
} pm_backup_session_t;

/* First-time initializer / safe reset: unconditionally zeroes the struct
 * without inspecting any prior bytes or freeing anything. Call once before any
 * other session API on freshly declared or zeroed storage. If the session may
 * own a snapshot, release it with pm_backup_session_clear() first. */
void pm_backup_session_init(pm_backup_session_t *session);

/* Release an initialized/zero-initialized session: wipes and frees its owned
 * snapshot (if any), then zeroes the struct. Must only be called on storage
 * previously initialized by pm_backup_session_init() or zero-initialized.
 * Safe to call repeatedly and on an already-clear session. */
void pm_backup_session_clear(pm_backup_session_t *session);

/* Parse one 4..19-byte select frame. Rejects wrong length, unknown kind,
 * name bytes for kinds 0/1/3, invalid/untrimmed/reserved names for kind 2. */
pm_status_t pm_backup_parse_select(const uint8_t *payload, size_t len,
                                   pm_backup_select_t *out);

/* Fail-closed: clears any previous selection first (session must have been
 * initialized with pm_backup_session_init), then snapshots the raw metadata
 * blob (kind 0), the sorted virtual name-list blob (kind 1, built from one
 * metadata validation and one NVS scan per SELECT), or the raw v3 record blob
 * selected by name (kind 2). All kinds require structurally valid initialized
 * vault metadata. Snapshot ownership stays with the session and is
 * released by pm_backup_session_clear(), the next select, or an error path. */
pm_status_t pm_backup_select(pm_vault_t *vault, pm_backup_session_t *session,
                             uint8_t kind, uint16_t offset,
                             const char *name, size_t name_len);

/* Copy at most max_chunk bytes from the selected offset. Does not mutate
 * the selection and returns fewer bytes at the blob end (0 at/after EOF,
 * for an invalid selection or when the selection was cleared). */
pm_status_t pm_backup_read_chunk(const pm_backup_session_t *session,
                                 size_t max_chunk,
                                 uint8_t *out, size_t out_cap,
                                 size_t *out_len);

#ifdef __cplusplus
}
#endif
