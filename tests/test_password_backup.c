/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the read-only encrypted vault backup helpers and the pure
 * backup selection/chunk model. Exercises the real password_vault.c and
 * password_backup.c with deterministic injected crypto/KV callbacks.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "password_policy.h"
#include "password_vault.h"
#include "password_backup.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

#define FAKE_KV_MAX_ENTRIES 128
#define FAKE_KV_DATA_MAX    256
#define FAKE_KV_KEY_MAX     16

typedef struct {
    char key[FAKE_KV_KEY_MAX];
    uint8_t data[FAKE_KV_DATA_MAX];
    size_t len;
    bool present;
} fake_kv_entry_t;

typedef struct {
    fake_kv_entry_t entries[FAKE_KV_MAX_ENTRIES];
    uint32_t rng_state;
    uint64_t now_ms;
    int pbkdf2_calls;
    int encrypt_calls;
    int decrypt_calls;
    int write_calls;
    int erase_calls;
    bool fail_pbkdf2;
    bool fail_encrypt;
    bool fail_decrypt;
    int iterate_calls;
    bool fail_iterate;
    uint8_t last_kek[PM_KEY_LEN];
    bool have_kek;
} backup_env_t;

static uint64_t fnv_mix(uint64_t h, uint8_t b)
{
    h ^= (uint64_t)b;
    h *= 1099511628211ULL;
    return h;
}

static uint64_t splitmix64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

static uint32_t fake_rng_next(backup_env_t *env)
{
    uint32_t x = env->rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    env->rng_state = x;
    return x;
}

static void fake_random(void *ctx, uint8_t *buf, size_t len)
{
    backup_env_t *env = (backup_env_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(fake_rng_next(env) & 0xFFu);
    }
}

static uint64_t fake_now_ms(void *ctx)
{
    return ((backup_env_t *)ctx)->now_ms;
}

static int fake_pbkdf2(void *ctx,
                       const char *password, size_t password_len,
                       const uint8_t *salt, size_t salt_len,
                       uint32_t iterations,
                       uint8_t *out, size_t out_len)
{
    backup_env_t *env = (backup_env_t *)ctx;
    env->pbkdf2_calls++;
    if (env->fail_pbkdf2) {
        return -1;
    }
    uint64_t seed = 0x243F6A8885A308D3ULL;
    seed = fnv_mix(seed, (uint8_t)(iterations));
    seed = fnv_mix(seed, (uint8_t)(iterations >> 8));
    for (size_t i = 0; i < password_len; i++) {
        seed = fnv_mix(seed, (uint8_t)password[i]);
    }
    seed = fnv_mix(seed, 0xA5u);
    for (size_t i = 0; i < salt_len; i++) {
        seed = fnv_mix(seed, salt[i]);
    }
    for (size_t i = 0; i < out_len; i++) {
        out[i] = (uint8_t)(splitmix64(seed + i) >> 24);
    }
    if (out_len == PM_KEY_LEN) {
        memcpy(env->last_kek, out, PM_KEY_LEN);
        env->have_kek = true;
    }
    return 0;
}

static uint8_t fake_keystream_byte(const uint8_t key[PM_KEY_LEN],
                                   const uint8_t nonce[PM_NONCE_LEN],
                                   size_t pos)
{
    uint64_t h = 0x13198A2E03707344ULL;
    for (size_t i = 0; i < PM_KEY_LEN; i++) {
        h = fnv_mix(h, key[i]);
    }
    for (size_t i = 0; i < PM_NONCE_LEN; i++) {
        h = fnv_mix(h, nonce[i]);
    }
    h = fnv_mix(h, (uint8_t)(pos & 0xFFu));
    h = fnv_mix(h, (uint8_t)((pos >> 8) & 0xFFu));
    return (uint8_t)(splitmix64(h) >> 32);
}

static int fake_gcm_encrypt(void *ctx,
                            const uint8_t key[PM_KEY_LEN],
                            const uint8_t nonce[PM_NONCE_LEN],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *plaintext, size_t plaintext_len,
                            uint8_t *ciphertext, uint8_t tag[PM_TAG_LEN])
{
    backup_env_t *env = (backup_env_t *)ctx;
    env->encrypt_calls++;
    if (env->fail_encrypt) {
        return -1;
    }
    for (size_t i = 0; i < plaintext_len; i++) {
        ciphertext[i] = (uint8_t)(plaintext[i] ^ fake_keystream_byte(key, nonce, i));
    }
    uint64_t h = 0xA4093822299F31D0ULL;
    for (size_t i = 0; i < PM_KEY_LEN; i++) {
        h = fnv_mix(h, key[i]);
    }
    for (size_t i = 0; i < PM_NONCE_LEN; i++) {
        h = fnv_mix(h, nonce[i]);
    }
    for (size_t i = 0; i < aad_len; i++) {
        h = fnv_mix(h, aad[i]);
    }
    for (size_t i = 0; i < plaintext_len; i++) {
        h = fnv_mix(h, ciphertext[i]);
    }
    uint64_t hi = splitmix64(h);
    uint64_t lo = splitmix64(h ^ 0x082EFA98EC4E6C89ULL);
    for (size_t i = 0; i < 8; i++) {
        tag[i] = (uint8_t)(hi >> (i * 8u));
        tag[8 + i] = (uint8_t)(lo >> (i * 8u));
    }
    return 0;
}

