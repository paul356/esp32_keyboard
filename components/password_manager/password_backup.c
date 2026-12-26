/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable read-only encrypted vault backup selection helper.
 */

#include "password_backup.h"

#include <string.h>

static void pm_backup_clear(pm_backup_session_t *session)
{
    if (session) {
        pm_secure_zero(session, sizeof(*session));
    }
}

void pm_backup_session_init(pm_backup_session_t *session)
{
    pm_backup_clear(session);
}

pm_status_t pm_backup_parse_select(const uint8_t *payload, size_t len,
                                   uint8_t *selector, uint16_t *offset)
{
    if (!payload || !selector || !offset) {
        return PM_ERR_INVALID_ARG;
    }
    if (len != PM_BACKUP_SELECT_PAYLOAD_LEN) {
        return PM_ERR_INVALID_ARG;
    }
    if (payload[3] != PM_BACKUP_RESERVED_BYTE) {
        return PM_ERR_INVALID_ARG;
    }
    uint8_t sel = payload[0];
    if (sel != PM_BACKUP_SELECTOR_META && !pm_id_is_valid(sel)) {
        return PM_ERR_INVALID_ARG;
    }
    *selector = sel;
    *offset = (uint16_t)payload[1] | ((uint16_t)payload[2] << 8);
    return PM_OK;
}

pm_status_t pm_backup_select(pm_vault_t *vault, pm_backup_session_t *session,
                             uint8_t selector, uint16_t offset)
{
    if (!session) {
        return PM_ERR_INVALID_ARG;
    }
    pm_backup_clear(session);
    if (!vault) {
        return PM_ERR_INVALID_ARG;
    }
    if (selector != PM_BACKUP_SELECTOR_META && !pm_id_is_valid(selector)) {
        return PM_ERR_INVALID_ARG;
    }

    uint8_t blob[PM_BACKUP_MAX_BLOB_LEN];
    memset(blob, 0, sizeof(blob));
    size_t len = 0;
    pm_status_t st;
    if (selector == PM_BACKUP_SELECTOR_META) {
        st = pm_vault_read_raw_meta(vault, blob, sizeof(blob), &len);
    } else {
        uint8_t meta[PM_META_BLOB_LEN];
        memset(meta, 0, sizeof(meta));
        size_t meta_len = 0;
        st = pm_vault_read_raw_meta(vault, meta, sizeof(meta), &meta_len);
        pm_secure_zero(meta, sizeof(meta));
        if (st == PM_OK) {
            st = pm_vault_read_raw_record(vault, selector, blob, sizeof(blob), &len);
        }
    }
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        return st;
    }
    if (offset > len || len > PM_BACKUP_MAX_BLOB_LEN) {
        pm_secure_zero(blob, sizeof(blob));
        return PM_ERR_INVALID_ARG;
    }

    session->valid = true;
    session->selector = selector;
    session->offset = offset;
    session->data_len = (uint16_t)len;
    memcpy(session->data, blob, len);
    pm_secure_zero(blob, sizeof(blob));
    return PM_OK;
}

pm_status_t pm_backup_read_chunk(const pm_backup_session_t *session,
                                 size_t max_chunk,
                                 uint8_t *out, size_t out_cap,
                                 size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!session || !out_len) {
        return PM_ERR_INVALID_ARG;
    }
    if (!out && out_cap > 0) {
        return PM_ERR_INVALID_ARG;
    }
    if (!session->valid || max_chunk == 0 || out_cap == 0 || !out) {
        return PM_OK;
    }
    if (session->offset >= session->data_len) {
        return PM_OK;
    }

    size_t available = (size_t)session->data_len - (size_t)session->offset;
    size_t take = available;
    if (take > max_chunk) {
        take = max_chunk;
    }
    if (take > out_cap) {
        take = out_cap;
    }
    if (take > PM_BACKUP_MAX_BLOB_LEN) {
        take = PM_BACKUP_MAX_BLOB_LEN;
    }
    memcpy(out, session->data + session->offset, take);
    *out_len = take;
    return PM_OK;
}
