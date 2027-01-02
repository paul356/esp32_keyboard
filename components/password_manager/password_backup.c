/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable read-only encrypted vault backup selection helper.
 */

#include "password_backup.h"

#include <stdlib.h>
#include <string.h>

#define PM_BACKUP_SESSION_MAGIC 0x504D425550534553ULL

void pm_backup_session_init(pm_backup_session_t *session)
{
    if (!session) {
        return;
    }
    /* First-time initialization must never inspect prior bytes: the caller may
     * pass uninitialized stack storage. */
    memset(session, 0, sizeof(*session));
}

void pm_backup_session_clear(pm_backup_session_t *session)
{
    if (!session) {
        return;
    }
    /* Contract: session was initialized/zeroed. The magic marker prevents
     * freeing an untracked pointer if a caller passes a struct whose ownership
     * was not established by select(). */
    if (session->magic == PM_BACKUP_SESSION_MAGIC && session->data) {
        if (session->data_len > 0) {
            pm_secure_zero(session->data, session->data_len);
        }
        free(session->data);
    }
    memset(session, 0, sizeof(*session));
}

pm_status_t pm_backup_parse_select(const uint8_t *payload, size_t len,
                                   pm_backup_select_t *out)
{
    if (!payload || !out) {
        return PM_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (len < 4u || len > PM_BACKUP_SELECT_PAYLOAD_MAX) {
        return PM_ERR_INVALID_ARG;
    }
    uint8_t kind = payload[0];
    if (kind != PM_BACKUP_KIND_META &&
        kind != PM_BACKUP_KIND_NAME_LIST &&
        kind != PM_BACKUP_KIND_RECORD &&
        kind != PM_BACKUP_KIND_REVISION) {
        return PM_ERR_INVALID_ARG;
    }
    uint8_t name_len = payload[3];
    if (kind == PM_BACKUP_KIND_META || kind == PM_BACKUP_KIND_NAME_LIST ||
        kind == PM_BACKUP_KIND_REVISION) {
        if (len != 4u || name_len != 0u) {
            return PM_ERR_INVALID_ARG;
        }
    } else {
        if (name_len < PM_NAME_MIN_LEN || name_len > PM_NAME_MAX_LEN ||
            len != 4u + (size_t)name_len) {
            return PM_ERR_INVALID_ARG;
        }
        const char *name = (const char *)&payload[4];
        if (name[0] == ' ' || name[name_len - 1u] == ' ') {
            return PM_ERR_INVALID_ARG;
        }
        if (pm_validate_name(name, name_len) != PM_OK) {
            return PM_ERR_INVALID_ARG;
        }
        if (pm_name_is_reserved(name, name_len)) {
            return PM_ERR_INVALID_ARG;
        }
        memcpy(out->name, name, name_len);
        out->name[name_len] = '\0';
        out->name_len = name_len;
    }
    out->kind = kind;
    out->offset = (uint16_t)payload[1] | ((uint16_t)payload[2] << 8);
    return PM_OK;
}

pm_status_t pm_backup_select(pm_vault_t *vault, pm_backup_session_t *session,
                             uint8_t kind, uint16_t offset,
                             const char *name, size_t name_len)
{
    if (!session) {
        return PM_ERR_INVALID_ARG;
    }
    pm_backup_session_clear(session);
    if (!vault) {
        return PM_ERR_INVALID_ARG;
    }
    if (kind != PM_BACKUP_KIND_META &&
        kind != PM_BACKUP_KIND_NAME_LIST &&
        kind != PM_BACKUP_KIND_RECORD &&
        kind != PM_BACKUP_KIND_REVISION) {
        return PM_ERR_INVALID_ARG;
    }
    if (kind == PM_BACKUP_KIND_RECORD) {
        if (!name || name_len < PM_NAME_MIN_LEN || name_len > PM_NAME_MAX_LEN) {
            return PM_ERR_INVALID_ARG;
        }
        if (name[0] == ' ' || name[name_len - 1u] == ' ') {
            return PM_ERR_INVALID_ARG;
        }
        if (pm_validate_name(name, name_len) != PM_OK ||
            pm_name_is_reserved(name, name_len)) {
            return PM_ERR_INVALID_ARG;
        }
    } else {
        if (name_len != 0u || (name && name[0] != '\0')) {
            return PM_ERR_INVALID_ARG;
        }
    }

    pm_status_t st = PM_OK;
    uint8_t *data = NULL;
    size_t data_len = 0;
    if (kind == PM_BACKUP_KIND_META) {
        uint8_t meta[PM_META_BLOB_LEN];
        size_t meta_len = 0;
        st = pm_vault_read_raw_meta(vault, meta, sizeof(meta), &meta_len);
        if (st != PM_OK) {
            pm_secure_zero(meta, sizeof(meta));
            return st;
        }
        if (offset > meta_len) {
            pm_secure_zero(meta, sizeof(meta));
            return PM_ERR_INVALID_ARG;
        }
        if (meta_len > 0) {
            data = malloc(meta_len);
            if (!data) {
                pm_secure_zero(meta, sizeof(meta));
                return PM_ERR_STORAGE;
            }
            memcpy(data, meta, meta_len);
        }
        data_len = meta_len;
        pm_secure_zero(meta, sizeof(meta));
    } else if (kind == PM_BACKUP_KIND_NAME_LIST) {
        /* One bounded snapshot per SELECT: pm_vault_snapshot_name_list does a
         * single metadata validation and one NVS enumeration/sort/build. The
         * E101 client re-SELECTs for each chunk, so rebuilding is bounded by
         * NVS capacity and avoids duplicate metadata/record scans per SELECT. */
        st = pm_vault_snapshot_name_list(vault, &data, &data_len);
        if (st != PM_OK) {
            return st;
        }
        if (offset > data_len) {
            if (data) {
                pm_secure_zero(data, data_len);
                free(data);
            }
            return PM_ERR_INVALID_ARG;
        }
    } else if (kind == PM_BACKUP_KIND_REVISION) {
        uint8_t meta[PM_META_BLOB_LEN];
        size_t meta_len = 0;
        st = pm_vault_read_raw_meta(vault, meta, sizeof(meta), &meta_len);
        pm_secure_zero(meta, sizeof(meta));
        if (st != PM_OK) {
            return st;
        }
        uint64_t revision = 0;
        st = pm_vault_get_revision(vault, &revision);
        if (st != PM_OK) {
            return st;
        }
        if (offset > PM_BACKUP_REVISION_LEN) {
            return PM_ERR_INVALID_ARG;
        }
        data = malloc(PM_BACKUP_REVISION_LEN);
        if (!data) {
            return PM_ERR_STORAGE;
        }
        for (size_t i = 0; i < PM_BACKUP_REVISION_LEN; i++) {
            data[i] = (uint8_t)((revision >> (i * 8u)) & 0xFFu);
        }
        data_len = PM_BACKUP_REVISION_LEN;
    } else {
        uint8_t blob[PM_RECORD_BLOB_MAX];
        size_t len = 0;
        st = pm_vault_read_raw_record(vault, name, name_len,
                                      blob, sizeof(blob), &len);
        if (st != PM_OK) {
            pm_secure_zero(blob, sizeof(blob));
            return st;
        }
        if (offset > len) {
            pm_secure_zero(blob, sizeof(blob));
            return PM_ERR_INVALID_ARG;
        }
        if (len > 0) {
            data = malloc(len);
            if (!data) {
                pm_secure_zero(blob, sizeof(blob));
                return PM_ERR_STORAGE;
            }
            memcpy(data, blob, len);
        }
        data_len = len;
        pm_secure_zero(blob, sizeof(blob));
    }

    session->valid = true;
    session->kind = kind;
    session->offset = offset;
    session->data = data;
    session->data_len = data_len;
    session->magic = PM_BACKUP_SESSION_MAGIC;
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
    if ((size_t)session->offset >= session->data_len || !session->data) {
        return PM_OK;
    }

    size_t available = session->data_len - (size_t)session->offset;
    size_t take = available;
    if (take > max_chunk) {
        take = max_chunk;
    }
    if (take > out_cap) {
        take = out_cap;
    }
    memcpy(out, session->data + session->offset, take);
    *out_len = take;
    return PM_OK;
}
