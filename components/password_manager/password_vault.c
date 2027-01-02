/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable encrypted password vault core.
 *
 * Name-keyed physical storage:
 *   - metadata blob: NVS key "meta" (reserved, case-insensitive)
 *   - record blob:   NVS key == trimmed plaintext record name (1..15 bytes)
 * Records are structurally valid v3 blobs whose stored trimmed name exactly
 * equals the NVS key. Legacy rNN/v2 blobs are ignored (no migration) while a
 * legitimate name such as "r01" still works. Ambiguous canonical names or
 * valid-looking v3 blobs stored under a mismatched/malformed key fail closed.
 * There are no numeric record IDs anywhere.
 */

#include "password_vault.h"

#include <stdlib.h>
#include <string.h>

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
           ops->kv_exists &&
           ops->kv_iterate;
}

void pm_vault_control_encode(const pm_vault_control_t *control,
                             uint8_t out[PM_CONTROL_BLOB_LEN])
{
    if (!control || !out) {
        return;
    }
    memset(out, 0, PM_CONTROL_BLOB_LEN);
    out[0] = (uint8_t)PM_CONTROL_MAGIC_0;
    out[1] = (uint8_t)PM_CONTROL_MAGIC_1;
    out[2] = (uint8_t)PM_CONTROL_FORMAT_VERSION;
    out[3] = control->active_slot;
    for (size_t i = 0; i < 8u; i++) {
        out[PM_CONTROL_REVISION_OFFSET + i] =
            (uint8_t)((control->revision >> (i * 8u)) & 0xFFu);
    }
}