static int fake_gcm_decrypt(void *ctx,
                            const uint8_t key[PM_KEY_LEN],
                            const uint8_t nonce[PM_NONCE_LEN],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *ciphertext, size_t ciphertext_len,
                            const uint8_t tag[PM_TAG_LEN],
                            uint8_t *plaintext)
{
    (void)key; (void)nonce; (void)aad; (void)aad_len;
    (void)ciphertext; (void)ciphertext_len; (void)tag; (void)plaintext;
    backup_env_t *env = (backup_env_t *)ctx;
    env->decrypt_calls++;
    if (env->fail_decrypt) {
        return -1;
    }
    return -1;
}

static fake_kv_entry_t *fake_kv_find(backup_env_t *env, const char *key, bool create)
{
    fake_kv_entry_t *free_slot = NULL;
    for (size_t i = 0; i < FAKE_KV_MAX_ENTRIES; i++) {
        fake_kv_entry_t *entry = &env->entries[i];
        if (entry->present && strcmp(entry->key, key) == 0) {
            return entry;
        }
        if (!entry->present && entry->key[0] == '\0' && free_slot == NULL) {
            free_slot = entry;
        }
    }
    if (create && free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        strncpy(free_slot->key, key, sizeof(free_slot->key) - 1);
        return free_slot;
    }
    return NULL;
}

static int fake_kv_read(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    backup_env_t *env = (backup_env_t *)ctx;
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    if (!entry || !entry->present) {
        if (out_len) {
            *out_len = 0;
        }
        return 1;
    }
    if (out_len) {
        *out_len = entry->len;
    }
    if (!out || entry->len > cap) {
        return 0;
    }
    memcpy(out, entry->data, entry->len);
    return 0;
}

static int fake_kv_write(void *ctx, const char *key, const uint8_t *data, size_t len)
{
    backup_env_t *env = (backup_env_t *)ctx;
    if (!key || !data || len == 0 || len > FAKE_KV_DATA_MAX ||
        strlen(key) >= FAKE_KV_KEY_MAX) {
        return -1;
    }
    fake_kv_entry_t *entry = fake_kv_find(env, key, true);
    if (!entry) {
        return -1;
    }
    memcpy(entry->data, data, len);
    entry->len = len;
    entry->present = true;
    env->write_calls++;
    return 0;
}

static int fake_kv_erase(void *ctx, const char *key)
{
    backup_env_t *env = (backup_env_t *)ctx;
    env->erase_calls++;
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    if (!entry || !entry->present) {
        return -1;
    }
    memset(entry->data, 0, sizeof(entry->data));
    entry->len = 0;
    entry->present = false;
    entry->key[0] = '\0';
    return 0;
}

static int fake_kv_exists(void *ctx, const char *key)
{
    backup_env_t *env = (backup_env_t *)ctx;
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    return (entry && entry->present) ? 1 : 0;
}

static int fake_kv_iterate(void *ctx,
                           int (*cb)(void *cb_ctx, const char *key),
                           void *cb_ctx)
{
    backup_env_t *env = (backup_env_t *)ctx;
    env->iterate_calls++;
    if (env->fail_iterate) {
        return -1;
    }
    for (size_t i = 0; i < FAKE_KV_MAX_ENTRIES; i++) {
        if (!env->entries[i].present) {
            continue;
        }
        char key[FAKE_KV_KEY_MAX];
        memcpy(key, env->entries[i].key, sizeof(key));
        key[sizeof(key) - 1u] = '\0';
        int r = cb(cb_ctx, key);
        if (r != 0) {
            return (r < 0) ? -1 : 0;
        }
    }
    return 0;
}

static pm_vault_ops_t make_ops(backup_env_t *env)
{
    pm_vault_ops_t ops = {
        .ctx = env,
        .pbkdf2_sha256 = fake_pbkdf2,
        .aes_gcm_encrypt = fake_gcm_encrypt,
        .aes_gcm_decrypt = fake_gcm_decrypt,
        .random_bytes = fake_random,
        .now_ms = fake_now_ms,
        .kv_read = fake_kv_read,
        .kv_write = fake_kv_write,
        .kv_erase = fake_kv_erase,
        .kv_exists = fake_kv_exists,
        .kv_iterate = fake_kv_iterate,
    };
    return ops;
}

static void env_reset(backup_env_t *env, uint32_t seed)
{
    memset(env, 0, sizeof(*env));
    env->rng_state = seed ? seed : 1u;
    env->now_ms = 1000;
}

static void kv_put(backup_env_t *env, const char *key, const uint8_t *data, size_t len)
{
    fake_kv_entry_t *entry = fake_kv_find(env, key, true);
    CHECK(entry != NULL);
    if (!entry) {
        return;
    }
    memset(entry->data, 0, sizeof(entry->data));
    memcpy(entry->data, data, len);
    entry->len = len;
    entry->present = true;
}

static void kv_remove(backup_env_t *env, const char *key)
{
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    if (entry) {
        memset(entry, 0, sizeof(*entry));
    }
}

static const fake_kv_entry_t *kv_get(const backup_env_t *env, const char *key)
{
    for (size_t i = 0; i < FAKE_KV_MAX_ENTRIES; i++) {
        const fake_kv_entry_t *entry = &env->entries[i];
        if (entry->present && strcmp(entry->key, key) == 0) {
            return entry;
        }
    }
    return NULL;
}

