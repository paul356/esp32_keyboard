/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable encrypted password vault core.
 *
 * Name-keyed physical storage:
 *   - metadata blob: NVS key "meta" (reserved, case-insensitive)
 *   - record blob:   NVS key == trimmed plaintext record name (1..15 bytes)
 * Records whose stored blob name does not exactly equal the NVS key are
 * ignored; this excludes legacy rNN records (no migration) while still
 * supporting a legitimate name such as "r01". The numeric header ID is only
 * metadata used by on-device menus and baseline backup selector mapping.
 */

#include "password_vault.h"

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

static pm_status_t pm_vault_require_unique_ids(pm_vault_t *vault);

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
    st = pm_vault_require_unique_ids(vault);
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
    pm_secure_zero(aad, sizeof(aad));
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
/* Name-keyed record enumeration                                             */
/* ------------------------------------------------------------------------- */

typedef int (*pm_record_visit_fn)(void *cb_ctx,
                                  const char *key, size_t key_len,
                                  const pm_record_info_t *info,
                                  const uint8_t *blob, size_t blob_len);

typedef struct {
    pm_vault_t *vault;
    pm_record_visit_fn fn;
    void *cb_ctx;
    pm_status_t status;
} pm_visit_ctx_t;

static int pm_vault_visit_key(void *arg, const char *key)
{
    pm_visit_ctx_t *vc = (pm_visit_ctx_t *)arg;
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
    if (key[0] == ' ' || key[key_len - 1u] == ' ') {
        return 0;
    }
    if (pm_name_is_reserved(key, key_len) ||
        pm_validate_name(key, key_len) != PM_OK) {
        return 0;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t len = 0;
    int r = vc->vault->ops.kv_read(vc->vault->ops.ctx, key, blob, sizeof(blob), &len);
    if (r == 1) {
        return 0;
    }
    if (r < 0) {
        vc->status = PM_ERR_STORAGE;
        return -1;
    }

    int cbret = 0;
    if (len >= PM_RECORD_BLOB_MIN && len <= PM_RECORD_BLOB_MAX) {
        pm_record_info_t info;
        memset(&info, 0, sizeof(info));
        if (pm_record_parse_blob(blob, len, 0, &info) == PM_OK &&
            info.name_len == key_len &&
            memcmp(info.name, key, key_len) == 0) {
            cbret = vc->fn(vc->cb_ctx, key, key_len, &info, blob, len);
            memset(&info, 0, sizeof(info));
        }
    }
    pm_secure_zero(blob, sizeof(blob));
    if (cbret < 0) {
        if (vc->status == PM_OK) {
            vc->status = PM_ERR_STORAGE;
        }
        return -1;
    }
    return cbret > 0 ? 1 : 0;
}

static pm_status_t pm_vault_visit_records(pm_vault_t *vault,
                                          pm_record_visit_fn fn, void *cb_ctx)
{
    pm_visit_ctx_t vc;
    memset(&vc, 0, sizeof(vc));
    vc.vault = vault;
    vc.fn = fn;
    vc.cb_ctx = cb_ctx;
    vc.status = PM_OK;
    int r = vault->ops.kv_iterate(vault->ops.ctx, pm_vault_visit_key, &vc);
    if (r < 0 || vc.status != PM_OK) {
        return vc.status != PM_OK ? vc.status : PM_ERR_STORAGE;
    }
    return PM_OK;
}

typedef struct {
    uint8_t want_id;
    pm_vault_ref_t ref;
    int count;
    pm_status_t status;
} pm_find_id_ctx_t;

static int pm_find_id_cb(void *arg, const char *key, size_t key_len,
                         const pm_record_info_t *info,
                         const uint8_t *blob, size_t blob_len)
{
    (void)blob;
    (void)blob_len;
    pm_find_id_ctx_t *ctx = (pm_find_id_ctx_t *)arg;
    if (info->id != ctx->want_id) {
        return 0;
    }
    ctx->count++;
    if (ctx->count == 1) {
        memset(&ctx->ref, 0, sizeof(ctx->ref));
        memcpy(ctx->ref.key, key, key_len);
        ctx->ref.key[key_len] = '\0';
        ctx->ref.key_len = (uint8_t)key_len;
        ctx->ref.id = info->id;
        return 0;
    }
    ctx->status = PM_ERR_CORRUPT;
    return 1;
}

static pm_status_t pm_vault_resolve_id(pm_vault_t *vault, uint8_t id,
                                       pm_vault_ref_t *ref_out, bool *found)
{
    if (found) {
        *found = false;
    }
    if (!vault || !pm_id_is_valid(id) || !found) {
        return PM_ERR_INVALID_ARG;
    }
    pm_find_id_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.want_id = id;
    ctx.status = PM_OK;
    pm_status_t st = pm_vault_visit_records(vault, pm_find_id_cb, &ctx);
    if (st != PM_OK) {
        return st;
    }
    if (ctx.status != PM_OK) {
        return ctx.status;
    }
    if (ctx.count == 1) {
        *found = true;
        if (ref_out) {
            *ref_out = ctx.ref;
        }
    }
    return PM_OK;
}

pm_status_t pm_vault_exists(pm_vault_t *vault, uint8_t id, bool *exists)
{
    if (!exists) {
        return PM_ERR_INVALID_ARG;
    }
    return pm_vault_resolve_id(vault, id, NULL, exists);
}

typedef struct {
    const char *name;
    size_t name_len;
    const char *exclude_key;
    bool duplicate;
    pm_status_t status;
} pm_canonical_dup_ctx_t;

static int pm_canonical_dup_cb(void *arg, const char *key, size_t key_len,
                               const pm_record_info_t *info,
                               const uint8_t *blob, size_t blob_len)
{
    (void)blob;
    (void)blob_len;
    pm_canonical_dup_ctx_t *ctx = (pm_canonical_dup_ctx_t *)arg;
    if (ctx->exclude_key && strcmp(key, ctx->exclude_key) == 0) {
        return 0;
    }
    if (pm_name_canonical_equal(info->name, info->name_len,
                                ctx->name, ctx->name_len)) {
        ctx->duplicate = true;
        return 1;
    }
    (void)key_len;
    return 0;
}

/* Returns PM_OK with *taken set when the trimmed name collides with an exact
 * NVS key or another record's canonical name. Legacy rNN keys do not match
 * any canonical record name unless the new name itself is literally rNN. */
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

    bool same_as_excluded = exclude_key && strcmp(key, exclude_key) == 0;
    if (!same_as_excluded) {
        int r = vault->ops.kv_exists(vault->ops.ctx, key);
        if (r < 0) {
            return PM_ERR_STORAGE;
        }
        if (r == 1) {
            *taken = true;
            return PM_OK;
        }
    }

    pm_canonical_dup_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.name = name;
    ctx.name_len = name_len;
    ctx.exclude_key = exclude_key;
    ctx.status = PM_OK;
    pm_status_t st = pm_vault_visit_records(vault, pm_canonical_dup_cb, &ctx);
    if (st != PM_OK) {
        return st;
    }
    if (ctx.status != PM_OK) {
        return ctx.status;
    }
    if (ctx.duplicate) {
        *taken = true;
    }
    return PM_OK;
}