pm_status_t pm_vault_control_decode(const uint8_t *blob, size_t len,
                                    pm_vault_control_t *out)
{
    if (!blob || !out) {
        return PM_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (len != PM_CONTROL_BLOB_LEN) {
        return PM_ERR_CORRUPT;
    }
    if (blob[0] != (uint8_t)PM_CONTROL_MAGIC_0 ||
        blob[1] != (uint8_t)PM_CONTROL_MAGIC_1 ||
        blob[2] != (uint8_t)PM_CONTROL_FORMAT_VERSION ||
        blob[3] > PM_VAULT_SLOT_B) {
        return PM_ERR_CORRUPT;
    }
    for (size_t i = 4u; i < PM_CONTROL_REVISION_OFFSET; i++) {
        if (blob[i] != 0u) {
            return PM_ERR_CORRUPT;
        }
    }
    uint64_t revision = 0;
    for (size_t i = 0; i < 8u; i++) {
        revision |= ((uint64_t)blob[PM_CONTROL_REVISION_OFFSET + i]) << (i * 8u);
    }
    out->present = true;
    out->active_slot = blob[3];
    out->revision = revision;
    return PM_OK;
}

static pm_status_t pm_vault_require_integrity(pm_vault_t *vault);

typedef struct {
    bool reserved;
    uint64_t previous;
} pm_revision_txn_t;

static pm_status_t pm_vault_revision_reserve(pm_vault_t *vault,
                                             pm_revision_txn_t *txn)
{
    if (!vault || !txn) {
        return PM_ERR_INVALID_ARG;
    }
    memset(txn, 0, sizeof(*txn));
    if (!vault->ops.revision_read && !vault->ops.revision_write) {
        return PM_OK;
    }
    if (!vault->ops.revision_read || !vault->ops.revision_write) {
        return PM_ERR_STORAGE;
    }
    uint64_t current = 0;
    if (vault->ops.revision_read(vault->ops.ctx, &current) != 0) {
        return PM_ERR_STORAGE;
    }
    if (current == UINT64_MAX) {
        return PM_ERR_STORAGE;
    }
    int rc = vault->ops.revision_write(vault->ops.ctx, current + 1u);
    if (rc == PM_KV_ERR_FULL) {
        return PM_ERR_FULL;
    }
    if (rc != 0) {
        return PM_ERR_STORAGE;
    }
    txn->reserved = true;
    txn->previous = current;
    return PM_OK;
}

static void pm_vault_revision_rollback(pm_vault_t *vault,
                                       pm_revision_txn_t *txn)
{
    if (!vault || !txn || !txn->reserved) {
        return;
    }
    txn->reserved = false;
    (void)vault->ops.revision_write(vault->ops.ctx, txn->previous);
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

pm_status_t pm_vault_get_revision(pm_vault_t *vault, uint64_t *revision_out)
{
    if (!vault || !revision_out) {
        return PM_ERR_INVALID_ARG;
    }
    *revision_out = 0;
    if (!vault->ops.revision_read) {
        return PM_OK;
    }
    uint64_t revision = 0;
    if (vault->ops.revision_read(vault->ops.ctx, &revision) != 0) {
        return PM_ERR_STORAGE;
    }
    *revision_out = revision;
    return PM_OK;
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
    bool keep_revision = false;
    pm_revision_txn_t revision_txn;
    memset(&revision_txn, 0, sizeof(revision_txn));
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
    st = pm_vault_require_integrity(vault);
    if (st != PM_OK) {
        return st;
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

    st = pm_vault_revision_reserve(vault, &revision_txn);
    if (st != PM_OK) {
        goto cleanup;
    }

    uint8_t blob[PM_META_BLOB_LEN];
    pm_meta_build_blob(&fields, blob);
    rc = vault->ops.kv_write(vault->ops.ctx, PM_META_NVS_KEY, blob, sizeof(blob));
    if (rc != 0) {
        pm_secure_zero(blob, sizeof(blob));
        st = (rc == PM_KV_ERR_FULL) ? PM_ERR_FULL : PM_ERR_STORAGE;
        keep_revision =
            (vault->ops.kv_exists(vault->ops.ctx, PM_META_NVS_KEY) != 0);
        goto cleanup;
    }
    pm_secure_zero(blob, sizeof(blob));

    memcpy(vault->vault_key, vault_key, sizeof(vault->vault_key));
    vault->unlocked = true;
    st = PM_OK;

cleanup:
    pm_secure_zero(vault_key, sizeof(vault_key));
    pm_secure_zero(kek, sizeof(kek));
    pm_secure_zero(aad, sizeof(aad));
    pm_secure_zero(&fields, sizeof(fields));
    if (st != PM_OK) {
        if (!keep_revision) {
            pm_vault_revision_rollback(vault, &revision_txn);
        }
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
    pm_secure_zero(aad, sizeof(aad));
    pm_secure_zero(&fields, sizeof(fields));
    pm_secure_zero(blob, sizeof(blob));
    if (st != PM_OK) {
        pm_vault_lock(vault);
    }
    return st;
}

pm_status_t pm_vault_admin_authenticate(pm_vault_t *vault,
                                        const char *local_password, size_t local_len,
                                        uint8_t key_out[PM_KEY_LEN])
{
    if (!vault || !local_password || !key_out) {
        return PM_ERR_INVALID_ARG;
    }
    memset(key_out, 0, PM_KEY_LEN);
    pm_status_t st = pm_validate_local_password(local_password, local_len);
    if (st != PM_OK) {
        return st;
    }

    uint64_t now_ms = vault->ops.now_ms(vault->ops.ctx);
    if (!pm_lockout_can_attempt(&vault->lockout, now_ms)) {
        return PM_ERR_LOCKED;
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
    memset(kek, 0, sizeof(kek));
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
                                    key_out);
    if (rc != 0) {
        st = PM_ERR_AUTH;
        pm_lockout_record_failure(&vault->lockout, now_ms);
        pm_secure_zero(key_out, PM_KEY_LEN);
        goto cleanup;
    }

    pm_lockout_record_success(&vault->lockout);
    st = PM_OK;

cleanup:
    pm_secure_zero(kek, sizeof(kek));
    pm_secure_zero(aad, sizeof(aad));
    pm_secure_zero(&fields, sizeof(fields));
    pm_secure_zero(blob, sizeof(blob));
    if (st != PM_OK) {
        pm_secure_zero(key_out, PM_KEY_LEN);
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

/* ------------------------------------------------------------------------- */
/* Name-keyed record enumeration and integrity                               */
/* ------------------------------------------------------------------------- */

static void pm_free_entries(pm_entry_t *entries, size_t count)
{
    if (!entries) {
        return;
    }
    if (count > 0) {
        pm_secure_zero(entries, count * sizeof(*entries));
    }
    free(entries);
}

static int pm_entry_compare(const pm_entry_t *a, const pm_entry_t *b)
{
    return pm_name_canonical_compare(a->name, a->name_len,
                                     b->name, b->name_len);
}

static void pm_sort_entries(pm_entry_t *entries, size_t count)
{
    if (!entries || count < 2u) {
        return;
    }
    for (size_t i = 1u; i < count; i++) {
        pm_entry_t key = entries[i];
        size_t j = i;
        while (j > 0u && pm_entry_compare(&entries[j - 1u], &key) > 0) {
            entries[j] = entries[j - 1u];
            j--;
        }
        entries[j] = key;
    }
}

typedef struct {
    pm_vault_t *vault;
    pm_entry_t *entries;
    size_t count;
    size_t capacity;
    pm_status_t status;
} pm_collect_ctx_t;

static int pm_collect_cb(void *arg, const char *key)
{
    pm_collect_ctx_t *ctx = (pm_collect_ctx_t *)arg;
    if (!key) {
        return 0;
    }
    size_t key_len = 0;
    while (key_len < PM_NVS_KEY_SIZE && key[key_len] != '\0') {
        key_len++;
    }
    if (key_len < PM_NAME_MIN_LEN || key_len > PM_NVS_KEY_MAX_LEN) {
        return 0;
    }
    if (strcmp(key, PM_META_NVS_KEY) == 0) {
        return 0;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    memset(blob, 0, sizeof(blob));
    size_t len = 0;
    int r = ctx->vault->ops.kv_read(ctx->vault->ops.ctx, key,
                                    blob, sizeof(blob), &len);
    if (r == 1) {
        pm_secure_zero(blob, sizeof(blob));
        return 0;
    }
    if (r < 0) {
        pm_secure_zero(blob, sizeof(blob));
        ctx->status = PM_ERR_STORAGE;
        return -1;
    }
    if (len < PM_RECORD_BLOB_MIN || len > PM_RECORD_BLOB_MAX) {
        pm_secure_zero(blob, sizeof(blob));
        return 0;
    }

    pm_record_info_t info;
    memset(&info, 0, sizeof(info));
    if (pm_record_parse_blob(blob, len, &info) != PM_OK) {
        /* Legacy v2 or structurally invalid blob: ignored, never migrated. */
        pm_secure_zero(&info, sizeof(info));
        pm_secure_zero(blob, sizeof(blob));
        return 0;
    }

    bool key_ok = info.name_len == key_len &&
                  memcmp(info.name, key, key_len) == 0 &&
                  !pm_name_is_reserved(key, key_len) &&
                  pm_validate_name(key, key_len) == PM_OK &&
                  key[0] != ' ' && key[key_len - 1u] != ' ';
    if (!key_ok) {
        /* A structurally valid v3 blob whose stored name/key binding is
         * malformed or ambiguous fails closed rather than being skipped. */
        pm_secure_zero(&info, sizeof(info));
        pm_secure_zero(blob, sizeof(blob));
        ctx->status = PM_ERR_CORRUPT;
        return -1;
    }

    if (ctx->count == ctx->capacity) {
        size_t new_cap = ctx->capacity ? ctx->capacity * 2u : 8u;
        size_t new_bytes = new_cap * sizeof(*ctx->entries);
        pm_entry_t *grown = realloc(ctx->entries, new_bytes);
        if (!grown) {
            pm_secure_zero(&info, sizeof(info));
            pm_secure_zero(blob, sizeof(blob));
            ctx->status = PM_ERR_STORAGE;
            return -1;
        }
        ctx->entries = grown;
        ctx->capacity = new_cap;
    }

    pm_entry_t *entry = &ctx->entries[ctx->count];
    memset(entry, 0, sizeof(*entry));
    memcpy(entry->name, info.name, info.name_len);
    entry->name[info.name_len] = '\0';
    entry->name_len = info.name_len;
    ctx->count++;
    pm_secure_zero(&info, sizeof(info));
    pm_secure_zero(blob, sizeof(blob));
    return 0;
}

static pm_status_t pm_vault_collect_sorted(pm_vault_t *vault,
                                           pm_entry_t **out_entries,
                                           size_t *out_count)
{
    if (out_entries) {
        *out_entries = NULL;
    }
    if (out_count) {
        *out_count = 0;
    }
    if (!vault || !out_entries || !out_count) {
        return PM_ERR_INVALID_ARG;
    }
    pm_collect_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.vault = vault;
    ctx.status = PM_OK;
    int r = vault->ops.kv_iterate(vault->ops.ctx, pm_collect_cb, &ctx);
    if (r < 0 || ctx.status != PM_OK) {
        pm_status_t st = ctx.status != PM_OK ? ctx.status : PM_ERR_STORAGE;
        pm_free_entries(ctx.entries, ctx.count);
        return st;
    }
    pm_sort_entries(ctx.entries, ctx.count);
    for (size_t i = 1u; i < ctx.count; i++) {
        if (pm_entry_compare(&ctx.entries[i - 1u], &ctx.entries[i]) == 0) {
            pm_free_entries(ctx.entries, ctx.count);
            return PM_ERR_CORRUPT;
        }
    }
    *out_entries = ctx.entries;
    *out_count = ctx.count;
    return PM_OK;
}

static pm_status_t pm_vault_require_integrity(pm_vault_t *vault)
{
    pm_entry_t *entries = NULL;
    size_t count = 0;
    pm_status_t st = pm_vault_collect_sorted(vault, &entries, &count);
    if (st != PM_OK) {
        return st;
    }
    pm_free_entries(entries, count);
    return PM_OK;
}

static pm_status_t pm_prepare_name(const char *name, size_t name_len,
                                   const char **trimmed_out, size_t *trimmed_len_out)
{
    if (!name) {
        return PM_ERR_INVALID_ARG;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_trim_name(name, name_len, &trimmed, &trimmed_len);
    if (trimmed_len < PM_NAME_MIN_LEN || trimmed_len > PM_NAME_MAX_LEN) {
        return PM_ERR_NAME;
    }
    pm_status_t st = pm_validate_name(trimmed, trimmed_len);
    if (st != PM_OK) {
        return st;
    }
    if (pm_name_is_reserved(trimmed, trimmed_len)) {
        return PM_ERR_RESERVED_NAME;
    }
    if (trimmed_out) {
        *trimmed_out = trimmed;
    }
    if (trimmed_len_out) {
        *trimmed_len_out = trimmed_len;
    }
    return PM_OK;
}

static pm_status_t pm_vault_resolve_name(pm_vault_t *vault,
                                         const char *name, size_t name_len,
                                         pm_vault_ref_t *ref_out, bool *found_out)
{
    if (found_out) {
        *found_out = false;
    }
    if (!vault || !found_out) {
        return PM_ERR_INVALID_ARG;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_status_t st = pm_prepare_name(name, name_len, &trimmed, &trimmed_len);
    if (st != PM_OK) {
        return st;
    }

    pm_entry_t *entries = NULL;
    size_t count = 0;
    st = pm_vault_collect_sorted(vault, &entries, &count);
    if (st != PM_OK) {
        return st;
    }
    for (size_t i = 0; i < count; i++) {
        if (pm_name_canonical_equal(entries[i].name, entries[i].name_len,
                                    trimmed, trimmed_len)) {
            if (ref_out) {
                memset(ref_out, 0, sizeof(*ref_out));
                memcpy(ref_out->key, entries[i].name, entries[i].name_len);
                ref_out->key[entries[i].name_len] = '\0';
                ref_out->key_len = (uint8_t)entries[i].name_len;
            }
            *found_out = true;
            break;
        }
    }
    pm_free_entries(entries, count);
    return PM_OK;
}

pm_status_t pm_vault_exists(pm_vault_t *vault,
                            const char *name, size_t name_len,
                            bool *exists)
{
    if (!exists) {
        return PM_ERR_INVALID_ARG;
    }
    return pm_vault_resolve_name(vault, name, name_len, NULL, exists);
}

/* Returns PM_OK with *taken set when the trimmed name collides with an exact
 * NVS key (including a legacy/invalid blob that must never be overwritten) or
 * another valid record's canonical name. */
static pm_status_t pm_vault_name_taken(pm_vault_t *vault,
                                       const char *name, size_t name_len,
                                       const char *exclude_key, bool *taken)
{
    *taken = false;
    char key[PM_NVS_KEY_SIZE];
    memset(key, 0, sizeof(key));
    if (name_len == 0 || name_len > PM_NVS_KEY_MAX_LEN) {
        return PM_ERR_NAME;
    }
    memcpy(key, name, name_len);
    key[name_len] = '\0';

    pm_entry_t *entries = NULL;
    size_t count = 0;
    pm_status_t st = pm_vault_collect_sorted(vault, &entries, &count);
    if (st != PM_OK) {
        pm_secure_zero(key, sizeof(key));
        return st;
    }
    for (size_t i = 0; i < count; i++) {
        if (exclude_key && strcmp(entries[i].name, exclude_key) == 0) {
            continue;
        }
        if (pm_name_canonical_equal(entries[i].name, entries[i].name_len,
                                    name, name_len)) {
            *taken = true;
            break;
        }
    }
    pm_free_entries(entries, count);

    bool same_as_excluded = exclude_key && strcmp(key, exclude_key) == 0;
    if (!*taken && !same_as_excluded) {
        int r = vault->ops.kv_exists(vault->ops.ctx, key);
        if (r < 0) {
            st = PM_ERR_STORAGE;
        } else if (r == 1) {
            *taken = true;
        }
    }
    pm_secure_zero(key, sizeof(key));
    return st;
}

static pm_status_t pm_vault_read_blob_by_key(pm_vault_t *vault, const char *key,
                                             uint8_t blob[PM_RECORD_BLOB_MAX],
                                             size_t *blob_len)
{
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

pm_status_t pm_vault_list(pm_vault_t *vault, pm_entry_t *entries,
                          size_t max_entries, size_t *count_out)
{
    if (!vault || !entries || !count_out) {
        return PM_ERR_INVALID_ARG;
    }
    *count_out = 0;

    pm_entry_t *found = NULL;
    size_t count = 0;
    pm_status_t st = pm_vault_collect_sorted(vault, &found, &count);
    if (st != PM_OK) {
        pm_secure_zero(entries, max_entries * sizeof(*entries));
        return st;
    }
    if (count > max_entries) {
        pm_free_entries(found, count);
        pm_secure_zero(entries, max_entries * sizeof(*entries));
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    for (size_t i = 0; i < count; i++) {
        entries[i] = found[i];
    }
    pm_free_entries(found, count);
    *count_out = count;
    return PM_OK;
}

pm_status_t pm_vault_count(pm_vault_t *vault, size_t *count_out)
{
    if (!count_out) {
        return PM_ERR_INVALID_ARG;
    }
    *count_out = 0;
    if (!vault) {
        return PM_ERR_INVALID_ARG;
    }
    pm_entry_t *entries = NULL;
    size_t count = 0;
    pm_status_t st = pm_vault_collect_sorted(vault, &entries, &count);
    if (st != PM_OK) {
        return st;
    }
    pm_free_entries(entries, count);
    *count_out = count;
    return PM_OK;
}

/* ------------------------------------------------------------------------- */
/* Name-keyed record mutation                                                */
/* ------------------------------------------------------------------------- */

static pm_status_t pm_vault_add_keyed(pm_vault_t *vault,
                                      const uint8_t vault_key[PM_KEY_LEN],
                                      const char *name, size_t name_len,
                                      const char *password, size_t password_len)
{
    if (!vault || !vault_key || !name || !password) {
        return PM_ERR_INVALID_ARG;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_status_t st = pm_prepare_name(name, name_len, &trimmed, &trimmed_len);
    if (st != PM_OK) {
        return st;
    }
    st = pm_validate_password(password, password_len);
    if (st != PM_OK) {
        return st;
    }

    bool taken = false;
    st = pm_vault_name_taken(vault, trimmed, trimmed_len, NULL, &taken);
    if (st != PM_OK) {
        return st;
    }
    if (taken) {
        return PM_ERR_DUPLICATE_NAME;
    }

    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t blob[PM_RECORD_BLOB_MAX];
    uint8_t aad[PM_RECORD_AAD_MAX_LEN];
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t tag[PM_TAG_LEN];
    memset(ciphertext, 0, sizeof(ciphertext));
    memset(blob, 0, sizeof(blob));
    memset(aad, 0, sizeof(aad));
    memset(nonce, 0, sizeof(nonce));
    memset(tag, 0, sizeof(tag));
    size_t aad_len = 0;
    size_t blob_len = 0;
    bool keep_revision = false;
    pm_revision_txn_t revision_txn;
    memset(&revision_txn, 0, sizeof(revision_txn));

    st = pm_record_make_aad(trimmed, trimmed_len, aad, &aad_len);
    if (st != PM_OK) {
        goto cleanup;
    }
    vault->ops.random_bytes(vault->ops.ctx, nonce, sizeof(nonce));
    int rc = vault->ops.aes_gcm_encrypt(vault->ops.ctx,
                                        vault_key, nonce,
                                        aad, aad_len,
                                        (const uint8_t *)password, password_len,
                                        ciphertext, tag);
    if (rc != 0) {
        st = PM_ERR_CRYPTO;
        goto cleanup;
    }
    st = pm_record_build_blob(trimmed, trimmed_len, nonce,
                              ciphertext, password_len, tag,
                              blob, sizeof(blob), &blob_len);
    if (st != PM_OK) {
        goto cleanup;
    }

    st = pm_vault_revision_reserve(vault, &revision_txn);
    if (st != PM_OK) {
        goto cleanup;
    }

    char key[PM_NVS_KEY_SIZE];
    memset(key, 0, sizeof(key));
    memcpy(key, trimmed, trimmed_len);
    key[trimmed_len] = '\0';
    rc = vault->ops.kv_write(vault->ops.ctx, key, blob, blob_len);
    if (rc != 0) {
        st = (rc == PM_KV_ERR_FULL) ? PM_ERR_FULL : PM_ERR_STORAGE;
        keep_revision = (vault->ops.kv_exists(vault->ops.ctx, key) != 0);
    }
    pm_secure_zero(key, sizeof(key));
    if (rc != 0) {
        goto cleanup;
    }
    st = PM_OK;

cleanup:
    if (st != PM_OK && !keep_revision) {
        pm_vault_revision_rollback(vault, &revision_txn);
    }
    pm_secure_zero(ciphertext, sizeof(ciphertext));
    pm_secure_zero(blob, sizeof(blob));
    pm_secure_zero(aad, sizeof(aad));
    pm_secure_zero(nonce, sizeof(nonce));
    pm_secure_zero(tag, sizeof(tag));
    return st;
}

pm_status_t pm_vault_add(pm_vault_t *vault,
                         const char *name, size_t name_len,
                         const char *password, size_t password_len)
{
    if (!vault || !name || !password) {
        return PM_ERR_INVALID_ARG;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }
    return pm_vault_add_keyed(vault, vault->vault_key, name, name_len,
                              password, password_len);
}

pm_status_t pm_vault_manage_add(pm_vault_t *vault,
                                const uint8_t vault_key[PM_KEY_LEN],
                                const char *name, size_t name_len,
                                const char *password, size_t password_len)
{
    return pm_vault_add_keyed(vault, vault_key, name, name_len,
                              password, password_len);
}

pm_status_t pm_vault_decrypt(pm_vault_t *vault,
                             const char *name, size_t name_len,
                             char *password_out, size_t password_cap,
                             size_t *password_len_out)
{
    pm_zero_output(password_out, password_cap);
    if (password_len_out) {
        *password_len_out = 0;
    }
    if (!vault || !name || !password_out) {
        return PM_ERR_INVALID_ARG;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_status_t st = pm_prepare_name(name, name_len, &trimmed, &trimmed_len);
    if (st != PM_OK) {
        return st;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }

    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    st = pm_vault_resolve_name(vault, trimmed, trimmed_len, &ref, &found);
    if (st != PM_OK) {
        return st;
    }
    if (!found) {
        return PM_ERR_NOT_FOUND;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    memset(blob, 0, sizeof(blob));
    st = pm_vault_read_blob_by_key(vault, ref.key, blob, &blob_len);
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        return st;
    }

    pm_record_info_t info;
    memset(&info, 0, sizeof(info));
    st = pm_record_parse_blob(blob, blob_len, &info);
    if (st != PM_OK || info.name_len != ref.key_len ||
        memcmp(info.name, ref.key, ref.key_len) != 0) {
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

pm_status_t pm_vault_delete(pm_vault_t *vault,
                            const char *name, size_t name_len)
{
    if (!vault || !name) {
        return PM_ERR_INVALID_ARG;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_status_t st = pm_prepare_name(name, name_len, &trimmed, &trimmed_len);
    if (st != PM_OK) {
        return st;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }
    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    st = pm_vault_resolve_name(vault, trimmed, trimmed_len, &ref, &found);
    if (st != PM_OK) {
        return st;
    }
    if (!found) {
        return PM_ERR_NOT_FOUND;
    }
    pm_revision_txn_t revision_txn;
    memset(&revision_txn, 0, sizeof(revision_txn));
    st = pm_vault_revision_reserve(vault, &revision_txn);
    if (st != PM_OK) {
        return st;
    }
    int r = vault->ops.kv_erase(vault->ops.ctx, ref.key);
    if (r != 0) {
        /* Roll the revision back only when the old record is still present.
         * If the failed erase removed the key, or presence cannot be probed,
         * the vault may have changed; keep the incremented revision. */
        if (vault->ops.kv_exists(vault->ops.ctx, ref.key) > 0) {
            pm_vault_revision_rollback(vault, &revision_txn);
        }
        return PM_ERR_STORAGE;
    }
    return PM_OK;
}

pm_status_t pm_vault_manage_lookup(pm_vault_t *vault,
                                   const char *name, size_t name_len,
                                   pm_vault_ref_t *out_ref)
{
    if (!vault || !name || !out_ref) {
        return PM_ERR_INVALID_ARG;
    }
    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    pm_status_t st = pm_vault_resolve_name(vault, name, name_len, &ref, &found);
    if (st != PM_OK) {
        return st;
    }
    if (!found) {
        return PM_ERR_NOT_FOUND;
    }
    *out_ref = ref;
    return PM_OK;
}

static bool pm_vault_ref_valid(const pm_vault_ref_t *target)
{
    if (!target ||
        target->key_len < PM_NAME_MIN_LEN ||
        target->key_len > PM_NVS_KEY_MAX_LEN ||
        target->key[target->key_len] != '\0') {
        return false;
    }
    if (target->key[0] == ' ' || target->key[target->key_len - 1u] == ' ') {
        return false;
    }
    if (pm_validate_name(target->key, target->key_len) != PM_OK) {
        return false;
    }
    if (pm_name_is_reserved(target->key, target->key_len)) {
        return false;
    }
    return true;
}

pm_status_t pm_vault_manage_update(pm_vault_t *vault,
                                   const uint8_t vault_key[PM_KEY_LEN],
                                   const pm_vault_ref_t *target,
                                   const char *new_name, size_t new_name_len,
                                   const char *new_password, size_t new_password_len)
{
    if (!vault || !vault_key || !pm_vault_ref_valid(target)) {
        return PM_ERR_INVALID_ARG;
    }

    bool rename = (new_name != NULL && new_name_len > 0);
    bool replace = (new_password != NULL && new_password_len > 0);
    if (!rename && !replace) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t ust = pm_vault_require_integrity(vault);
    if (ust != PM_OK) {
        return ust;
    }

    const char *trimmed_new = NULL;
    size_t trimmed_new_len = 0;
    if (rename) {
        pm_status_t vst = pm_prepare_name(new_name, new_name_len,
                                          &trimmed_new, &trimmed_new_len);
        if (vst != PM_OK) {
            return vst;
        }
        bool taken = false;
        pm_status_t dst = pm_vault_name_taken(vault, trimmed_new, trimmed_new_len,
                                              target->key, &taken);
        if (dst != PM_OK) {
            return dst;
        }
        if (taken) {
            return PM_ERR_DUPLICATE_NAME;
        }
    }
    if (replace) {
        pm_status_t pst = pm_validate_password(new_password, new_password_len);
        if (pst != PM_OK) {
            return pst;
        }
    }

    uint8_t old_blob[PM_RECORD_BLOB_MAX];
    size_t old_len = 0;
    memset(old_blob, 0, sizeof(old_blob));
    pm_status_t st = pm_vault_read_blob_by_key(vault, target->key, old_blob, &old_len);
    if (st != PM_OK) {
        pm_secure_zero(old_blob, sizeof(old_blob));
        return st;
    }
    pm_record_info_t old_info;
    memset(&old_info, 0, sizeof(old_info));
    if (pm_record_parse_blob(old_blob, old_len, &old_info) != PM_OK ||
        old_info.name_len != target->key_len ||
        memcmp(old_info.name, target->key, target->key_len) != 0) {
        pm_secure_zero(&old_info, sizeof(old_info));
        pm_secure_zero(old_blob, sizeof(old_blob));
        return PM_ERR_CORRUPT;
    }

    char old_password[PM_PASSWORD_MAX_LEN + 1];
    memset(old_password, 0, sizeof(old_password));
    const char *plain_password = new_password;
    size_t plain_len = new_password_len;
    pm_status_t result = PM_OK;
    bool keep_revision = false;
    pm_revision_txn_t revision_txn;
    memset(&revision_txn, 0, sizeof(revision_txn));

    if (!replace) {
        int drc = vault->ops.aes_gcm_decrypt(vault->ops.ctx,
                                             vault_key, old_info.nonce,
                                             old_blob, old_info.header_len,
                                             &old_blob[old_info.ciphertext_offset],
                                             old_info.ciphertext_len,
                                             old_info.tag,
                                             (uint8_t *)old_password);
        if (drc != 0) {
            result = PM_ERR_CORRUPT;
            goto cleanup;
        }
        if (pm_validate_password(old_password, old_info.ciphertext_len) != PM_OK) {
            result = PM_ERR_CORRUPT;
            goto cleanup;
        }
        plain_password = old_password;
        plain_len = old_info.ciphertext_len;
    }

    const char *final_name = rename ? trimmed_new : target->key;
    size_t final_name_len = rename ? trimmed_new_len : (size_t)target->key_len;

    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t new_blob[PM_RECORD_BLOB_MAX];
    uint8_t aad[PM_RECORD_AAD_MAX_LEN];
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t tag[PM_TAG_LEN];
    memset(ciphertext, 0, sizeof(ciphertext));
    memset(new_blob, 0, sizeof(new_blob));
    memset(aad, 0, sizeof(aad));
    memset(nonce, 0, sizeof(nonce));
    memset(tag, 0, sizeof(tag));
    size_t aad_len = 0;
    size_t new_blob_len = 0;

    st = pm_record_make_aad(final_name, final_name_len, aad, &aad_len);
    if (st != PM_OK) {
        result = st;
        goto cleanup_new;
    }
    vault->ops.random_bytes(vault->ops.ctx, nonce, sizeof(nonce));
    int erc = vault->ops.aes_gcm_encrypt(vault->ops.ctx,
                                         vault_key, nonce,
                                         aad, aad_len,
                                         (const uint8_t *)plain_password, plain_len,
                                         ciphertext, tag);
    if (erc != 0) {
        result = PM_ERR_CRYPTO;
        goto cleanup_new;
    }
    st = pm_record_build_blob(final_name, final_name_len, nonce,
                              ciphertext, plain_len, tag,
                              new_blob, sizeof(new_blob), &new_blob_len);
    if (st != PM_OK) {
        result = st;
        goto cleanup_new;
    }

    result = pm_vault_revision_reserve(vault, &revision_txn);
    if (result != PM_OK) {
        goto cleanup_new;
    }

    char new_key[PM_NVS_KEY_SIZE];
    memset(new_key, 0, sizeof(new_key));
    memcpy(new_key, final_name, final_name_len);
    new_key[final_name_len] = '\0';

    if (strcmp(new_key, target->key) == 0) {
        int wrc = vault->ops.kv_write(vault->ops.ctx, new_key, new_blob, new_blob_len);
        if (wrc != 0) {
            result = (wrc == PM_KV_ERR_FULL) ? PM_ERR_FULL : PM_ERR_STORAGE;
            /* A failed write can still have changed the existing key. Only
             * roll back when the pre-update bytes are demonstrably intact. */
            uint8_t current[PM_RECORD_BLOB_MAX];
            memset(current, 0, sizeof(current));
            size_t current_len = 0;
            int rr = vault->ops.kv_read(vault->ops.ctx, new_key, current,
                                        sizeof(current), &current_len);
            bool intact = (rr == 0 && current_len == old_len &&
                           memcmp(current, old_blob, old_len) == 0);
            pm_secure_zero(current, sizeof(current));
            if (!intact) {
                keep_revision = true;
            }
        }
    } else {
        int wrc = vault->ops.kv_write(vault->ops.ctx, new_key, new_blob, new_blob_len);
        if (wrc != 0) {
            result = (wrc == PM_KV_ERR_FULL) ? PM_ERR_FULL : PM_ERR_STORAGE;
            /* Rename write failure: clean up the new key. Roll back later only
             * if the cleanup verifies that the new key is gone; a cleanup
             * failure means the vault may have changed and keeps the revision.
             * Report STORAGE when cleanup itself fails. */
            int erc = vault->ops.kv_erase(vault->ops.ctx, new_key);
            /* Erase error is still a clean rollback when the key is confirmed
             * absent; otherwise the new key may remain and revision stays. */
            if (erc != 0 && vault->ops.kv_exists(vault->ops.ctx, new_key) != 0) {
                keep_revision = true;
                result = PM_ERR_STORAGE;
            }
        } else {
            uint8_t verify[PM_RECORD_BLOB_MAX];
            memset(verify, 0, sizeof(verify));
            size_t verify_len = 0;
            int r = vault->ops.kv_read(vault->ops.ctx, new_key, verify, sizeof(verify), &verify_len);
            bool verified = (r == 0 && verify_len == new_blob_len &&
                             memcmp(verify, new_blob, new_blob_len) == 0);
            pm_secure_zero(verify, sizeof(verify));
            if (!verified) {
                int erc = vault->ops.kv_erase(vault->ops.ctx, new_key);
                if (erc != 0 && vault->ops.kv_exists(vault->ops.ctx, new_key) != 0) {
                    keep_revision = true;
                }
                result = PM_ERR_STORAGE;
            } else if (vault->ops.kv_erase(vault->ops.ctx, target->key) != 0) {
                int old_present = vault->ops.kv_exists(vault->ops.ctx, target->key);
                /* Keep the verified new copy unless the old key is
                 * deterministically present (> 0). Absent (0) or a probe
                 * error (< 0) must not delete the only remaining copy. */
                if (old_present > 0) {
                    int erc = vault->ops.kv_erase(vault->ops.ctx, new_key);
                    if (erc != 0 && vault->ops.kv_exists(vault->ops.ctx, new_key) != 0) {
                        keep_revision = true;
                    }
                } else {
                    /* The old key is gone or its presence is unknown: the
                     * verified new copy stays, so the vault changed and the
                     * incremented revision must be retained. */
                    keep_revision = true;
                }
                result = PM_ERR_STORAGE;
            }
        }
    }
    pm_secure_zero(new_key, sizeof(new_key));

cleanup_new:
    pm_secure_zero(ciphertext, sizeof(ciphertext));
    pm_secure_zero(new_blob, sizeof(new_blob));
    pm_secure_zero(aad, sizeof(aad));
    pm_secure_zero(nonce, sizeof(nonce));
    pm_secure_zero(tag, sizeof(tag));
cleanup:
    if (result != PM_OK && !keep_revision) {
        pm_vault_revision_rollback(vault, &revision_txn);
    }
    pm_secure_zero(old_password, sizeof(old_password));
    pm_secure_zero(&old_info, sizeof(old_info));
    pm_secure_zero(old_blob, sizeof(old_blob));
    return result;
}

pm_status_t pm_vault_manage_delete(pm_vault_t *vault, const pm_vault_ref_t *target)
{
    if (!vault || !pm_vault_ref_valid(target)) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t st = pm_vault_require_integrity(vault);
    if (st != PM_OK) {
        return st;
    }
    pm_revision_txn_t revision_txn;
    memset(&revision_txn, 0, sizeof(revision_txn));
    st = pm_vault_revision_reserve(vault, &revision_txn);
    if (st != PM_OK) {
        return st;
    }
    int r = vault->ops.kv_erase(vault->ops.ctx, target->key);
    if (r != 0) {
        /* Retain the reserved revision unless the old record is verified
         * still present (unchanged vault). */
        if (vault->ops.kv_exists(vault->ops.ctx, target->key) > 0) {
            pm_vault_revision_rollback(vault, &revision_txn);
        }
        return PM_ERR_STORAGE;
    }
    return PM_OK;
}

/* ------------------------------------------------------------------------- */
/* Read-only raw backup helpers                                              */
/* ------------------------------------------------------------------------- */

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

static pm_status_t pm_require_meta(pm_vault_t *vault)
{
    uint8_t meta[PM_META_BLOB_LEN];
    size_t meta_len = 0;
    pm_status_t st = pm_vault_read_raw_meta(vault, meta, sizeof(meta), &meta_len);
    pm_secure_zero(meta, sizeof(meta));
    return st;
}

pm_status_t pm_vault_read_raw_record(pm_vault_t *vault,
                                     const char *name, size_t name_len,
                                     uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!vault || !name || !out || !out_len) {
        pm_zero_out(out, out_cap);
        return PM_ERR_INVALID_ARG;
    }

    pm_status_t st = pm_require_meta(vault);
    if (st != PM_OK) {
        pm_zero_out(out, out_cap);
        return st;
    }

    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    st = pm_vault_resolve_name(vault, name, name_len, &ref, &found);
    if (st != PM_OK) {
        pm_zero_out(out, out_cap);
        return st;
    }
    if (!found) {
        pm_zero_out(out, out_cap);
        return PM_ERR_NOT_FOUND;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    memset(blob, 0, sizeof(blob));
    size_t len = 0;
    st = pm_vault_read_blob_by_key(vault, ref.key, blob, &len);
    if (st != PM_OK) {
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return (st == PM_ERR_NOT_FOUND) ? PM_ERR_NOT_FOUND : st;
    }
    pm_record_info_t info;
    memset(&info, 0, sizeof(info));
    st = pm_record_parse_blob(blob, len, &info);
    if (st != PM_OK ||
        info.name_len != ref.key_len ||
        memcmp(info.name, ref.key, ref.key_len) != 0) {
        pm_secure_zero(&info, sizeof(info));
        pm_secure_zero(blob, sizeof(blob));
        pm_zero_out(out, out_cap);
        return PM_ERR_CORRUPT;
    }
    pm_secure_zero(&info, sizeof(info));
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

pm_status_t pm_vault_snapshot_name_list(pm_vault_t *vault,
                                        uint8_t **out_data, size_t *out_len)
{
    if (out_data) {
        *out_data = NULL;
    }
    if (out_len) {
        *out_len = 0;
    }
    if (!vault || !out_data || !out_len) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t st = pm_require_meta(vault);
    if (st != PM_OK) {
        return st;
    }
    pm_entry_t *entries = NULL;
    size_t count = 0;
    st = pm_vault_collect_sorted(vault, &entries, &count);
    if (st != PM_OK) {
        return st;
    }
    size_t total = 0;
    for (size_t i = 0; i < count; i++) {
        size_t entry_len = 1u + entries[i].name_len;
        if (total > (size_t)-1 - entry_len) {
            pm_free_entries(entries, count);
            return PM_ERR_STORAGE;
        }
        total += entry_len;
    }
    uint8_t *data = NULL;
    if (total > 0) {
        data = malloc(total);
        if (!data) {
            pm_free_entries(entries, count);
            return PM_ERR_STORAGE;
        }
        size_t pos = 0;
        for (size_t i = 0; i < count; i++) {
            data[pos++] = (uint8_t)entries[i].name_len;
            memcpy(&data[pos], entries[i].name, entries[i].name_len);
            pos += entries[i].name_len;
        }
    }
    pm_free_entries(entries, count);
    *out_data = data;
    *out_len = total;
    return PM_OK;
}

pm_status_t pm_vault_name_list_len(pm_vault_t *vault, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!vault || !out_len) {
        return PM_ERR_INVALID_ARG;
    }
    uint8_t *data = NULL;
    size_t len = 0;
    pm_status_t st = pm_vault_snapshot_name_list(vault, &data, &len);
    if (st != PM_OK) {
        return st;
    }
    if (data) {
        pm_secure_zero(data, len);
        free(data);
    }
    *out_len = len;
    return PM_OK;
}

pm_status_t pm_vault_read_name_list(pm_vault_t *vault,
                                    uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!vault || !out || !out_len) {
        pm_zero_out(out, out_cap);
        return PM_ERR_INVALID_ARG;
    }
    uint8_t *snapshot = NULL;
    size_t len = 0;
    pm_status_t st = pm_vault_snapshot_name_list(vault, &snapshot, &len);
    if (st != PM_OK) {
        pm_zero_out(out, out_cap);
        return st;
    }
    if (out_cap < len) {
        if (snapshot) {
            pm_secure_zero(snapshot, len);
            free(snapshot);
        }
        pm_zero_out(out, out_cap);
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    if (len > 0) {
        memcpy(out, snapshot, len);
        pm_secure_zero(snapshot, len);
        free(snapshot);
    }
    *out_len = len;
    return PM_OK;
}
