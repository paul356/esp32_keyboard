/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable encrypted password vault core.
 */

#include "password_vault.h"

#include <string.h>

bool pm_record_key(uint8_t id, char out[PM_RECORD_KEY_SIZE])
{
    if (!out || !pm_id_is_valid(id)) {
        return false;
    }
    out[0] = 'r';
    out[1] = (char)('0' + (id / 10u));
    out[2] = (char)('0' + (id % 10u));
    out[3] = '\0';
    return true;
}

static void pm_zero_output(char *out, size_t cap)
{
    if (out && cap > 0) {
        pm_secure_zero(out, cap);
    }
}

static bool pm_vault_ops_valid(const pm_vault_ops_t *ops)
{
    return ops &&
           ops->pbkdf2_sha256 &&
           ops->aes_gcm_encrypt &&
           ops->aes_gcm_decrypt &&
           ops->random_bytes &&
           ops->now_ms &&
           ops->kv_read &&
           ops->kv_write &&
           ops->kv_erase &&
           ops->kv_exists;
}

pm_status_t pm_vault_init(pm_vault_t *vault, const pm_vault_ops_t *ops)
{
    if (!vault || !pm_vault_ops_valid(ops)) {
        return PM_ERR_INVALID_ARG;
    }
    memset(vault, 0, sizeof(*vault));
    vault->ops = *ops;
    pm_lockout_init(&vault->lockout);
    return PM_OK;
}

void pm_vault_lock(pm_vault_t *vault)
{
    if (!vault) {
        return;
    }
    pm_secure_zero(vault->vault_key, sizeof(vault->vault_key));
    vault->unlocked = false;
}

bool pm_vault_is_unlocked(const pm_vault_t *vault)
{
    return vault && vault->unlocked;
}

static pm_status_t pm_vault_read_meta(pm_vault_t *vault,
                                      uint8_t blob[PM_META_BLOB_LEN],
                                      pm_meta_fields_t *fields)
{
    size_t len = 0;
    int r = vault->ops.kv_read(vault->ops.ctx, PM_META_NVS_KEY, blob, PM_META_BLOB_LEN, &len);
    if (r == 1) {
        return PM_ERR_NOT_INITIALIZED;
    }
    if (r < 0) {
        return PM_ERR_STORAGE;
    }
    if (len != PM_META_BLOB_LEN) {
        return PM_ERR_CORRUPT;
    }
    pm_status_t st = pm_meta_parse_blob(blob, len, fields);
    return st;
}

pm_status_t pm_vault_probe(pm_vault_t *vault, bool *initialized)
{
    if (!vault || !initialized) {
        return PM_ERR_INVALID_ARG;
    }
    *initialized = false;
    uint8_t blob[PM_META_BLOB_LEN];
    pm_meta_fields_t fields;
    size_t len = 0;
    int r = vault->ops.kv_read(vault->ops.ctx, PM_META_NVS_KEY, blob, sizeof(blob), &len);
    if (r == 1) {
        return PM_OK;
    }
    if (r < 0) {
        return PM_ERR_STORAGE;
    }
    if (len != PM_META_BLOB_LEN) {
        return PM_ERR_CORRUPT;
    }
    pm_status_t st = pm_meta_parse_blob(blob, len, &fields);
    pm_secure_zero(&fields, sizeof(fields));
    if (st != PM_OK) {
        return PM_ERR_CORRUPT;
    }
    *initialized = true;
    return PM_OK;
}