typedef struct {
    uint8_t presence[PM_ID_MAX + 1u];
    pm_status_t status;
} pm_presence_ctx_t;

static int pm_presence_cb(void *arg, const char *key, size_t key_len,
                          const pm_record_info_t *info,
                          const uint8_t *blob, size_t blob_len)
{
    (void)key;
    (void)key_len;
    (void)blob;
    (void)blob_len;
    pm_presence_ctx_t *ctx = (pm_presence_ctx_t *)arg;
    if (!pm_id_is_valid(info->id) || ctx->presence[info->id] != 0) {
        ctx->status = PM_ERR_CORRUPT;
        return 1;
    }
    ctx->presence[info->id] = 1u;
    return 0;
}

static pm_status_t pm_vault_presence(pm_vault_t *vault, pm_presence_ctx_t *presence)
{
    memset(presence, 0, sizeof(*presence));
    presence->status = PM_OK;
    pm_status_t st = pm_vault_visit_records(vault, pm_presence_cb, presence);
    if (st != PM_OK) {
        return st;
    }
    if (presence->status != PM_OK) {
        return presence->status;
    }
    return PM_OK;
}

static pm_status_t pm_vault_require_unique_ids(pm_vault_t *vault)
{
    pm_presence_ctx_t presence;
    return pm_vault_presence(vault, &presence);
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
    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    pm_status_t st = pm_vault_resolve_id(vault, id, &ref, &found);
    if (st != PM_OK) {
        return st;
    }
    if (!found) {
        return PM_ERR_NOT_FOUND;
    }
    if (name_cap < (size_t)ref.key_len + 1u) {
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(name_out, ref.key, ref.key_len);
    name_out[ref.key_len] = '\0';
    if (name_len_out) {
        *name_len_out = ref.key_len;
    }
    return PM_OK;
}

typedef struct {
    pm_entry_t *entries;
    size_t max_entries;
    size_t count;
    bool overflow;
    bool seen[PM_ID_MAX + 1u];
    pm_status_t status;
} pm_list_ctx_t;

static int pm_list_cb(void *arg, const char *key, size_t key_len,
                      const pm_record_info_t *info,
                      const uint8_t *blob, size_t blob_len)
{
    (void)key;
    (void)blob;
    (void)blob_len;
    pm_list_ctx_t *ctx = (pm_list_ctx_t *)arg;
    uint8_t id = info->id;
    if (!pm_id_is_valid(id) || ctx->seen[id]) {
        ctx->status = PM_ERR_CORRUPT;
        return 1;
    }
    ctx->seen[id] = true;
    if (ctx->count >= ctx->max_entries) {
        ctx->overflow = true;
        return 0;
    }
    pm_entry_t *entry = &ctx->entries[ctx->count];
    memset(entry, 0, sizeof(*entry));
    entry->id = id;
    memcpy(entry->name, key, key_len);
    entry->name[key_len] = '\0';
    ctx->count++;
    return 0;
}

pm_status_t pm_vault_list(pm_vault_t *vault, pm_entry_t *entries,
                          size_t max_entries, size_t *count_out)
{
    if (!vault || !entries || !count_out) {
        return PM_ERR_INVALID_ARG;
    }
    *count_out = 0;

    pm_list_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.entries = entries;
    ctx.max_entries = max_entries;
    ctx.status = PM_OK;
    pm_status_t st = pm_vault_visit_records(vault, pm_list_cb, &ctx);
    if (st == PM_OK && ctx.status != PM_OK) {
        st = ctx.status;
    }
    if (st != PM_OK) {
        pm_secure_zero(entries, max_entries * sizeof(*entries));
        return st;
    }
    if (ctx.overflow) {
        pm_secure_zero(entries, max_entries * sizeof(*entries));
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    for (size_t i = 1; i < ctx.count; i++) {
        pm_entry_t tmp = entries[i];
        size_t j = i;
        while (j > 0 && entries[j - 1u].id > tmp.id) {
            entries[j] = entries[j - 1u];
            j--;
        }
        entries[j] = tmp;
    }
    *count_out = ctx.count;
    return PM_OK;
}

/* ------------------------------------------------------------------------- */
/* Name-keyed record mutation                                                */
/* ------------------------------------------------------------------------- */

static pm_status_t pm_vault_add_keyed(pm_vault_t *vault,
                                      const uint8_t vault_key[PM_KEY_LEN],
                                      const char *name, size_t name_len,
                                      const char *password, size_t password_len,
                                      uint8_t *out_id)
{
    if (!vault || !vault_key || !name || !password) {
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
    st = pm_validate_password(password, password_len);
    if (st != PM_OK) {
        return st;
    }

    /* Fail closed on duplicate header IDs before any name/ID semantics or
     * writes; presence also supplies the free-ID bitmap below. */
    pm_presence_ctx_t presence;
    st = pm_vault_presence(vault, &presence);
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
    uint8_t id = 0;
    st = pm_find_free_id(presence.presence, sizeof(presence.presence), &id);
    if (st != PM_OK) {
        return st;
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

    st = pm_record_make_aad(id, trimmed, trimmed_len, aad, &aad_len);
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
    st = pm_record_build_blob(id, trimmed, trimmed_len, nonce,
                              ciphertext, password_len, tag,
                              blob, sizeof(blob), &blob_len);
    if (st != PM_OK) {
        goto cleanup;
    }

    char key[PM_NVS_KEY_SIZE];
    memset(key, 0, sizeof(key));
    memcpy(key, trimmed, trimmed_len);
    key[trimmed_len] = '\0';
    rc = vault->ops.kv_write(vault->ops.ctx, key, blob, blob_len);
    pm_secure_zero(key, sizeof(key));
    if (rc != 0) {
        st = PM_ERR_STORAGE;
        goto cleanup;
    }
    if (out_id) {
        *out_id = id;
    }
    st = PM_OK;

cleanup:
    pm_secure_zero(ciphertext, sizeof(ciphertext));
    pm_secure_zero(blob, sizeof(blob));
    pm_secure_zero(aad, sizeof(aad));
    pm_secure_zero(nonce, sizeof(nonce));
    pm_secure_zero(tag, sizeof(tag));
    return st;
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
    return pm_vault_add_keyed(vault, vault->vault_key, name, name_len,
                              password, password_len, out_id);
}

pm_status_t pm_vault_manage_add(pm_vault_t *vault,
                                const uint8_t vault_key[PM_KEY_LEN],
                                const char *name, size_t name_len,
                                const char *password, size_t password_len)
{
    return pm_vault_add_keyed(vault, vault_key, name, name_len,
                              password, password_len, NULL);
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

    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    pm_status_t st = pm_vault_resolve_id(vault, id, &ref, &found);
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
    st = pm_record_parse_blob(blob, blob_len, id, &info);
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

pm_status_t pm_vault_delete(pm_vault_t *vault, uint8_t id)
{
    if (!vault || !pm_id_is_valid(id)) {
        return PM_ERR_INVALID_ARG;
    }
    if (!vault->unlocked) {
        return PM_ERR_NOT_UNLOCKED;
    }
    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    pm_status_t st = pm_vault_resolve_id(vault, id, &ref, &found);
    if (st != PM_OK) {
        return st;
    }
    if (!found) {
        return PM_ERR_NOT_FOUND;
    }
    int r = vault->ops.kv_erase(vault->ops.ctx, ref.key);
    if (r != 0) {
        return PM_ERR_STORAGE;
    }
    return PM_OK;
}

typedef struct {
    const char *name;
    size_t name_len;
    pm_vault_ref_t ref;
    int count;
    pm_status_t status;
} pm_lookup_ctx_t;

static int pm_lookup_cb(void *arg, const char *key, size_t key_len,
                        const pm_record_info_t *info,
                        const uint8_t *blob, size_t blob_len)
{
    (void)blob;
    (void)blob_len;
    pm_lookup_ctx_t *ctx = (pm_lookup_ctx_t *)arg;
    if (!pm_name_canonical_equal(info->name, info->name_len,
                                 ctx->name, ctx->name_len)) {
        return 0;
    }
    ctx->count++;
    if (ctx->count == 1) {
        memset(&ctx->ref, 0, sizeof(ctx->ref));
        memcpy(ctx->ref.key, key, key_len);
        ctx->ref.key[key_len] = '\0';
        ctx->ref.key_len = (uint8_t)key_len;
        ctx->ref.id = info->id;
        return 0;
    }
    ctx->status = PM_ERR_CORRUPT;
    return 1;
}

pm_status_t pm_vault_manage_lookup(pm_vault_t *vault,
                                   const char *name, size_t name_len,
                                   pm_vault_ref_t *out_ref)
{
    if (!vault || !name || !out_ref) {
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
    st = pm_vault_require_unique_ids(vault);
    if (st != PM_OK) {
        return st;
    }

    pm_lookup_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.name = trimmed;
    ctx.name_len = trimmed_len;
    ctx.status = PM_OK;
    st = pm_vault_visit_records(vault, pm_lookup_cb, &ctx);
    if (st != PM_OK) {
        return st;
    }
    if (ctx.status != PM_OK) {
        return ctx.status;
    }
    if (ctx.count == 0) {
        return PM_ERR_NOT_FOUND;
    }
    if (ctx.count > 1) {
        return PM_ERR_CORRUPT;
    }
    *out_ref = ctx.ref;
    return PM_OK;
}

pm_status_t pm_vault_manage_update(pm_vault_t *vault,
                                   const uint8_t vault_key[PM_KEY_LEN],
                                   const pm_vault_ref_t *target,
                                   const char *new_name, size_t new_name_len,
                                   const char *new_password, size_t new_password_len)
{
    if (!vault || !vault_key || !target) {
        return PM_ERR_INVALID_ARG;
    }
    if (target->key_len < PM_NAME_MIN_LEN ||
        target->key_len > PM_NVS_KEY_MAX_LEN ||
        !pm_id_is_valid(target->id) ||
        target->key[target->key_len] != '\0') {
        return PM_ERR_INVALID_ARG;
    }

    bool rename = (new_name != NULL && new_name_len > 0);
    bool replace = (new_password != NULL && new_password_len > 0);
    if (!rename && !replace) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t ust = pm_vault_require_unique_ids(vault);
    if (ust != PM_OK) {
        return ust;
    }

    const char *trimmed_new = NULL;
    size_t trimmed_new_len = 0;
    if (rename) {
        pm_trim_name(new_name, new_name_len, &trimmed_new, &trimmed_new_len);
        if (trimmed_new_len < PM_NAME_MIN_LEN || trimmed_new_len > PM_NAME_MAX_LEN) {
            return PM_ERR_NAME;
        }
        pm_status_t vst = pm_validate_name(trimmed_new, trimmed_new_len);
        if (vst != PM_OK) {
            return vst;
        }
        if (pm_name_is_reserved(trimmed_new, trimmed_new_len)) {
            return PM_ERR_RESERVED_NAME;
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
    if (pm_record_parse_blob(old_blob, old_len, target->id, &old_info) != PM_OK ||
        old_info.name_len != target->key_len ||
        memcmp(old_info.name, target->key, target->key_len) != 0) {
        pm_secure_zero(old_blob, sizeof(old_blob));
        return PM_ERR_CORRUPT;
    }

    char old_password[PM_PASSWORD_MAX_LEN + 1];
    memset(old_password, 0, sizeof(old_password));
    const char *plain_password = new_password;
    size_t plain_len = new_password_len;
    pm_status_t result = PM_OK;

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

    st = pm_record_make_aad(old_info.id, final_name, final_name_len, aad, &aad_len);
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
    st = pm_record_build_blob(old_info.id, final_name, final_name_len, nonce,
                              ciphertext, plain_len, tag,
                              new_blob, sizeof(new_blob), &new_blob_len);
    if (st != PM_OK) {
        result = st;
        goto cleanup_new;
    }

    char new_key[PM_NVS_KEY_SIZE];
    memset(new_key, 0, sizeof(new_key));
    memcpy(new_key, final_name, final_name_len);
    new_key[final_name_len] = '\0';

    if (strcmp(new_key, target->key) == 0) {
        if (vault->ops.kv_write(vault->ops.ctx, new_key, new_blob, new_blob_len) != 0) {
            result = PM_ERR_STORAGE;
        }
    } else {
        if (vault->ops.kv_write(vault->ops.ctx, new_key, new_blob, new_blob_len) != 0) {
            (void)vault->ops.kv_erase(vault->ops.ctx, new_key);
            result = PM_ERR_STORAGE;
        } else {
            uint8_t verify[PM_RECORD_BLOB_MAX];
            memset(verify, 0, sizeof(verify));
            size_t verify_len = 0;
            int r = vault->ops.kv_read(vault->ops.ctx, new_key, verify, sizeof(verify), &verify_len);
            bool verified = (r == 0 && verify_len == new_blob_len &&
                             memcmp(verify, new_blob, new_blob_len) == 0);
            pm_secure_zero(verify, sizeof(verify));
            if (!verified) {
                (void)vault->ops.kv_erase(vault->ops.ctx, new_key);
                result = PM_ERR_STORAGE;
            } else if (vault->ops.kv_erase(vault->ops.ctx, target->key) != 0) {
                int old_present = vault->ops.kv_exists(vault->ops.ctx, target->key);
                /* Keep the verified new copy unless the old key is
                 * deterministically present (> 0). Absent (0) or a probe
                 * error (< 0) must not delete the only remaining copy. */
                if (old_present > 0) {
                    (void)vault->ops.kv_erase(vault->ops.ctx, new_key);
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
    pm_secure_zero(old_password, sizeof(old_password));
    pm_secure_zero(&old_info, sizeof(old_info));
    pm_secure_zero(old_blob, sizeof(old_blob));
    return result;
}

pm_status_t pm_vault_manage_delete(pm_vault_t *vault, const pm_vault_ref_t *target)
{
    if (!vault || !target ||
        target->key_len < PM_NAME_MIN_LEN ||
        target->key_len > PM_NVS_KEY_MAX_LEN ||
        target->key[target->key_len] != '\0') {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t st = pm_vault_require_unique_ids(vault);
    if (st != PM_OK) {
        return st;
    }
    int r = vault->ops.kv_erase(vault->ops.ctx, target->key);
    if (r != 0) {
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

    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    bool found = false;
    pm_status_t st = pm_vault_resolve_id(vault, id, &ref, &found);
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
    int r = vault->ops.kv_read(vault->ops.ctx, ref.key, blob, sizeof(blob), &len);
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
    st = (len >= PM_RECORD_BLOB_MIN && len <= PM_RECORD_BLOB_MAX)
             ? pm_record_parse_blob(blob, len, id, &info)
             : PM_ERR_CORRUPT;
    if (st == PM_OK &&
        (info.name_len != ref.key_len ||
         memcmp(info.name, ref.key, ref.key_len) != 0)) {
        st = PM_ERR_CORRUPT;
    }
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

typedef struct {
    uint8_t *out;
    bool seen[PM_ID_MAX + 1u];
    pm_status_t status;
} pm_backup_index_ctx_t;

static int pm_backup_index_cb(void *arg, const char *key, size_t key_len,
                              const pm_record_info_t *info,
                              const uint8_t *blob, size_t blob_len)
{
    (void)key;
    (void)key_len;
    (void)blob;
    (void)blob_len;
    pm_backup_index_ctx_t *ctx = (pm_backup_index_ctx_t *)arg;
    uint8_t id = info->id;
    if (!pm_id_is_valid(id) || ctx->seen[id]) {
        ctx->status = PM_ERR_CORRUPT;
        return 1;
    }
    ctx->seen[id] = true;
    uint8_t bit = (uint8_t)(id - 1u);
    ctx->out[bit / 8u] |= (uint8_t)(1u << (bit % 8u));
    return 0;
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

    pm_backup_index_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.out = out;
    ctx.status = PM_OK;
    st = pm_vault_visit_records(vault, pm_backup_index_cb, &ctx);
    if (st == PM_OK && ctx.status != PM_OK) {
        st = ctx.status;
    }
    if (st != PM_OK) {
        memset(out, 0, PM_BACKUP_INDEX_LEN);
        return st;
    }
    return PM_OK;
}