static bool bytes_contain(const uint8_t *data, size_t len,
                          const uint8_t *needle, size_t needle_len)
{
    if (!needle || needle_len == 0 || needle_len > len) {
        return false;
    }
    for (size_t i = 0; i + needle_len <= len; i++) {
        if (memcmp(data + i, needle, needle_len) == 0) {
            return true;
        }
    }
    return false;
}

static bool bytes_contain_str(const uint8_t *data, size_t len, const char *needle)
{
    return bytes_contain(data, len, (const uint8_t *)needle, strlen(needle));
}

static void init_vault(backup_env_t *env, pm_vault_t *vault, uint32_t seed)
{
    env_reset(env, seed);
    pm_vault_ops_t ops = make_ops(env);
    CHECK(pm_vault_init(vault, &ops) == PM_OK);
}

static void setup_vault(backup_env_t *env, pm_vault_t *vault, uint32_t seed)
{
    init_vault(env, vault, seed);
    CHECK(pm_vault_setup(vault, "MasterPass1!", 12) == PM_OK);
    CHECK(pm_vault_is_unlocked(vault));
}

static pm_status_t craft_record_blob(uint8_t id, const char *name, size_t pw_len,
                                     uint8_t *blob, size_t blob_cap, size_t *blob_len)
{
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t tag[PM_TAG_LEN];
    for (size_t i = 0; i < sizeof(nonce); i++) {
        nonce[i] = (uint8_t)(id * 17u + i + 3u);
    }
    for (size_t i = 0; i < sizeof(ciphertext); i++) {
        ciphertext[i] = (uint8_t)(id * 29u + i * 7u + 1u);
    }
    for (size_t i = 0; i < sizeof(tag); i++) {
        tag[i] = (uint8_t)(id * 31u + i + 0xA0u);
    }
    return pm_record_build_blob(id, name, strlen(name), nonce,
                                ciphertext, pw_len, tag,
                                blob, blob_cap, blob_len);
}

static void put_crafted_record_at(backup_env_t *env, const char *key,
                                  uint8_t id, const char *name,
                                  size_t pw_len, size_t *out_len)
{
    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    CHECK(craft_record_blob(id, name, pw_len, blob, sizeof(blob), &blob_len) == PM_OK);
    kv_put(env, key, blob, blob_len);
    if (out_len) {
        *out_len = blob_len;
    }
}

static void put_crafted_record(backup_env_t *env, uint8_t id, const char *name,
                               size_t pw_len, size_t *out_len)
{
    put_crafted_record_at(env, name, id, name, pw_len, out_len);
}

static bool mask_is_zero(const uint8_t mask[PM_BACKUP_INDEX_LEN])
{
    for (size_t i = 0; i < PM_BACKUP_INDEX_LEN; i++) {
        if (mask[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool session_is_clear(const pm_backup_session_t *session)
{
    if (session->valid || session->selector != 0 || session->offset != 0 ||
        session->data_len != 0) {
        return false;
    }
    for (size_t i = 0; i < sizeof(session->data); i++) {
        if (session->data[i] != 0) {
            return false;
        }
    }
    return true;
}

static void test_index_uninitialized_empty_and_orphans(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t mask[PM_BACKUP_INDEX_LEN];
    memset(mask, 0xAA, sizeof(mask));

    init_vault(&env, &vault, 0x1111u);
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask_is_zero(mask));

    /* Orphan record without metadata must not leak into the index. */
    put_crafted_record(&env, 1, "OrphanSite", 10, NULL);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask_is_zero(mask));

    setup_vault(&env, &vault, 0x2222u);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask_is_zero(mask)); /* uninitialized meta but no records */

    /* Empty initialized vault, locked state. */
    pm_vault_lock(&vault);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask_is_zero(mask));

    printf("PASS backup index uninitialized, empty and orphan handling\n");
}