pm_status_t pm_vault_setup(pm_vault_t *vault,
                           const char *local_password, size_t local_len)
{
    if (!vault || !local_password) {
        return PM_ERR_INVALID_ARG;
    }
    pm_vault_lock(vault);
    pm_status_t st = pm_validate_local_password(local_password, local_len);
    if (st != PM_OK) {
        return st;
    }

    bool initialized = false;
    st = pm_vault_probe(vault, &initialized);
    if (st != PM_OK) {
        return st;
    }
    if (initialized) {
        return PM_ERR_ALREADY_INITIALIZED;
    }

    pm_meta_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    fields.iterations = PM_DEFAULT_ITERATIONS;
    uint8_t vault_key[PM_KEY_LEN];
    uint8_t kek[PM_KEY_LEN];
    uint8_t aad[PM_META_HEADER_LEN];
    memset(vault_key, 0, sizeof(vault_key));
    memset(kek, 0, sizeof(kek));

    vault->ops.random_bytes(vault->ops.ctx, fields.salt, sizeof(fields.salt));
    vault->ops.random_bytes(vault->ops.ctx, fields.nonce, sizeof(fields.nonce));
    vault->ops.random_bytes(vault->ops.ctx, vault_key, sizeof(vault_key));

    int rc = vault->ops.pbkdf2_sha256(vault->ops.ctx,
                                      local_password, local_len,
                                      fields.salt, sizeof(fields.salt),
                                      fields.iterations,
                                      kek, sizeof(kek));
    if (rc != 0) {
        st = PM_ERR_CRYPTO;
        goto cleanup;
    }

    pm_meta_make_aad(&fields, aad);
    rc = vault->ops.aes_gcm_encrypt(vault->ops.ctx,
                                    kek, fields.nonce,
                                    aad, sizeof(aad),
                                    vault_key, sizeof(vault_key),
                                    fields.wrapped_key, fields.tag);
    if (rc != 0) {
        st = PM_ERR_CRYPTO;
        goto cleanup;
    }

    uint8_t blob[PM_META_BLOB_LEN];
    pm_meta_build_blob(&fields, blob);
    rc = vault->ops.kv_write(vault->ops.ctx, PM_META_NVS_KEY, blob, sizeof(blob));
    if (rc != 0) {
        pm_secure_zero(blob, sizeof(blob));
        st = PM_ERR_STORAGE;
        goto cleanup;
    }
    pm_secure_zero(blob, sizeof(blob));

    memcpy(vault->vault_key, vault_key, sizeof(vault->vault_key));
    vault->unlocked = true;
    st = PM_OK;

cleanup:
    pm_secure_zero(vault_key, sizeof(vault_key));
    pm_secure_zero(kek, sizeof(kek));
    pm_secure_zero(&fields, sizeof(fields));
    if (st != PM_OK) {
        pm_vault_lock(vault);
    }
    return st;
}

pm_status_t pm_vault_unlock(pm_vault_t *vault,
                            const char *local_password, size_t local_len)
{
    if (!vault || !local_password) {
        return PM_ERR_INVALID_ARG;
    }
    pm_vault_lock(vault);

    uint64_t now_ms = vault->ops.now_ms(vault->ops.ctx);
    if (!pm_lockout_can_attempt(&vault->lockout, now_ms)) {
        return PM_ERR_LOCKED;
    }

    pm_status_t st = pm_validate_local_password(local_password, local_len);
    if (st != PM_OK) {
        return st;
    }

    uint8_t blob[PM_META_BLOB_LEN];
    pm_meta_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    st = pm_vault_read_meta(vault, blob, &fields);
    if (st != PM_OK) {
        pm_secure_zero(&fields, sizeof(fields));
        return st;
    }

    uint8_t kek[PM_KEY_LEN];
    uint8_t candidate_key[PM_KEY_LEN];
    memset(kek, 0, sizeof(kek));
    memset(candidate_key, 0, sizeof(candidate_key));

    int rc = vault->ops.pbkdf2_sha256(vault->ops.ctx,
                                      local_password, local_len,
                                      fields.salt, sizeof(fields.salt),
                                      fields.iterations,
                                      kek, sizeof(kek));
    if (rc != 0) {
        st = PM_ERR_CRYPTO;
        goto cleanup;
    }

    uint8_t aad[PM_META_HEADER_LEN];
    pm_meta_make_aad(&fields, aad);
    rc = vault->ops.aes_gcm_decrypt(vault->ops.ctx,
                                    kek, fields.nonce,
                                    aad, sizeof(aad),
                                    fields.wrapped_key, sizeof(fields.wrapped_key),
                                    fields.tag,
                                    candidate_key);
    if (rc != 0) {
        st = PM_ERR_AUTH;
        pm_lockout_record_failure(&vault->lockout, now_ms);
        goto cleanup;
    }

    pm_lockout_record_success(&vault->lockout);
    memcpy(vault->vault_key, candidate_key, sizeof(vault->vault_key));
    vault->unlocked = true;
    st = PM_OK;

cleanup:
    pm_secure_zero(kek, sizeof(kek));
    pm_secure_zero(candidate_key, sizeof(candidate_key));
    pm_secure_zero(&fields, sizeof(fields));
    pm_secure_zero(blob, sizeof(blob));
    if (st != PM_OK) {
        pm_vault_lock(vault);
    }
    return st;
}

