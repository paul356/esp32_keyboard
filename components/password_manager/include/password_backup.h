/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable read-only encrypted vault backup selection helper.
 * Stores a snapshot of one raw NVS blob (metadata or one record) per BLE
 * connection and serves bounded chunks without decrypting or unlocking.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_BACKUP_SELECT_PAYLOAD_LEN 4u
#define PM_BACKUP_SELECTOR_META      0u
#define PM_BACKUP_RESERVED_BYTE      0u
#define PM_BACKUP_MAX_BLOB_LEN \
    ((PM_RECORD_BLOB_MAX > PM_META_BLOB_LEN) ? PM_RECORD_BLOB_MAX : PM_META_BLOB_LEN)

typedef struct {
    bool valid;
    uint8_t selector;
    uint16_t offset;
    uint16_t data_len;
    uint8_t data[PM_BACKUP_MAX_BLOB_LEN];
} pm_backup_session_t;

/* Wipe and clear a backup selection (also used on init/disconnect). */
void pm_backup_session_init(pm_backup_session_t *session);

/* Parse the 4-byte select payload [selector, offset_lo, offset_hi, 0].
 * Rejects wrong length, non-zero reserved byte and invalid selector. */
pm_status_t pm_backup_parse_select(const uint8_t *payload, size_t len,
                                   uint8_t *selector, uint16_t *offset);

/* Fail-closed: clears any previous selection first, then snapshots the raw
 * metadata blob (selector 0) or the raw record blob (selector 1..99).
 * Records require a structurally valid initialized vault metadata blob. */
pm_status_t pm_backup_select(pm_vault_t *vault, pm_backup_session_t *session,
                             uint8_t selector, uint16_t offset);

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