static void test_index_validation_bitmask(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t id = 0;
    uint8_t mask[PM_BACKUP_INDEX_LEN];

    setup_vault(&env, &vault, 0x3333u);
    CHECK(pm_vault_add(&vault, "AlphaSite", 9, "Password1!", 10, &id) == PM_OK && id == 1);
    CHECK(pm_vault_add(&vault, "BravoSite", 9, "Password2!", 10, &id) == PM_OK && id == 2);
    put_crafted_record(&env, 5, "LegitFive", 10, NULL);
    put_crafted_record(&env, 10, "TenSite", 10, NULL);
    put_crafted_record(&env, 99, "NinetyNineSite", 10, NULL);

    /* Legacy rNN storage (stored name differs from key) is ignored. */
    put_crafted_record_at(&env, "r07", 7, "LegacySite", 10, NULL);

    /* Corrupt, truncated, wrong-version, wrong-name and bad-length records
     * stored under matching or non-matching keys are ignored. */
    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    CHECK(craft_record_blob(15, "Truncated", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    kv_put(&env, "Truncated", blob, blob_len - 4u);

    CHECK(craft_record_blob(16, "BadMagic", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    blob[0] = 'X';
    kv_put(&env, "BadMagic", blob, blob_len);

    CHECK(craft_record_blob(17, "BadVersion", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    blob[2] = 9;
    kv_put(&env, "BadVersion", blob, blob_len);

    CHECK(craft_record_blob(18, "WrongName", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    kv_put(&env, "OtherKey", blob, blob_len);

    memset(blob, 0, sizeof(blob));
    blob[0] = 'P';
    blob[1] = 'R';
    blob[2] = PM_RECORD_FORMAT_VERSION;
    blob[3] = 11;
    blob[4] = 0x7F;
    kv_put(&env, "BadLen", blob, PM_RECORD_BLOB_MAX);

    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    for (size_t i = 0; i < PM_BACKUP_INDEX_LEN; i++) {
        uint8_t expected = 0;
        if (i == 0) {
            expected = 0x13u; /* ids 1, 2 and 5 */
        } else if (i == 1) {
            expected = 0x02u; /* id 10 -> bit 9 */
        } else if (i == 12) {
            expected = 0x04u; /* id 99 -> bit 98 -> byte 12 bit 2 */
        }
        CHECK(mask[i] == expected);
    }
    CHECK(!bytes_contain_str(mask, sizeof(mask), "AlphaSite"));

    /* Legacy rNN key is also ignored by selector resolution; a valid name-key
     * record resolves by its header ID and returns its exact raw bytes. */
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(pm_backup_select(&vault, &session, 7, 0) == PM_ERR_NOT_FOUND);
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_OK);
    uint8_t raw_one[PM_RECORD_BLOB_MAX];
    size_t raw_one_len = 0;
    CHECK(pm_backup_read_chunk(&session, sizeof(raw_one), raw_one,
                               sizeof(raw_one), &raw_one_len) == PM_OK);
    const fake_kv_entry_t *alpha = kv_get(&env, "AlphaSite");
    CHECK(alpha && raw_one_len == alpha->len &&
          memcmp(raw_one, alpha->data, raw_one_len) == 0);

    /* Duplicate header IDs across two name keys fail closed. */
    put_crafted_record(&env, 1, "DupOne", 10, NULL);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_ERR_CORRUPT);
    CHECK(mask_is_zero(mask));
    uint8_t raw[PM_RECORD_BLOB_MAX];
    size_t raw_len = 99;
    CHECK(pm_vault_read_raw_record(&vault, 1, raw, sizeof(raw), &raw_len) == PM_ERR_CORRUPT);
    CHECK(raw_len == 0);
    kv_remove(&env, "DupOne");
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask[0] == 0x13u && mask[1] == 0x02u && mask[12] == 0x04u);

    /* Missing metadata -> zero mask (no orphan leakage). */
    kv_remove(&env, PM_META_NVS_KEY);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask_is_zero(mask));

    /* Corrupt metadata -> zero mask. */
    setup_vault(&env, &vault, 0x4444u);
    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    CHECK(meta != NULL && meta->len == PM_META_BLOB_LEN);
    uint8_t bad_meta[PM_META_BLOB_LEN];
    memcpy(bad_meta, meta->data, sizeof(bad_meta));
    bad_meta[3] = 1; /* reserved byte must be zero */
    kv_put(&env, PM_META_NVS_KEY, bad_meta, sizeof(bad_meta));
    put_crafted_record(&env, 1, "OrphanSite", 10, NULL);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_ERR_CORRUPT);
    CHECK(mask_is_zero(mask));

    printf("PASS backup index structural validation, name keys and bitmask layout\n");
}

static void test_raw_blob_equality_and_secret_isolation(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t id1 = 0, id2 = 0;

    setup_vault(&env, &vault, 0x5555u);
    uint8_t vault_key_copy[PM_KEY_LEN];
    memcpy(vault_key_copy, vault.vault_key, sizeof(vault_key_copy));
    uint8_t kek_copy[PM_KEY_LEN];
    CHECK(env.have_kek);
    memcpy(kek_copy, env.last_kek, sizeof(kek_copy));

    const char *pw1 = "SecretPass!998877";
    CHECK(pm_vault_add(&vault, "A", 1, pw1, strlen(pw1), &id1) == PM_OK && id1 == 1);

    char long_name[PM_NAME_MAX_LEN + 1];
    memset(long_name, 'N', PM_NAME_MAX_LEN);
    long_name[PM_NAME_MAX_LEN] = '\0';
    char long_pw[PM_PASSWORD_MAX_LEN + 1];
    memset(long_pw, 'P', PM_PASSWORD_MAX_LEN);
    long_pw[PM_PASSWORD_MAX_LEN] = '\0';
    CHECK(pm_vault_add(&vault, long_name, PM_NAME_MAX_LEN,
                       long_pw, PM_PASSWORD_MAX_LEN, &id2) == PM_OK && id2 == 2);

    const fake_kv_entry_t *meta_nvs = kv_get(&env, PM_META_NVS_KEY);
    const fake_kv_entry_t *rec1_nvs = kv_get(&env, "A");
    const fake_kv_entry_t *rec2_nvs = kv_get(&env, long_name);
    CHECK(meta_nvs && meta_nvs->len == PM_META_BLOB_LEN);
    CHECK(rec1_nvs && rec1_nvs->len > 0 && rec1_nvs->len <= PM_RECORD_BLOB_MAX);
    CHECK(rec2_nvs && rec2_nvs->len == PM_RECORD_BLOB_MAX);

    /* Raw metadata equality while unlocked and locked. */
    uint8_t meta_out[PM_META_BLOB_LEN];
    size_t meta_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, meta_out, sizeof(meta_out), &meta_len) == PM_OK);
    CHECK(meta_len == PM_META_BLOB_LEN);
    CHECK(memcmp(meta_out, meta_nvs->data, PM_META_BLOB_LEN) == 0);

    /* Raw record equality preserving header/name/nonce/ciphertext/tag. */
    uint8_t rec_out[PM_RECORD_BLOB_MAX];
    size_t rec_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, 1, rec_out, sizeof(rec_out), &rec_len) == PM_OK);
    CHECK(rec_len == rec1_nvs->len);
    CHECK(memcmp(rec_out, rec1_nvs->data, rec1_nvs->len) == 0);
    CHECK(rec_out[0] == 'P' && rec_out[1] == 'R' && rec_out[2] == PM_RECORD_FORMAT_VERSION);
    CHECK(rec_out[3] == 1 && rec_out[4] == 1);
    CHECK(memcmp(&rec_out[PM_RECORD_NAME_OFFSET], "A", 1) == 0);
    CHECK(!bytes_contain_str(rec_out, rec_len, pw1));

    uint8_t rec2_out[PM_RECORD_BLOB_MAX];
    size_t rec2_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, 2, rec2_out, sizeof(rec2_out), &rec2_len) == PM_OK);
    CHECK(rec2_len == rec2_nvs->len);
    CHECK(memcmp(rec2_out, rec2_nvs->data, rec2_nvs->len) == 0);
    CHECK(rec2_out[4] == PM_NAME_MAX_LEN);
    CHECK(memcmp(&rec2_out[PM_RECORD_NAME_OFFSET], long_name, PM_NAME_MAX_LEN) == 0);
    CHECK(!bytes_contain_str(rec2_out, rec2_len, long_pw));

    /* No local password, KEK or unwrapped vault key in any exposed blob. */
    CHECK(!bytes_contain_str(meta_out, meta_len, "MasterPass1!"));
    CHECK(!bytes_contain(meta_out, meta_len, kek_copy, sizeof(kek_copy)));
    CHECK(!bytes_contain(meta_out, meta_len, vault_key_copy, sizeof(vault_key_copy)));
    CHECK(!bytes_contain_str(rec_out, rec_len, "MasterPass1!"));
    CHECK(!bytes_contain(rec_out, rec_len, kek_copy, sizeof(kek_copy)));
    CHECK(!bytes_contain(rec_out, rec_len, vault_key_copy, sizeof(vault_key_copy)));

    pm_vault_lock(&vault);
    CHECK(!pm_vault_is_unlocked(&vault));
    memset(meta_out, 0, sizeof(meta_out));
    meta_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, meta_out, sizeof(meta_out), &meta_len) == PM_OK);
    CHECK(meta_len == PM_META_BLOB_LEN);
    CHECK(memcmp(meta_out, meta_nvs->data, PM_META_BLOB_LEN) == 0);
    memset(rec_out, 0, sizeof(rec_out));
    rec_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, 1, rec_out, sizeof(rec_out), &rec_len) == PM_OK);
    CHECK(rec_len == rec1_nvs->len);
    CHECK(memcmp(rec_out, rec1_nvs->data, rec1_nvs->len) == 0);

    printf("PASS raw metadata/record byte equality and secret isolation\n");
}