uint32_t pm_vault_lockout_remaining_s(pm_vault_t *vault)
{
    if (!vault) {
        return 0;
    }
    uint64_t now_ms = vault->ops.now_ms(vault->ops.ctx);
    return pm_lockout_remaining_s(&vault->lockout, now_ms);
}

pm_status_t pm_vault_exists(pm_vault_t *vault, uint8_t id, bool *exists)
{
    if (!vault || !exists || !pm_id_is_valid(id)) {
        return PM_ERR_INVALID_ARG;
    }
    char key[PM_RECORD_KEY_SIZE];
    if (!pm_record_key(id, key)) {
        return PM_ERR_INVALID_ARG;
    }
    int r = vault->ops.kv_exists(vault->ops.ctx, key);
    if (r < 0) {
        return PM_ERR_STORAGE;
    }
    *exists = (r == 1);
    return PM_OK;
}

static pm_status_t pm_vault_find_free_id(pm_vault_t *vault, uint8_t *out_id)
{
    uint8_t presence[PM_ID_MAX + 1u];
    memset(presence, 0, sizeof(presence));
    for (uint8_t id = PM_ID_MIN; id <= PM_ID_MAX; id++) {
        char key[PM_RECORD_KEY_SIZE];
        if (!pm_record_key(id, key)) {
            return PM_ERR_INVALID_ARG;
        }
        int r = vault->ops.kv_exists(vault->ops.ctx, key);
        if (r < 0) {
            return PM_ERR_STORAGE;
        }
        presence[id] = (r == 1) ? 1u : 0u;
    }
    return pm_find_free_id(presence, sizeof(presence), out_id);
}

static pm_status_t pm_vault_read_record(pm_vault_t *vault, uint8_t id,
                                        uint8_t blob[PM_RECORD_BLOB_MAX], size_t *blob_len)
{
    char key[PM_RECORD_KEY_SIZE];
    if (!pm_record_key(id, key)) {
        return PM_ERR_INVALID_ARG;
    }
    size_t len = 0;
    int r = vault->ops.kv_read(vault->ops.ctx, key, blob, PM_RECORD_BLOB_MAX, &len);
    if (r == 1) {
        *blob_len = 0;
        return PM_ERR_NOT_FOUND;
    }
    if (r < 0) {
        *blob_len = 0;
        return PM_ERR_STORAGE;
    }
    *blob_len = len;
    if (len < PM_RECORD_BLOB_MIN || len > PM_RECORD_BLOB_MAX) {
        pm_secure_zero(blob, PM_RECORD_BLOB_MAX);
        return PM_ERR_CORRUPT;
    }
    return PM_OK;
}