static void test_no_unlock_or_crypto_and_state_preserved(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t id = 0;
    uint8_t mask[PM_BACKUP_INDEX_LEN];
    uint8_t meta[PM_META_BLOB_LEN];
    size_t len = 0;

    setup_vault(&env, &vault, 0x6666u);
    CHECK(pm_vault_add(&vault, "SiteOne", 7, "Password1!", 10, &id) == PM_OK && id == 1);
    put_crafted_record(&env, 10, "TenSite", 10, NULL);

    uint8_t vault_key_copy[PM_KEY_LEN];
    memcpy(vault_key_copy, vault.vault_key, sizeof(vault_key_copy));

    env.fail_pbkdf2 = true;
    env.fail_encrypt = true;
    env.fail_decrypt = true;
    int pbkdf2_calls = env.pbkdf2_calls;
    int encrypt_calls = env.encrypt_calls;
    int decrypt_calls = env.decrypt_calls;
    int write_calls = env.write_calls;
    int erase_calls = env.erase_calls;

    /* Unlocked state stays unlocked and key/lockout untouched. */
    pm_lockout_t lockout_before = vault.lockout;
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(pm_vault_read_raw_meta(&vault, meta, sizeof(meta), &len) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
    CHECK(pm_vault_is_unlocked(&vault));
    CHECK(memcmp(vault.vault_key, vault_key_copy, sizeof(vault_key_copy)) == 0);
    CHECK(memcmp(&vault.lockout, &lockout_before, sizeof(lockout_before)) == 0);
    CHECK(env.pbkdf2_calls == pbkdf2_calls);
    CHECK(env.encrypt_calls == encrypt_calls);
    CHECK(env.decrypt_calls == decrypt_calls);
    CHECK(env.write_calls == write_calls);
    CHECK(env.erase_calls == erase_calls);

    /* Locked state stays locked with wiped key/lockout untouched. */
    pm_vault_lock(&vault);
    lockout_before = vault.lockout;
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask[0] == 0x01u && mask[1] == 0x02u);
    CHECK(pm_vault_read_raw_meta(&vault, meta, sizeof(meta), &len) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
    CHECK(pm_backup_select(&vault, &session, 10, 0) == PM_OK);
    CHECK(!pm_vault_is_unlocked(&vault));
    for (size_t i = 0; i < sizeof(vault.vault_key); i++) {
        CHECK(vault.vault_key[i] == 0);
    }
    CHECK(memcmp(&vault.lockout, &lockout_before, sizeof(lockout_before)) == 0);
    CHECK(env.pbkdf2_calls == pbkdf2_calls);
    CHECK(env.encrypt_calls == encrypt_calls);
    CHECK(env.decrypt_calls == decrypt_calls);
    CHECK(env.write_calls == write_calls);
    CHECK(env.erase_calls == erase_calls);

    printf("PASS backup operations preserve unlock state and never invoke crypto\n");
}

static void test_raw_helper_arguments_and_caps(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t id = 0;
    uint8_t mask[PM_BACKUP_INDEX_LEN];
    uint8_t buf[PM_RECORD_BLOB_MAX];
    size_t len = 0;

    setup_vault(&env, &vault, 0x7777u);
    CHECK(pm_vault_add(&vault, "Site", 4, "Password1!", 10, &id) == PM_OK && id == 1);

    memset(mask, 0xA5, sizeof(mask));
    CHECK(pm_vault_backup_index(NULL, mask) == PM_ERR_INVALID_ARG);
    CHECK(mask_is_zero(mask));
    memset(mask, 0xA5, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, NULL) == PM_ERR_INVALID_ARG);

    CHECK(pm_vault_read_raw_meta(NULL, buf, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_meta(&vault, NULL, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_meta(&vault, buf, sizeof(buf), NULL) == PM_ERR_INVALID_ARG);

    memset(buf, 0xAA, sizeof(buf));
    len = 99;
    CHECK(pm_vault_read_raw_meta(&vault, buf, PM_META_BLOB_LEN - 1u, &len) == PM_ERR_BUFFER_TOO_SMALL);
    CHECK(len == 0);
    for (size_t i = 0; i < PM_META_BLOB_LEN - 1u; i++) {
        CHECK(buf[i] == 0);
    }
    CHECK(pm_vault_read_raw_meta(&vault, buf, PM_META_BLOB_LEN, &len) == PM_OK);
    CHECK(len == PM_META_BLOB_LEN);

    CHECK(pm_vault_read_raw_record(NULL, 1, buf, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, 0, buf, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, 100, buf, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, 1, NULL, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, 1, buf, sizeof(buf), NULL) == PM_ERR_INVALID_ARG);

    const fake_kv_entry_t *rec1 = kv_get(&env, "Site");
    CHECK(rec1 != NULL);
    memset(buf, 0xAA, sizeof(buf));
    len = 99;
    CHECK(pm_vault_read_raw_record(&vault, 1, buf, rec1->len - 1u, &len) == PM_ERR_BUFFER_TOO_SMALL);
    CHECK(len == 0);
    for (size_t i = 0; i < rec1->len - 1u; i++) {
        CHECK(buf[i] == 0);
    }
    memset(buf, 0xAA, sizeof(buf));
    len = 99;
    CHECK(pm_vault_read_raw_record(&vault, 55, buf, sizeof(buf), &len) == PM_ERR_NOT_FOUND);
    CHECK(len == 0);
    for (size_t i = 0; i < sizeof(buf); i++) {
        CHECK(buf[i] == 0);
    }
    CHECK(pm_vault_read_raw_record(&vault, 1, buf, rec1->len, &len) == PM_OK);
    CHECK(len == rec1->len);

    /* Uninitialized and corrupt vault blobs. */
    init_vault(&env, &vault, 0x7778u);
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_meta(&vault, buf, sizeof(buf), &len) == PM_ERR_NOT_INITIALIZED);
    CHECK(len == 0 && buf[0] == 0);
    CHECK(pm_vault_read_raw_record(&vault, 1, buf, sizeof(buf), &len) == PM_ERR_NOT_FOUND);
    CHECK(len == 0);

    setup_vault(&env, &vault, 0x7779u);
    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    uint8_t bad_meta[PM_META_BLOB_LEN];
    memcpy(bad_meta, meta->data, sizeof(bad_meta));
    bad_meta[0] = 'X';
    kv_put(&env, PM_META_NVS_KEY, bad_meta, sizeof(bad_meta));
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_meta(&vault, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(len == 0 && buf[0] == 0);

    /* Malformed record blob is ignored -> NOT_FOUND; duplicate header ID
     * across two valid name keys fails closed with CORRUPT. */
    setup_vault(&env, &vault, 0x777Au);
    put_crafted_record(&env, 2, "BadRec", 10, NULL);
    fake_kv_entry_t *rec2 = fake_kv_find(&env, "BadRec", false);
    CHECK(rec2 != NULL);
    rec2->data[0] = 'X';
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_record(&vault, 2, buf, sizeof(buf), &len) == PM_ERR_NOT_FOUND);
    CHECK(len == 0 && buf[0] == 0);
    put_crafted_record(&env, 2, "DupRecA", 10, NULL);
    put_crafted_record(&env, 2, "DupRecB", 10, NULL);
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_record(&vault, 2, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(len == 0 && buf[0] == 0);

    printf("PASS raw helper argument, cap and corruption handling\n");
}

static void test_select_parser(void)
{
    uint8_t selector = 0xAA;
    uint16_t offset = 0xAAAA;

    uint8_t ok0[4] = { 0, 0x34, 0x12, 0 };
    CHECK(pm_backup_parse_select(ok0, sizeof(ok0), &selector, &offset) == PM_OK);
    CHECK(selector == 0 && offset == 0x1234u);

    uint8_t ok1[4] = { 1, 0, 0, 0 };
    CHECK(pm_backup_parse_select(ok1, sizeof(ok1), &selector, &offset) == PM_OK);
    CHECK(selector == 1 && offset == 0);

    uint8_t ok99[4] = { 99, 0xFF, 0xFF, 0 };
    CHECK(pm_backup_parse_select(ok99, sizeof(ok99), &selector, &offset) == PM_OK);
    CHECK(selector == 99 && offset == 0xFFFFu);

    uint8_t bad_reserved[4] = { 0, 0, 0, 1 };
    CHECK(pm_backup_parse_select(bad_reserved, sizeof(bad_reserved), &selector, &offset) == PM_ERR_INVALID_ARG);
    uint8_t bad_sel100[4] = { 100, 0, 0, 0 };
    CHECK(pm_backup_parse_select(bad_sel100, sizeof(bad_sel100), &selector, &offset) == PM_ERR_INVALID_ARG);
    uint8_t bad_sel255[4] = { 255, 0, 0, 0 };
    CHECK(pm_backup_parse_select(bad_sel255, sizeof(bad_sel255), &selector, &offset) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_parse_select(ok0, 3, &selector, &offset) == PM_ERR_INVALID_ARG);
    uint8_t five[5] = { 0, 0, 0, 0, 0 };
    CHECK(pm_backup_parse_select(five, sizeof(five), &selector, &offset) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_parse_select(NULL, 4, &selector, &offset) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_parse_select(ok0, 4, NULL, &offset) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_parse_select(ok0, 4, &selector, NULL) == PM_ERR_INVALID_ARG);

    printf("PASS backup select payload parser and reserved/selector validation\n");
}

static void test_session_chunks_and_offsets(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t id = 0;
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(session_is_clear(&session));

    setup_vault(&env, &vault, 0x8888u);
    CHECK(pm_vault_add(&vault, "Site", 4, "Password1!", 10, &id) == PM_OK && id == 1);

    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    const fake_kv_entry_t *rec = kv_get(&env, "Site");
    CHECK(meta && meta->len == PM_META_BLOB_LEN);
    CHECK(rec && rec->len > 22 && rec->len <= PM_RECORD_BLOB_MAX);

    /* Select metadata and verify snapshot + repeated chunks. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 0) == PM_OK);
    CHECK(session.valid && session.selector == 0 && session.offset == 0);
    CHECK(session.data_len == PM_META_BLOB_LEN);
    CHECK(memcmp(session.data, meta->data, PM_META_BLOB_LEN) == 0);

    uint8_t chunk[PM_BACKUP_MAX_BLOB_LEN];
    size_t chunk_len = 0;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
    CHECK(chunk_len == 22 && memcmp(chunk, meta->data, 22) == 0);
    /* Repeated read does not auto-advance or mutate the stored offset. */
    memset(chunk, 0xAA, sizeof(chunk));
    CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
    CHECK(chunk_len == 22 && memcmp(chunk, meta->data, 22) == 0);
    CHECK(session.offset == 0);

    /* Chunked traversal at default MTU (22-byte chunks) and EOF. */
    const uint16_t offsets[] = { 0, 22, 44, 66, 84 };
    const size_t expected_lens[] = { 22, 22, 22, 18, 0 };
    uint8_t rebuilt[PM_META_BLOB_LEN];
    size_t rebuilt_len = 0;
    for (size_t i = 0; i < 5; i++) {
        CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, offsets[i]) == PM_OK);
        chunk_len = 99;
        memset(chunk, 0xAA, sizeof(chunk));
        CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
        CHECK(chunk_len == expected_lens[i]);
        if (chunk_len > 0) {
            memcpy(rebuilt + rebuilt_len, chunk, chunk_len);
            rebuilt_len += chunk_len;
        }
    }
    CHECK(rebuilt_len == PM_META_BLOB_LEN);
    CHECK(memcmp(rebuilt, meta->data, PM_META_BLOB_LEN) == 0);

    /* Last byte at offset len-1, EOF at len, out-of-range rejected. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 83) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 1 && chunk[0] == meta->data[83]);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 84) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 85) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 0xFFFFu) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    /* Larger MTU chunks and output cap/max_chunk edges. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 0) == PM_OK);
    chunk_len = 0;
    CHECK(pm_backup_read_chunk(&session, 512, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == PM_META_BLOB_LEN);
    CHECK(memcmp(chunk, meta->data, PM_META_BLOB_LEN) == 0);
    chunk_len = 0;
    CHECK(pm_backup_read_chunk(&session, 185, chunk, 10, &chunk_len) == PM_OK);
    CHECK(chunk_len == 10 && memcmp(chunk, meta->data, 10) == 0);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 0, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, 0, &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_read_chunk(&session, 22, NULL, 10, &chunk_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), NULL) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_read_chunk(NULL, 22, chunk, sizeof(chunk), &chunk_len) == PM_ERR_INVALID_ARG);

    /* Record blob chunk traversal and byte equality. */
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_OK);
    CHECK(session.valid && session.selector == 1 && session.offset == 0);
    CHECK(session.data_len == rec->len);
    CHECK(memcmp(session.data, rec->data, rec->len) == 0);
    rebuilt_len = 0;
    uint16_t off = 0;
    while (off < rec->len) {
        CHECK(pm_backup_select(&vault, &session, 1, off) == PM_OK);
        chunk_len = 0;
        CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
        CHECK(chunk_len > 0 && chunk_len <= 22);
        CHECK(off + chunk_len <= rec->len);
        CHECK(memcmp(chunk, rec->data + off, chunk_len) == 0);
        memcpy(rebuilt + rebuilt_len, chunk, chunk_len);
        rebuilt_len += chunk_len;
        off = (uint16_t)(off + chunk_len);
        CHECK(off <= 22u * 20u);
    }
    CHECK(rebuilt_len == rec->len);
    CHECK(memcmp(rebuilt, rec->data, rec->len) == 0);
    CHECK(pm_backup_select(&vault, &session, 1, (uint16_t)rec->len) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, 1, (uint16_t)(rec->len + 1u)) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    /* Clear wipes selection data. */
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_OK);
    CHECK(!session_is_clear(&session));
    pm_backup_session_init(&session);
    CHECK(session_is_clear(&session));

    printf("PASS backup session chunks, offsets, EOF and cap edges\n");
}