pm_status_t pm_vault_get_name(pm_vault_t *vault, uint8_t id,
                              char *name_out, size_t name_cap, size_t *name_len_out)
{
    pm_zero_output(name_out, name_cap);
    if (name_len_out) {
        *name_len_out = 0;
    }
    if (!vault || !pm_id_is_valid(id) || !name_out) {
        return PM_ERR_INVALID_ARG;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    memset(blob, 0, sizeof(blob));
    pm_status_t st = pm_vault_read_record(vault, id, blob, &blob_len);
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        return st;
    }
    pm_record_info_t info;
    st = pm_record_parse_blob(blob, blob_len, id, &info);
    pm_secure_zero(blob, sizeof(blob));
    if (st != PM_OK) {
        return PM_ERR_CORRUPT;
    }
    if (name_cap < info.name_len + 1u) {
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(name_out, info.name, info.name_len);
    name_out[info.name_len] = '\0';
    if (name_len_out) {
        *name_len_out = info.name_len;
    }
    return PM_OK;
}

pm_status_t pm_vault_add(pm_vault_t *vault,
                         const char *name, size_t name_len,
                         const char *password, size_t password_len,
                         uint8_t *out_id)
{
    if (!vault || !name || !password || !out_id) {
        return PM_ERR_INVALID_ARG;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }

    pm_status_t st = pm_validate_name(name, name_len);
    if (st != PM_OK) {
        return st;
    }
    st = pm_validate_password(password, password_len);
    if (st != PM_OK) {
        return st;
    }

    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t blob[PM_RECORD_BLOB_MAX];
    uint8_t aad[PM_RECORD_AAD_MAX_LEN];
    size_t aad_len = 0;
    size_t blob_len = 0;
    memset(ciphertext, 0, sizeof(ciphertext));
    memset(blob, 0, sizeof(blob));
    memset(aad, 0, sizeof(aad));

    uint8_t id = 0;
    st = pm_vault_find_free_id(vault, &id);
    if (st != PM_OK) {
        goto cleanup;
    }

    st = pm_record_make_aad(id, name, name_len, aad, &aad_len);
    if (st != PM_OK) {
        goto cleanup;
    }

    uint8_t nonce[PM_NONCE_LEN];
    uint8_t tag[PM_TAG_LEN];
    vault->ops.random_bytes(vault->ops.ctx, nonce, sizeof(nonce));
    int rc = vault->ops.aes_gcm_encrypt(vault->ops.ctx,
                                        vault->vault_key, nonce,
                                        aad, aad_len,
                                        (const uint8_t *)password, password_len,
                                        ciphertext, tag);
    if (rc != 0) {
        st = PM_ERR_CRYPTO;
        goto cleanup;
    }

    st = pm_record_build_blob(id, name, name_len, nonce,
                              ciphertext, password_len, tag,
                              blob, sizeof(blob), &blob_len);
    if (st != PM_OK) {
        goto cleanup;
    }

    char key[PM_RECORD_KEY_SIZE];
    if (!pm_record_key(id, key)) {
        st = PM_ERR_INVALID_ARG;
        goto cleanup;
    }
    rc = vault->ops.kv_write(vault->ops.ctx, key, blob, blob_len);
    if (rc != 0) {
        st = PM_ERR_STORAGE;
        goto cleanup;
    }
    *out_id = id;
    st = PM_OK;

cleanup:
    pm_secure_zero(ciphertext, sizeof(ciphertext));
    pm_secure_zero(blob, sizeof(blob));
    pm_secure_zero(aad, sizeof(aad));
    return st;
}

pm_status_t pm_vault_decrypt(pm_vault_t *vault, uint8_t id,
                             char *password_out, size_t password_cap,
                             size_t *password_len_out)
{
    pm_zero_output(password_out, password_cap);
    if (password_len_out) {
        *password_len_out = 0;
    }
    if (!vault || !pm_id_is_valid(id) || !password_out) {
        return PM_ERR_INVALID_ARG;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    memset(blob, 0, sizeof(blob));
    pm_status_t st = pm_vault_read_record(vault, id, blob, &blob_len);
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        return st;
    }

    pm_record_info_t info;
    st = pm_record_parse_blob(blob, blob_len, id, &info);
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        return PM_ERR_CORRUPT;
    }

    uint8_t plaintext[PM_RECORD_PASSWORD_MAX + 1u];
    memset(plaintext, 0, sizeof(plaintext));
    int rc = vault->ops.aes_gcm_decrypt(vault->ops.ctx,
                                        vault->vault_key, info.nonce,
                                        blob, info.header_len,
                                        &blob[info.ciphertext_offset], info.ciphertext_len,
                                        info.tag,
                                        plaintext);
    if (rc != 0) {
        pm_secure_zero(plaintext, sizeof(plaintext));
        pm_secure_zero(blob, sizeof(blob));
        return PM_ERR_CORRUPT;
    }
    plaintext[info.ciphertext_len] = '\0';
    if (pm_validate_password((const char *)plaintext, info.ciphertext_len) != PM_OK) {
        pm_secure_zero(plaintext, sizeof(plaintext));
        pm_secure_zero(blob, sizeof(blob));
        return PM_ERR_CORRUPT;
    }
    if (password_cap < info.ciphertext_len + 1u) {
        pm_secure_zero(plaintext, sizeof(plaintext));
        pm_secure_zero(blob, sizeof(blob));
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(password_out, plaintext, info.ciphertext_len);
    password_out[info.ciphertext_len] = '\0';
    if (password_len_out) {
        *password_len_out = info.ciphertext_len;
    }
    pm_secure_zero(plaintext, sizeof(plaintext));
    pm_secure_zero(blob, sizeof(blob));
    return PM_OK;
}

pm_status_t pm_vault_list(pm_vault_t *vault, pm_entry_t *entries,
                          size_t max_entries, size_t *count_out)
{
    if (!vault || !entries || !count_out) {
        return PM_ERR_INVALID_ARG;
    }
    *count_out = 0;

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t count = 0;
    for (uint8_t id = PM_ID_MIN; id <= PM_ID_MAX; id++) {
        bool exists = false;
        pm_status_t st = pm_vault_exists(vault, id, &exists);
        if (st != PM_OK) {
            pm_secure_zero(entries, max_entries * sizeof(*entries));
            return st;
        }
        if (!exists) {
            continue;
        }
        if (count >= max_entries) {
            pm_secure_zero(entries, max_entries * sizeof(*entries));
            return PM_ERR_BUFFER_TOO_SMALL;
        }
        size_t blob_len = 0;
        memset(blob, 0, sizeof(blob));
        st = pm_vault_read_record(vault, id, blob, &blob_len);
        pm_record_info_t info;
        if (st == PM_OK) {
            st = pm_record_parse_blob(blob, blob_len, id, &info);
        }
        pm_secure_zero(blob, sizeof(blob));
        if (st != PM_OK) {
            pm_secure_zero(entries, max_entries * sizeof(*entries));
            return (st == PM_ERR_STORAGE || st == PM_ERR_INVALID_ARG)
                       ? st
                       : PM_ERR_CORRUPT;
        }
        pm_entry_t *entry = &entries[count];
        memset(entry, 0, sizeof(*entry));
        entry->id = id;
        memcpy(entry->name, info.name, info.name_len);
        entry->name[info.name_len] = '\0';
        count++;
    }
    *count_out = count;
    return PM_OK;
}

pm_status_t pm_vault_delete(pm_vault_t *vault, uint8_t id)
{
    if (!vault || !pm_id_is_valid(id)) {
        return PM_ERR_INVALID_ARG;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }
    bool exists = false;
    pm_status_t st = pm_vault_exists(vault, id, &exists);
    if (st != PM_OK) {
        return st;
    }
    if (!exists) {
        return PM_ERR_NOT_FOUND;
    }
    char key[PM_RECORD_KEY_SIZE];
    if (!pm_record_key(id, key)) {
        return PM_ERR_INVALID_ARG;
    }
    int r = vault->ops.kv_erase(vault->ops.ctx, key);
    if (r != 0) {
        return PM_ERR_STORAGE;
    }
    return PM_OK;
}

static void pm_zero_out(uint8_t *out, size_t cap)
{
    if (out && cap > 0) {
        pm_secure_zero(out, cap);
    }
}

pm_status_t pm_vault_read_raw_meta(pm_vault_t *vault,
                                   uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!vault || !out || !out_len) {
        pm_zero_out(out, out_cap);
        return PM_ERR_INVALID_ARG;
    }

    uint8_t blob[PM_META_BLOB_LEN];
    size_t len = 0;
    int r = vault->ops.kv_read(vault->ops.ctx, PM_META_NVS_KEY,
                               blob, sizeof(blob), &len);
    if (r == 1) {
        pm_zero_out(out, out_cap);
        return PM_ERR_NOT_INITIALIZED;
    }
    if (r < 0) {
        pm_zero_out(out, out_cap);
        return PM_ERR_STORAGE;
    }
    pm_meta_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    pm_status_t st = (len == PM_META_BLOB_LEN)
                         ? pm_meta_parse_blob(blob, len, &fields)
                         : PM_ERR_CORRUPT;
    pm_secure_zero(&fields, sizeof(fields));
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_CORRUPT;
    }
    if (out_cap < PM_META_BLOB_LEN) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(out, blob, PM_META_BLOB_LEN);
    *out_len = PM_META_BLOB_LEN;
    pm_secure_zero(blob, sizeof(blob));
    return PM_OK;
}

pm_status_t pm_vault_read_raw_record(pm_vault_t *vault, uint8_t id,
                                     uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!vault || !out || !out_len || !pm_id_is_valid(id)) {
        pm_zero_out(out, out_cap);
        return PM_ERR_INVALID_ARG;
    }
    char key[PM_RECORD_KEY_SIZE];
    if (!pm_record_key(id, key)) {
        pm_zero_out(out, out_cap);
        return PM_ERR_INVALID_ARG;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    memset(blob, 0, sizeof(blob));
    size_t len = 0;
    int r = vault->ops.kv_read(vault->ops.ctx, key, blob, sizeof(blob), &len);
    if (r == 1) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_NOT_FOUND;
    }
    if (r < 0) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_STORAGE;
    }
    pm_record_info_t info;
    memset(&info, 0, sizeof(info));
    pm_status_t st = (len >= PM_RECORD_BLOB_MIN && len <= PM_RECORD_BLOB_MAX)
                         ? pm_record_parse_blob(blob, len, id, &info)
                         : PM_ERR_CORRUPT;
    memset(&info, 0, sizeof(info));
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_CORRUPT;
    }
    if (out_cap < len) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(out, blob, len);
    *out_len = len;
    pm_secure_zero(blob, sizeof(blob));
    return PM_OK;
}