static void test_session_fail_closed_and_independence(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t id = 0;
    pm_backup_session_t session;
    pm_backup_session_init(&session);

    init_vault(&env, &vault, 0x9999u);
    put_crafted_record(&env, 1, "OrphanSite", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_SELECTOR_META, 0) == PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));

    setup_vault(&env, &vault, 0xAAAAu);
    CHECK(pm_vault_add(&vault, "SiteOne", 7, "Password1!", 10, &id) == PM_OK && id == 1);

    /* Invalid selector clears a prior valid selection (fail closed). */
    CHECK(pm_backup_select(&vault, &session, 0, 0) == PM_OK);
    CHECK(!session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, 100, 0) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));
    uint8_t chunk[PM_BACKUP_MAX_BLOB_LEN];
    size_t chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);

    /* Absent record clears. */
    CHECK(pm_backup_select(&vault, &session, 0, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, 55, 0) == PM_ERR_NOT_FOUND);
    CHECK(session_is_clear(&session));

    /* Malformed record is ignored -> NOT_FOUND and clears. */
    put_crafted_record(&env, 2, "BadRec", 10, NULL);
    fake_kv_entry_t *rec2 = fake_kv_find(&env, "BadRec", false);
    CHECK(rec2 != NULL);
    rec2->data[0] = 'X';
    CHECK(pm_backup_select(&vault, &session, 0, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, 2, 0) == PM_ERR_NOT_FOUND);
    CHECK(session_is_clear(&session));
    kv_remove(&env, "BadRec");

    /* Duplicate header ID fails closed with CORRUPT and clears. */
    put_crafted_record(&env, 2, "DupRecA", 10, NULL);
    put_crafted_record(&env, 2, "DupRecB", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, 0, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, 2, 0) == PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));
    kv_remove(&env, "DupRecA");
    kv_remove(&env, "DupRecB");

    /* Orphan record when meta is missing/corrupt clears. */
    kv_remove(&env, PM_META_NVS_KEY);
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));

    setup_vault(&env, &vault, 0xBBBBu);
    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    uint8_t bad_meta[PM_META_BLOB_LEN];
    memcpy(bad_meta, meta->data, sizeof(bad_meta));
    bad_meta[0] = 'X';
    kv_put(&env, PM_META_NVS_KEY, bad_meta, sizeof(bad_meta));
    put_crafted_record(&env, 1, "OrphanSite", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, 0, 0) == PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));

    /* Two connection sessions are independent. */
    setup_vault(&env, &vault, 0xCCCCu);
    CHECK(pm_vault_add(&vault, "ConnSite", 8, "Password1!", 10, &id) == PM_OK && id == 1);
    pm_backup_session_t s1;
    pm_backup_session_t s2;
    pm_backup_session_init(&s1);
    pm_backup_session_init(&s2);
    CHECK(pm_backup_select(&vault, &s1, PM_BACKUP_SELECTOR_META, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &s2, 1, 22) == PM_OK);
    uint8_t c1[PM_BACKUP_MAX_BLOB_LEN];
    uint8_t c2[PM_BACKUP_MAX_BLOB_LEN];
    size_t l1 = 0, l2 = 0;
    CHECK(pm_backup_read_chunk(&s1, 22, c1, sizeof(c1), &l1) == PM_OK && l1 == 22);
    CHECK(pm_backup_read_chunk(&s2, 22, c2, sizeof(c2), &l2) == PM_OK && l2 > 0);
    const fake_kv_entry_t *meta_ok = kv_get(&env, PM_META_NVS_KEY);
    const fake_kv_entry_t *rec_ok = kv_get(&env, "ConnSite");
    CHECK(memcmp(c1, meta_ok->data, l1) == 0);
    CHECK(memcmp(c2, rec_ok->data + 22, l2) == 0);
    CHECK(s1.selector == 0 && s1.offset == 0);
    CHECK(s2.selector == 1 && s2.offset == 22);

    /* Invalid args. */
    CHECK(pm_backup_select(NULL, &s1, 0, 0) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_select(&vault, NULL, 0, 0) == PM_ERR_INVALID_ARG);

    printf("PASS backup session fail-closed, absent/corrupt and connection isolation\n");
}

int main(void)
{
    test_index_uninitialized_empty_and_orphans();
    test_index_validation_bitmask();
    test_raw_blob_equality_and_secret_isolation();
    test_no_unlock_or_crypto_and_state_preserved();
    test_raw_helper_arguments_and_caps();
    test_select_parser();
    test_session_chunks_and_offsets();
    test_session_fail_closed_and_independence();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password backup tests passed\n");
    return 0;
}