pm_status_t pm_vault_backup_index(pm_vault_t *vault,
                                  uint8_t out[PM_BACKUP_INDEX_LEN])
{
    if (out) {
        memset(out, 0, PM_BACKUP_INDEX_LEN);
    }
    if (!vault || !out) {
        return PM_ERR_INVALID_ARG;
    }

    uint8_t meta[PM_META_BLOB_LEN];
    size_t meta_len = 0;
    pm_status_t st = pm_vault_read_raw_meta(vault, meta, sizeof(meta), &meta_len);
    pm_secure_zero(meta, sizeof(meta));
    if (st == PM_ERR_NOT_INITIALIZED) {
        return PM_OK;
    }
    if (st != PM_OK) {
        return (st == PM_ERR_STORAGE) ? PM_ERR_STORAGE : PM_ERR_CORRUPT;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    for (uint8_t id = PM_ID_MIN; id <= PM_ID_MAX; id++) {
        char key[PM_RECORD_KEY_SIZE];
        if (!pm_record_key(id, key)) {
            continue;
        }
        memset(blob, 0, sizeof(blob));
        size_t len = 0;
        int r = vault->ops.kv_read(vault->ops.ctx, key, blob, sizeof(blob), &len);
        if (r == 0 && len >= PM_RECORD_BLOB_MIN && len <= PM_RECORD_BLOB_MAX) {
            pm_record_info_t info;
            memset(&info, 0, sizeof(info));
            if (pm_record_parse_blob(blob, len, id, &info) == PM_OK) {
                uint8_t bit = (uint8_t)(id - 1u);
                out[bit / 8u] |= (uint8_t)(1u << (bit % 8u));
            }
            memset(&info, 0, sizeof(info));
        }
    }
    pm_secure_zero(blob, sizeof(blob));
    return PM_OK;
}
