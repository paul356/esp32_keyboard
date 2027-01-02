/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the read-only encrypted vault backup helpers and the pure
 * backup selection/chunk model. Exercises the real password_vault.c and
 * password_backup.c with deterministic injected crypto/KV callbacks.
 */

#include <stdio.h>
#include <stdlib.h>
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
    if (!key || strlen(key) >= FAKE_KV_KEY_MAX) {
        return NULL;
    }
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

static pm_status_t craft_record_blob(const char *name, size_t pw_len,
                                     uint8_t *blob, size_t blob_cap, size_t *blob_len)
{
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t tag[PM_TAG_LEN];
    for (size_t i = 0; i < sizeof(nonce); i++) {
        nonce[i] = (uint8_t)(i * 17u + 3u);
    }
    for (size_t i = 0; i < sizeof(ciphertext); i++) {
        ciphertext[i] = (uint8_t)(i * 7u + 1u);
    }
    for (size_t i = 0; i < sizeof(tag); i++) {
        tag[i] = (uint8_t)(i + 0xA0u);
    }
    return pm_record_build_blob(name, strlen(name), nonce,
                                ciphertext, pw_len, tag,
                                blob, blob_cap, blob_len);
}

static size_t craft_v2_blob(const char *name, uint8_t id,
                            uint8_t *blob, size_t cap)
{
    size_t nlen = strlen(name);
    size_t total = 5u + nlen + PM_NONCE_LEN + 10u + PM_TAG_LEN;
    if (!blob || total > cap) {
        return 0;
    }
    blob[0] = 'P';
    blob[1] = 'R';
    blob[2] = 2u;
    blob[3] = id;
    blob[4] = (uint8_t)nlen;
    memcpy(&blob[5], name, nlen);
    for (size_t i = 5u + nlen; i < total; i++) {
        blob[i] = (uint8_t)(i + 0x21u);
    }
    return total;
}

static void put_crafted_record_at(backup_env_t *env, const char *key,
                                  const char *name,
                                  size_t pw_len, size_t *out_len)
{
    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    CHECK(craft_record_blob(name, pw_len, blob, sizeof(blob), &blob_len) == PM_OK);
    kv_put(env, key, blob, blob_len);
    if (out_len) {
        *out_len = blob_len;
    }
}

static void put_crafted_record(backup_env_t *env, const char *name,
                               size_t pw_len, size_t *out_len)
{
    put_crafted_record_at(env, name, name, pw_len, out_len);
}

static bool session_is_clear(const pm_backup_session_t *session)
{
    return !session->valid && session->kind == 0 && session->offset == 0 &&
           session->data_len == 0 && session->data == NULL;
}

static void put_name_list(uint8_t *out, size_t cap, size_t *pos,
                          const char *name)
{
    size_t len = strlen(name);
    CHECK(*pos + 1u + len <= cap);
    if (*pos + 1u + len > cap) {
        return;
    }
    out[(*pos)++] = (uint8_t)len;
    memcpy(&out[*pos], name, len);
    *pos += len;
}

static void test_name_list_empty_uninitialized_and_orphans(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t buf[PM_RECORD_BLOB_MAX];
    size_t len = 99;

    init_vault(&env, &vault, 0x1111u);
    CHECK(pm_vault_name_list_len(&vault, &len) == PM_ERR_NOT_INITIALIZED);
    CHECK(len == 0);
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_name_list(&vault, buf, sizeof(buf), &len) == PM_ERR_NOT_INITIALIZED);
    CHECK(len == 0 && buf[0] == 0);
    CHECK(pm_vault_read_raw_record(&vault, "Orphan", 6, buf, sizeof(buf), &len) ==
          PM_ERR_NOT_INITIALIZED);

    /* Orphan record without metadata is never exposed. */
    put_crafted_record(&env, "Orphan", 10, NULL);
    CHECK(pm_vault_name_list_len(&vault, &len) == PM_ERR_NOT_INITIALIZED);
    CHECK(pm_vault_read_name_list(&vault, buf, sizeof(buf), &len) == PM_ERR_NOT_INITIALIZED);
    CHECK(pm_vault_read_raw_record(&vault, "Orphan", 6, buf, sizeof(buf), &len) ==
          PM_ERR_NOT_INITIALIZED);

    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "Orphan", 6) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));

    /* Empty initialized vault: virtual name-list is zero bytes but valid. */
    setup_vault(&env, &vault, 0x2222u);
    kv_remove(&env, "Orphan");
    len = 99;
    CHECK(pm_vault_name_list_len(&vault, &len) == PM_OK && len == 0);
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_name_list(&vault, buf, sizeof(buf), &len) == PM_OK);
    CHECK(len == 0 && buf[0] == 0xAA);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) == PM_OK);
    CHECK(session.valid && session.kind == PM_BACKUP_KIND_NAME_LIST &&
          session.offset == 0 && session.data_len == 0 && session.data == NULL);
    size_t chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, buf, sizeof(buf), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 1, NULL, 0) ==
          PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    printf("PASS backup name-list uninitialized, empty and orphan handling\n");
}

static void test_name_list_sorting_format_and_ignored_blobs(void)
{
    backup_env_t env;
    pm_vault_t vault;
    setup_vault(&env, &vault, 0x3333u);

    const char *insert_order[] = {
        "Zulu", "alpha", "Mike", "bravo", "r01",
        "xxxxxxxxxxxxxxx", "A B", "Charlie", "delta", "echo",
        "foxtrot", "golf", "hotelxxx", "indiaxxx", "julietxx",
        "kilo1234", "limaxxxx",
    };
    for (size_t i = 0; i < sizeof(insert_order) / sizeof(insert_order[0]); i++) {
        CHECK(pm_vault_add(&vault, insert_order[i], strlen(insert_order[i]),
                           "Password1!", 10) == PM_OK);
    }

    /* Legacy rNN/v2 and malformed/truncated blobs are ignored. */
    uint8_t v2[128];
    size_t v2_len = craft_v2_blob("LegacySite", 7, v2, sizeof(v2));
    CHECK(v2_len > 0);
    kv_put(&env, "r07", v2, v2_len);
    uint8_t v2_same[128];
    size_t v2_same_len = craft_v2_blob("OldSite", 3, v2_same, sizeof(v2_same));
    CHECK(v2_same_len > 0);
    kv_put(&env, "OldSite", v2_same, v2_same_len);

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    CHECK(craft_record_blob("Truncated", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    kv_put(&env, "Truncated", blob, blob_len - 4u);
    CHECK(craft_record_blob("BadMagic", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    blob[0] = 'X';
    kv_put(&env, "BadMagic", blob, blob_len);
    CHECK(craft_record_blob("BadVersion", 10, blob, sizeof(blob), &blob_len) == PM_OK);
    blob[2] = 2u;
    kv_put(&env, "BadVersion", blob, blob_len);

    const char *expected_order[] = {
        "A B", "alpha", "bravo", "Charlie", "delta", "echo", "foxtrot",
        "golf", "hotelxxx", "indiaxxx", "julietxx", "kilo1234", "limaxxxx",
        "Mike", "r01", "xxxxxxxxxxxxxxx", "Zulu",
    };
    uint8_t expected[256];
    size_t expected_len = 0;
    for (size_t i = 0; i < sizeof(expected_order) / sizeof(expected_order[0]); i++) {
        put_name_list(expected, sizeof(expected), &expected_len, expected_order[i]);
    }
    CHECK(expected_len == 123u);
    CHECK(expected_len > PM_RECORD_BLOB_MAX);

    size_t list_len = 0;
    CHECK(pm_vault_name_list_len(&vault, &list_len) == PM_OK);
    CHECK(list_len == expected_len);

    uint8_t actual[256];
    memset(actual, 0xAA, sizeof(actual));
    size_t actual_len = 0;
    CHECK(pm_vault_read_name_list(&vault, actual, sizeof(actual), &actual_len) == PM_OK);
    CHECK(actual_len == expected_len);
    CHECK(memcmp(actual, expected, expected_len) == 0);
    CHECK(!bytes_contain_str(actual, actual_len, "LegacySite"));
    CHECK(!bytes_contain_str(actual, actual_len, "OldSite"));
    CHECK(!bytes_contain_str(actual, actual_len, "Truncated"));
    CHECK(!bytes_contain_str(actual, actual_len, "BadMagic"));

    /* Undersized output fails closed and is wiped; exact fit works. */
    memset(actual, 0xAA, sizeof(actual));
    CHECK(pm_vault_read_name_list(&vault, actual, expected_len - 1u, &actual_len) ==
          PM_ERR_BUFFER_TOO_SMALL);
    CHECK(actual_len == 0);
    for (size_t i = 0; i < expected_len - 1u; i++) {
        CHECK(actual[i] == 0);
    }
    CHECK(pm_vault_read_name_list(&vault, actual, expected_len, &actual_len) == PM_OK);
    CHECK(actual_len == expected_len && memcmp(actual, expected, expected_len) == 0);

    /* Single-scan owned snapshot helper matches the wire name-list bytes. */
    uint8_t *snapshot = NULL;
    size_t snapshot_len = 0;
    CHECK(pm_vault_snapshot_name_list(&vault, &snapshot, &snapshot_len) == PM_OK);
    CHECK(snapshot_len == expected_len && snapshot != NULL &&
          memcmp(snapshot, expected, expected_len) == 0);
    pm_secure_zero(snapshot, snapshot_len);
    free(snapshot);
    CHECK(pm_vault_snapshot_name_list(NULL, &snapshot, &snapshot_len) == PM_ERR_INVALID_ARG &&
          snapshot == NULL && snapshot_len == 0);
    CHECK(pm_vault_snapshot_name_list(&vault, NULL, &snapshot_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_snapshot_name_list(&vault, &snapshot, NULL) == PM_ERR_INVALID_ARG);

    /* Raw record blob by name is byte-identical to NVS v3 bytes, no ID byte. */
    const fake_kv_entry_t *alpha = kv_get(&env, "alpha");
    CHECK(alpha != NULL && alpha->len > 0);
    uint8_t raw[PM_RECORD_BLOB_MAX];
    size_t raw_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, "alpha", 5, raw, sizeof(raw), &raw_len) == PM_OK);
    CHECK(alpha && raw_len == alpha->len && memcmp(raw, alpha->data, raw_len) == 0);
    CHECK(raw[0] == 'P' && raw[1] == 'R' && raw[2] == 3u && raw[3] == 5u);
    CHECK(memcmp(&raw[PM_RECORD_NAME_OFFSET], "alpha", 5) == 0);
    /* Canonical resolution for kind 2. */
    raw_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, "ALPHA", 5, raw, sizeof(raw), &raw_len) == PM_OK);
    CHECK(alpha && raw_len == alpha->len && memcmp(raw, alpha->data, raw_len) == 0);

    /* Helper argument validation. */
    CHECK(pm_vault_name_list_len(NULL, &list_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_name_list_len(&vault, NULL) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_name_list(NULL, actual, sizeof(actual), &actual_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_name_list(&vault, NULL, 0, &actual_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_name_list(&vault, actual, sizeof(actual), NULL) == PM_ERR_INVALID_ARG);

    printf("PASS backup name-list sorting/format/chunks-size and ignored v2/legacy blobs\n");
}

static void test_raw_blob_equality_and_secret_isolation(void)
{
    backup_env_t env;
    pm_vault_t vault;

    setup_vault(&env, &vault, 0x5555u);
    uint8_t vault_key_copy[PM_KEY_LEN];
    memcpy(vault_key_copy, vault.vault_key, sizeof(vault_key_copy));
    uint8_t kek_copy[PM_KEY_LEN];
    CHECK(env.have_kek);
    memcpy(kek_copy, env.last_kek, sizeof(kek_copy));

    const char *pw1 = "SecretPass!998877";
    CHECK(pm_vault_add(&vault, "A", 1, pw1, strlen(pw1)) == PM_OK);

    char long_name[PM_NAME_MAX_LEN + 1];
    memset(long_name, 'N', PM_NAME_MAX_LEN);
    long_name[PM_NAME_MAX_LEN] = '\0';
    char long_pw[PM_PASSWORD_MAX_LEN + 1];
    memset(long_pw, 'P', PM_PASSWORD_MAX_LEN);
    long_pw[PM_PASSWORD_MAX_LEN] = '\0';
    CHECK(pm_vault_add(&vault, long_name, PM_NAME_MAX_LEN,
                       long_pw, PM_PASSWORD_MAX_LEN) == PM_OK);

    const fake_kv_entry_t *meta_nvs = kv_get(&env, PM_META_NVS_KEY);
    const fake_kv_entry_t *rec1_nvs = kv_get(&env, "A");
    const fake_kv_entry_t *rec2_nvs = kv_get(&env, long_name);
    CHECK(meta_nvs && meta_nvs->len == PM_META_BLOB_LEN);
    CHECK(rec1_nvs && rec1_nvs->len > 0 && rec1_nvs->len <= PM_RECORD_BLOB_MAX);
    CHECK(rec2_nvs && rec2_nvs->len == PM_RECORD_BLOB_MAX);
    CHECK(rec2_nvs && rec2_nvs->len == 111u);

    uint8_t meta_out[PM_META_BLOB_LEN];
    size_t meta_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, meta_out, sizeof(meta_out), &meta_len) == PM_OK);
    CHECK(meta_len == PM_META_BLOB_LEN);
    CHECK(memcmp(meta_out, meta_nvs->data, PM_META_BLOB_LEN) == 0);

    uint8_t rec_out[PM_RECORD_BLOB_MAX];
    size_t rec_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, "A", 1, rec_out, sizeof(rec_out), &rec_len) == PM_OK);
    CHECK(rec_len == rec1_nvs->len);
    CHECK(memcmp(rec_out, rec1_nvs->data, rec1_nvs->len) == 0);
    CHECK(rec_out[0] == 'P' && rec_out[1] == 'R' && rec_out[2] == PM_RECORD_FORMAT_VERSION);
    CHECK(rec_out[3] == 1u && rec_out[4] == 'A');
    CHECK(!bytes_contain_str(rec_out, rec_len, pw1));
    CHECK(!bytes_contain_str(rec_out, rec_len, "SecretPass"));

    uint8_t rec2_out[PM_RECORD_BLOB_MAX];
    size_t rec2_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, long_name, PM_NAME_MAX_LEN,
                                   rec2_out, sizeof(rec2_out), &rec2_len) == PM_OK);
    CHECK(rec2_len == rec2_nvs->len);
    CHECK(memcmp(rec2_out, rec2_nvs->data, rec2_nvs->len) == 0);
    CHECK(rec2_out[3] == PM_NAME_MAX_LEN);
    CHECK(memcmp(&rec2_out[PM_RECORD_NAME_OFFSET], long_name, PM_NAME_MAX_LEN) == 0);
    CHECK(!bytes_contain_str(rec2_out, rec2_len, long_pw));

    CHECK(!bytes_contain_str(meta_out, meta_len, "MasterPass1!"));
    CHECK(!bytes_contain(meta_out, meta_len, kek_copy, sizeof(kek_copy)));
    CHECK(!bytes_contain(meta_out, meta_len, vault_key_copy, sizeof(vault_key_copy)));
    CHECK(!bytes_contain_str(rec_out, rec_len, "MasterPass1!"));
    CHECK(!bytes_contain(rec_out, rec_len, kek_copy, sizeof(kek_copy)));
    CHECK(!bytes_contain(rec_out, rec_len, vault_key_copy, sizeof(vault_key_copy)));

    /* Locked state still allows read-only raw snapshots. */
    pm_vault_lock(&vault);
    CHECK(!pm_vault_is_unlocked(&vault));
    memset(meta_out, 0, sizeof(meta_out));
    meta_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, meta_out, sizeof(meta_out), &meta_len) == PM_OK);
    CHECK(meta_len == PM_META_BLOB_LEN);
    CHECK(memcmp(meta_out, meta_nvs->data, PM_META_BLOB_LEN) == 0);
    memset(rec_out, 0, sizeof(rec_out));
    rec_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, "A", 1, rec_out, sizeof(rec_out), &rec_len) == PM_OK);
    CHECK(rec_len == rec1_nvs->len);
    CHECK(memcmp(rec_out, rec1_nvs->data, rec1_nvs->len) == 0);

    printf("PASS raw metadata/v3 record byte equality and secret isolation\n");
}

static void test_no_unlock_or_crypto_and_state_preserved(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t meta[PM_META_BLOB_LEN];
    size_t len = 0;

    setup_vault(&env, &vault, 0x6666u);
    CHECK(pm_vault_add(&vault, "SiteOne", 7, "Password1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "SiteTwo", 7, "Password2!", 10) == PM_OK);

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

    pm_lockout_t lockout_before = vault.lockout;
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    size_t list_len = 0;
    CHECK(pm_vault_name_list_len(&vault, &list_len) == PM_OK);
    CHECK(list_len == (1u + 7u) * 2u);
    CHECK(pm_vault_read_raw_meta(&vault, meta, sizeof(meta), &len) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 16);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "SiteOne", 7) == PM_OK);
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
    CHECK(pm_vault_name_list_len(&vault, &list_len) == PM_OK && list_len == 16u);
    CHECK(pm_vault_read_raw_meta(&vault, meta, sizeof(meta), &len) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 16);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "SiteTwo", 7) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 22, meta, sizeof(meta), &len) == PM_OK && len == 22);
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
    pm_backup_session_clear(&session);
    CHECK(session_is_clear(&session));

    printf("PASS backup operations preserve unlock state and never invoke crypto\n");
}

static void test_raw_helper_arguments_and_caps(void)
{
    backup_env_t env;
    pm_vault_t vault;
    uint8_t buf[PM_RECORD_BLOB_MAX];
    size_t len = 0;

    setup_vault(&env, &vault, 0x7777u);
    CHECK(pm_vault_add(&vault, "Site", 4, "Password1!", 10) == PM_OK);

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

    CHECK(pm_vault_read_raw_record(NULL, "Site", 4, buf, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, NULL, 0, buf, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, "", 0, buf, sizeof(buf), &len) == PM_ERR_NAME);
    CHECK(pm_vault_read_raw_record(&vault, "meta", 4, buf, sizeof(buf), &len) == PM_ERR_RESERVED_NAME);
    CHECK(pm_vault_read_raw_record(&vault, "Site", 4, NULL, sizeof(buf), &len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_read_raw_record(&vault, "Site", 4, buf, sizeof(buf), NULL) == PM_ERR_INVALID_ARG);

    const fake_kv_entry_t *rec1 = kv_get(&env, "Site");
    CHECK(rec1 != NULL);
    memset(buf, 0xAA, sizeof(buf));
    len = 99;
    CHECK(pm_vault_read_raw_record(&vault, "Site", 4, buf, rec1->len - 1u, &len) ==
          PM_ERR_BUFFER_TOO_SMALL);
    CHECK(len == 0);
    for (size_t i = 0; i < rec1->len - 1u; i++) {
        CHECK(buf[i] == 0);
    }
    memset(buf, 0xAA, sizeof(buf));
    len = 99;
    CHECK(pm_vault_read_raw_record(&vault, "Missing", 7, buf, sizeof(buf), &len) == PM_ERR_NOT_FOUND);
    CHECK(len == 0);
    for (size_t i = 0; i < sizeof(buf); i++) {
        CHECK(buf[i] == 0);
    }
    CHECK(pm_vault_read_raw_record(&vault, "Site", 4, buf, rec1->len, &len) == PM_OK);
    CHECK(len == rec1->len);

    /* Uninitialized and corrupt metadata fail closed for all raw helpers. */
    init_vault(&env, &vault, 0x7778u);
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_meta(&vault, buf, sizeof(buf), &len) == PM_ERR_NOT_INITIALIZED);
    CHECK(len == 0 && buf[0] == 0);
    CHECK(pm_vault_read_raw_record(&vault, "Site", 4, buf, sizeof(buf), &len) ==
          PM_ERR_NOT_INITIALIZED);

    setup_vault(&env, &vault, 0x7779u);
    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    uint8_t bad_meta[PM_META_BLOB_LEN];
    memcpy(bad_meta, meta->data, sizeof(bad_meta));
    bad_meta[0] = 'X';
    kv_put(&env, PM_META_NVS_KEY, bad_meta, sizeof(bad_meta));
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_meta(&vault, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(len == 0 && buf[0] == 0);
    CHECK(pm_vault_name_list_len(&vault, &len) == PM_ERR_CORRUPT && len == 0);
    CHECK(pm_vault_read_raw_record(&vault, "Site", 4, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);

    /* Malformed v3 blob is ignored -> NOT_FOUND; malformed key binding and
     * duplicate canonical names fail closed with CORRUPT. */
    setup_vault(&env, &vault, 0x777Au);
    put_crafted_record(&env, "BadRec", 10, NULL);
    fake_kv_entry_t *badrec = fake_kv_find(&env, "BadRec", false);
    CHECK(badrec != NULL);
    if (badrec) {
        badrec->data[0] = 'X';
    }
    memset(buf, 0xAA, sizeof(buf));
    CHECK(pm_vault_read_raw_record(&vault, "BadRec", 6, buf, sizeof(buf), &len) == PM_ERR_NOT_FOUND);
    CHECK(len == 0 && buf[0] == 0);
    kv_remove(&env, "BadRec");

    put_crafted_record_at(&env, "WrongKey", "StoredName", 10, NULL);
    CHECK(pm_vault_read_raw_record(&vault, "WrongKey", 8, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(pm_vault_name_list_len(&vault, &len) == PM_ERR_CORRUPT);
    kv_remove(&env, "WrongKey");

    put_crafted_record(&env, "DupName", 10, NULL);
    put_crafted_record(&env, "dupname", 10, NULL);
    CHECK(pm_vault_read_raw_record(&vault, "DupName", 7, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(pm_vault_read_raw_record(&vault, "dupname", 7, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(pm_vault_read_name_list(&vault, buf, sizeof(buf), &len) == PM_ERR_CORRUPT);
    CHECK(len == 0 && buf[0] == 0);
    kv_remove(&env, "DupName");
    kv_remove(&env, "dupname");

    printf("PASS raw helper argument, cap, corruption and fail-closed handling\n");
}

static void test_select_parser(void)
{
    pm_backup_select_t sel;
    memset(&sel, 0xAA, sizeof(sel));

    uint8_t ok0[4] = { PM_BACKUP_KIND_META, 0x34, 0x12, 0 };
    CHECK(pm_backup_parse_select(ok0, sizeof(ok0), &sel) == PM_OK);
    CHECK(sel.kind == PM_BACKUP_KIND_META && sel.offset == 0x1234u &&
          sel.name_len == 0 && sel.name[0] == '\0');

    uint8_t ok1[4] = { PM_BACKUP_KIND_NAME_LIST, 0xFF, 0xFF, 0 };
    CHECK(pm_backup_parse_select(ok1, sizeof(ok1), &sel) == PM_OK);
    CHECK(sel.kind == PM_BACKUP_KIND_NAME_LIST && sel.offset == 0xFFFFu &&
          sel.name_len == 0);

    uint8_t ok3[4] = { PM_BACKUP_KIND_REVISION, 0x34, 0x12, 0 };
    CHECK(pm_backup_parse_select(ok3, sizeof(ok3), &sel) == PM_OK);
    CHECK(sel.kind == PM_BACKUP_KIND_REVISION && sel.offset == 0x1234u &&
          sel.name_len == 0 && sel.name[0] == '\0');

    uint8_t ok2[7] = { PM_BACKUP_KIND_RECORD, 0x34, 0x12, 3, 'A', ' ', 'B' };
    CHECK(pm_backup_parse_select(ok2, sizeof(ok2), &sel) == PM_OK);
    CHECK(sel.kind == PM_BACKUP_KIND_RECORD && sel.offset == 0x1234u &&
          sel.name_len == 3 && strcmp(sel.name, "A B") == 0);

    /* Max 19-byte select frame: kind 2 + 15-byte name. */
    uint8_t max_frame[PM_BACKUP_SELECT_PAYLOAD_MAX];
    max_frame[0] = PM_BACKUP_KIND_RECORD;
    max_frame[1] = 0xEF;
    max_frame[2] = 0xBE;
    max_frame[3] = 15;
    memset(&max_frame[4], 'a', 15);
    CHECK(sizeof(max_frame) == 19u);
    CHECK(pm_backup_parse_select(max_frame, sizeof(max_frame), &sel) == PM_OK);
    CHECK(sel.kind == PM_BACKUP_KIND_RECORD && sel.offset == 0xBEEFu &&
          sel.name_len == 15 && strlen(sel.name) == 15);

    /* Frame max enforcement. */
    uint8_t too_long[20];
    memset(too_long, 0, sizeof(too_long));
    too_long[0] = PM_BACKUP_KIND_META;
    CHECK(pm_backup_parse_select(too_long, sizeof(too_long), &sel) == PM_ERR_INVALID_ARG);
    uint8_t name16[20];
    memset(name16, 0, sizeof(name16));
    name16[0] = PM_BACKUP_KIND_RECORD;
    name16[3] = 16;
    memset(&name16[4], 'a', 16);
    CHECK(pm_backup_parse_select(name16, 20, &sel) == PM_ERR_INVALID_ARG);

    /* Kind 0/1 exact 4-byte frames with name_len 0 only. */
    uint8_t bad_kind0_name_len[4] = { 0, 0, 0, 1 };
    CHECK(pm_backup_parse_select(bad_kind0_name_len, 4, &sel) == PM_ERR_INVALID_ARG);
    uint8_t bad_kind1_name_len[4] = { 1, 0, 0, 1 };
    CHECK(pm_backup_parse_select(bad_kind1_name_len, 4, &sel) == PM_ERR_INVALID_ARG);
    uint8_t bad_kind3_name_len[4] = { PM_BACKUP_KIND_REVISION, 0, 0, 1 };
    CHECK(pm_backup_parse_select(bad_kind3_name_len, 4, &sel) == PM_ERR_INVALID_ARG);
    uint8_t six3[6] = { PM_BACKUP_KIND_REVISION, 0, 0, 0, 'a', 'b' };
    CHECK(pm_backup_parse_select(six3, 6, &sel) == PM_ERR_INVALID_ARG);
    uint8_t five[5] = { 0, 0, 0, 0, 0 };
    CHECK(pm_backup_parse_select(five, 5, &sel) == PM_ERR_INVALID_ARG);
    uint8_t bad_kind[4] = { 4, 0, 0, 0 };
    CHECK(pm_backup_parse_select(bad_kind, 4, &sel) == PM_ERR_INVALID_ARG);
    uint8_t bad_kind_ff[4] = { 255, 0, 0, 0 };
    CHECK(pm_backup_parse_select(bad_kind_ff, 4, &sel) == PM_ERR_INVALID_ARG);

    /* Kind 2 name length/frame/name validation. */
    uint8_t kind2_empty[4] = { 2, 0, 0, 0 };
    CHECK(pm_backup_parse_select(kind2_empty, 4, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_short[5] = { 2, 0, 0, 3, 'a' };
    CHECK(pm_backup_parse_select(kind2_short, 5, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_extra[6] = { 2, 0, 0, 1, 'a', 0 };
    CHECK(pm_backup_parse_select(kind2_extra, 6, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_space_lead[6] = { 2, 0, 0, 2, ' ', 'A' };
    CHECK(pm_backup_parse_select(kind2_space_lead, 6, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_space_trail[6] = { 2, 0, 0, 2, 'A', ' ' };
    CHECK(pm_backup_parse_select(kind2_space_trail, 6, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_reserved[8] = { 2, 0, 0, 4, 'm', 'e', 't', 'a' };
    CHECK(pm_backup_parse_select(kind2_reserved, 8, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_reserved2[8] = { 2, 0, 0, 4, 'M', 'E', 'T', 'A' };
    CHECK(pm_backup_parse_select(kind2_reserved2, 8, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_ctrl[6] = { 2, 0, 0, 2, 'A', 0x7f };
    CHECK(pm_backup_parse_select(kind2_ctrl, 6, &sel) == PM_ERR_INVALID_ARG);
    uint8_t kind2_nul[6] = { 2, 0, 0, 2, 'A', 0x00 };
    CHECK(pm_backup_parse_select(kind2_nul, 6, &sel) == PM_ERR_INVALID_ARG);

    CHECK(pm_backup_parse_select(NULL, 4, &sel) == PM_ERR_INVALID_ARG);
    CHECK(pm_backup_parse_select(ok0, 4, NULL) == PM_ERR_INVALID_ARG);

    printf("PASS backup E102 select parser max-19, kinds/name validation\n");
}

static void test_session_chunks_and_offsets(void)
{
    backup_env_t env;
    pm_vault_t vault;
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(session_is_clear(&session));

    setup_vault(&env, &vault, 0x8888u);
    CHECK(pm_vault_add(&vault, "Site", 4, "Password1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "Longer Name 15", 14, "Password2!", 10) == PM_OK);

    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    const fake_kv_entry_t *rec = kv_get(&env, "Site");
    CHECK(meta && meta->len == PM_META_BLOB_LEN);
    CHECK(rec && rec->len > 22 && rec->len <= PM_RECORD_BLOB_MAX);

    /* Kind 0 metadata snapshot + repeated chunks at offsets. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(session.valid && session.kind == PM_BACKUP_KIND_META && session.offset == 0);
    CHECK(session.data_len == PM_META_BLOB_LEN);
    CHECK(session.data && memcmp(session.data, meta->data, PM_META_BLOB_LEN) == 0);

    uint8_t chunk[512];
    size_t chunk_len = 0;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
    CHECK(chunk_len == 22 && memcmp(chunk, meta->data, 22) == 0);
    memset(chunk, 0xAA, sizeof(chunk));
    CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
    CHECK(chunk_len == 22 && memcmp(chunk, meta->data, 22) == 0);
    CHECK(session.offset == 0);

    const uint16_t offsets[] = { 0, 22, 44, 66, 84 };
    const size_t expected_lens[] = { 22, 22, 22, 18, 0 };
    uint8_t rebuilt[PM_META_BLOB_LEN];
    size_t rebuilt_len = 0;
    for (size_t i = 0; i < 5; i++) {
        CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, offsets[i], NULL, 0) == PM_OK);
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

    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 83, NULL, 0) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 1 && chunk[0] == meta->data[83]);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 84, NULL, 0) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 85, NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0xFFFFu, NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    /* Kind 1 name-list snapshot and MTU chunk traversal. */
    size_t list_len = 0;
    CHECK(pm_vault_name_list_len(&vault, &list_len) == PM_OK);
    uint8_t list_expected[64];
    size_t list_expected_len = 0;
    put_name_list(list_expected, sizeof(list_expected), &list_expected_len, "Longer Name 15");
    put_name_list(list_expected, sizeof(list_expected), &list_expected_len, "Site");
    CHECK(list_len == list_expected_len);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) == PM_OK);
    CHECK(session.valid && session.kind == PM_BACKUP_KIND_NAME_LIST &&
          session.data_len == list_len && session.data != NULL);
    uint8_t list_rebuilt[64];
    size_t list_rebuilt_len = 0;
    uint16_t off = 0;
    while (off < list_len) {
        CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, off, NULL, 0) == PM_OK);
        chunk_len = 0;
        CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
        CHECK(chunk_len > 0 && chunk_len <= 22 && off + chunk_len <= list_len);
        CHECK(memcmp(chunk, list_expected + off, chunk_len) == 0);
        memcpy(list_rebuilt + list_rebuilt_len, chunk, chunk_len);
        list_rebuilt_len += chunk_len;
        off = (uint16_t)(off + chunk_len);
    }
    CHECK(list_rebuilt_len == list_len &&
          memcmp(list_rebuilt, list_expected, list_len) == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, (uint16_t)list_len,
                           NULL, 0) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, (uint16_t)(list_len + 1u),
                           NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    /* Kind 2 record by name chunk traversal. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "Site", 4) == PM_OK);
    CHECK(session.valid && session.kind == PM_BACKUP_KIND_RECORD && session.offset == 0);
    CHECK(session.data_len == rec->len && session.data &&
          memcmp(session.data, rec->data, rec->len) == 0);
    rebuilt_len = 0;
    off = 0;
    while (off < rec->len) {
        CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, off, "Site", 4) == PM_OK);
        chunk_len = 0;
        CHECK(pm_backup_read_chunk(&session, 22, chunk, 22, &chunk_len) == PM_OK);
        CHECK(chunk_len > 0 && chunk_len <= 22 && off + chunk_len <= rec->len);
        CHECK(memcmp(chunk, rec->data + off, chunk_len) == 0);
        memcpy(rebuilt + rebuilt_len, chunk, chunk_len);
        rebuilt_len += chunk_len;
        off = (uint16_t)(off + chunk_len);
    }
    CHECK(rebuilt_len == rec->len && memcmp(rebuilt, rec->data, rec->len) == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, (uint16_t)rec->len,
                           "Site", 4) == PM_OK);
    chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD,
                           (uint16_t)(rec->len + 1u), "Site", 4) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    /* Larger MTU, output cap and invalid arguments. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    chunk_len = 0;
    CHECK(pm_backup_read_chunk(&session, 512, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == PM_META_BLOB_LEN && memcmp(chunk, meta->data, PM_META_BLOB_LEN) == 0);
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

    CHECK(session.valid && session.magic != 0);
    pm_backup_session_clear(&session);
    CHECK(session_is_clear(&session) && session.magic == 0);
    pm_backup_session_clear(&session);
    CHECK(session_is_clear(&session));
    pm_backup_session_init(NULL);
    pm_backup_session_clear(NULL);

    printf("PASS backup session kind/offset/chunk/EOF edges and name-list chunking\n");
}

static void test_name_list_120_maxlen_chunks_and_kind2(void)
{
    backup_env_t env;
    pm_vault_t vault;
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    setup_vault(&env, &vault, 0x8A8Au);

    enum { RECORD_COUNT = 120, NAME_LEN = 15, LIST_LEN = RECORD_COUNT * (1 + NAME_LEN) };
    for (unsigned i = 0; i < RECORD_COUNT; i++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "Rec-%011u", i);
        CHECK(strlen(name) == NAME_LEN);
        CHECK(pm_vault_add(&vault, name, NAME_LEN, "Password1!", 10) == PM_OK);
    }

    size_t list_len = 0;
    CHECK(pm_vault_name_list_len(&vault, &list_len) == PM_OK);
    CHECK(list_len == LIST_LEN);

    uint8_t expected[LIST_LEN];
    size_t expected_len = 0;
    for (unsigned i = 0; i < RECORD_COUNT; i++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "Rec-%011u", i);
        put_name_list(expected, sizeof(expected), &expected_len, name);
    }
    CHECK(expected_len == LIST_LEN);

    uint8_t *snapshot = NULL;
    size_t snapshot_len = 0;
    CHECK(pm_vault_snapshot_name_list(&vault, &snapshot, &snapshot_len) == PM_OK);
    CHECK(snapshot_len == LIST_LEN && snapshot != NULL &&
          memcmp(snapshot, expected, LIST_LEN) == 0);
    pm_secure_zero(snapshot, snapshot_len);
    free(snapshot);

    /* Kind 1 through the 4-byte E102 frame, re-SELECT per chunk at 22 and 64
     * bytes until EOF, verifying full canonical [len][name] bytes and offsets. */
    const size_t chunk_sizes[] = { 22, 64 };
    uint8_t rebuilt[LIST_LEN];
    for (size_t ci = 0; ci < sizeof(chunk_sizes) / sizeof(chunk_sizes[0]); ci++) {
        size_t chunk_size = chunk_sizes[ci];
        size_t off = 0;
        size_t selects = 0;
        while (off < LIST_LEN) {
            uint8_t frame[4] = {
                PM_BACKUP_KIND_NAME_LIST,
                (uint8_t)(off & 0xFFu),
                (uint8_t)((off >> 8) & 0xFFu),
                0u,
            };
            pm_backup_select_t sel;
            memset(&sel, 0, sizeof(sel));
            CHECK(pm_backup_parse_select(frame, sizeof(frame), &sel) == PM_OK);
            CHECK(sel.kind == PM_BACKUP_KIND_NAME_LIST && sel.offset == off &&
                  sel.name_len == 0 && sel.name[0] == '\0');
            int iter_before = env.iterate_calls;
            pm_status_t select_st = pm_backup_select(&vault, &session, sel.kind,
                                                     sel.offset, sel.name,
                                                     sel.name_len);
            CHECK(select_st == PM_OK);
            if (select_st != PM_OK) {
                break;
            }
            CHECK(env.iterate_calls == iter_before + 1);
            CHECK(session.valid && session.kind == PM_BACKUP_KIND_NAME_LIST &&
                  session.offset == off && session.data_len == LIST_LEN &&
                  session.data != NULL);

            uint8_t chunk[64];
            memset(chunk, 0xCC, sizeof(chunk));
            size_t chunk_len = 0;
            int iter_before_chunk = env.iterate_calls;
            CHECK(pm_backup_read_chunk(&session, chunk_size, chunk, chunk_size,
                                       &chunk_len) == PM_OK);
            CHECK(env.iterate_calls == iter_before_chunk);
            size_t remaining = LIST_LEN - off;
            size_t expected_chunk = remaining < chunk_size ? remaining : chunk_size;
            CHECK(chunk_len == expected_chunk && chunk_len > 0);
            CHECK(memcmp(chunk, expected + off, expected_chunk) == 0);
            if (chunk_len == 0 || chunk_len > expected_chunk) {
                break;
            }
            memcpy(rebuilt + off, chunk, expected_chunk);
            off += chunk_len;
            selects++;
        }
        CHECK(off == LIST_LEN);
        CHECK(memcmp(rebuilt, expected, LIST_LEN) == 0);
        CHECK(selects == (LIST_LEN + chunk_size - 1u) / chunk_size);

        /* offset == length is valid EOF; offset > length fails closed. */
        uint8_t eof_frame[4] = {
            PM_BACKUP_KIND_NAME_LIST,
            (uint8_t)(LIST_LEN & 0xFFu),
            (uint8_t)((LIST_LEN >> 8) & 0xFFu),
            0u,
        };
        pm_backup_select_t sel;
        CHECK(pm_backup_parse_select(eof_frame, sizeof(eof_frame), &sel) == PM_OK);
        CHECK(pm_backup_select(&vault, &session, sel.kind, sel.offset,
                               sel.name, sel.name_len) == PM_OK);
        CHECK(session.valid && session.offset == LIST_LEN);
        size_t chunk_len = 99;
        uint8_t small[64];
        memset(small, 0xCC, sizeof(small));
        CHECK(pm_backup_read_chunk(&session, chunk_size, small, sizeof(small),
                                   &chunk_len) == PM_OK);
        CHECK(chunk_len == 0 && small[0] == 0xCC);

        uint8_t over_frame[4] = {
            PM_BACKUP_KIND_NAME_LIST,
            (uint8_t)((LIST_LEN + 1u) & 0xFFu),
            (uint8_t)(((LIST_LEN + 1u) >> 8) & 0xFFu),
            0u,
        };
        CHECK(pm_backup_parse_select(over_frame, sizeof(over_frame), &sel) == PM_OK);
        CHECK(pm_backup_select(&vault, &session, sel.kind, sel.offset,
                               sel.name, sel.name_len) == PM_ERR_INVALID_ARG);
        CHECK(session_is_clear(&session));
    }

    /* Session clear/reuse after a kind-1 snapshot is active. */
    uint8_t list_frame[4] = { PM_BACKUP_KIND_NAME_LIST, 0u, 0u, 0u };
    pm_backup_select_t sel;
    CHECK(pm_backup_parse_select(list_frame, sizeof(list_frame), &sel) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, sel.kind, sel.offset,
                           sel.name, sel.name_len) == PM_OK);
    CHECK(session.valid && session.data != NULL);
    pm_backup_session_clear(&session);
    CHECK(session_is_clear(&session) && session.magic == 0);

    /* >99 max-length records are individually reachable through 19-byte kind 2
     * frames and return the exact stored v3 blob bytes. */
    for (unsigned i = 0; i < RECORD_COUNT; i++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "Rec-%011u", i);
        uint8_t frame[4 + NAME_LEN];
        memset(frame, 0, sizeof(frame));
        frame[0] = PM_BACKUP_KIND_RECORD;
        frame[1] = 0;
        frame[2] = 0;
        frame[3] = NAME_LEN;
        memcpy(&frame[4], name, NAME_LEN);
        pm_backup_select_t rsel;
        memset(&rsel, 0, sizeof(rsel));
        CHECK(pm_backup_parse_select(frame, sizeof(frame), &rsel) == PM_OK);
        CHECK(rsel.kind == PM_BACKUP_KIND_RECORD && rsel.name_len == NAME_LEN &&
              rsel.offset == 0 && strcmp(rsel.name, name) == 0);
        CHECK(pm_backup_select(&vault, &session, rsel.kind, rsel.offset,
                               rsel.name, rsel.name_len) == PM_OK);
        const fake_kv_entry_t *rec = kv_get(&env, name);
        CHECK(rec != NULL);
        uint8_t raw[PM_RECORD_BLOB_MAX];
        size_t raw_len = 0;
        CHECK(pm_backup_read_chunk(&session, sizeof(raw), raw, sizeof(raw),
                                   &raw_len) == PM_OK);
        if (rec) {
            CHECK(raw_len == rec->len && memcmp(raw, rec->data, rec->len) == 0);
            CHECK(session.data_len == rec->len);
        }
    }
    pm_backup_session_clear(&session);
    CHECK(session_is_clear(&session));
    pm_secure_zero(rebuilt, sizeof(rebuilt));
    pm_secure_zero(expected, sizeof(expected));

    printf("PASS backup 120 max-length names: kind-1 chunks/EOF and kind-2 reads\n");
}

static void test_session_fail_closed_and_independence(void)
{
    backup_env_t env;
    pm_vault_t vault;
    pm_backup_session_t session;
    pm_backup_session_init(&session);

    /* First-time init must not inspect prior bytes or free an untracked
     * pointer: even a dirty struct carrying the ownership magic and a bogus
     * data pointer must be zeroed without dereferencing/freeing it. */
    pm_backup_session_t dirty;
    memset(&dirty, 0xA5, sizeof(dirty));
    dirty.magic = 0x504D425550534553ULL;
    dirty.data = (uint8_t *)(uintptr_t)0x10;
    dirty.data_len = 8;
    pm_backup_session_init(&dirty);
    CHECK(session_is_clear(&dirty) && dirty.magic == 0);

    init_vault(&env, &vault, 0x9999u);
    put_crafted_record(&env, "OrphanSite", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "OrphanSite", 10) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));

    setup_vault(&env, &vault, 0xAAAAu);
    CHECK(pm_vault_add(&vault, "SiteOne", 7, "Password1!", 10) == PM_OK);

    /* Invalid kind/name clears a prior valid selection (fail closed). */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(!session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, 4, 0, NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));
    uint8_t chunk[PM_BACKUP_MAX_BLOB_LEN];
    size_t chunk_len = 99;
    CHECK(pm_backup_read_chunk(&session, 22, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0);

    /* Kind 3 revision works with no revision callback (reads as 0) and
     * requires initialized metadata. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 0, NULL, 0) == PM_OK);
    CHECK(session.valid && session.kind == PM_BACKUP_KIND_REVISION &&
          session.offset == 0 && session.data_len == PM_BACKUP_REVISION_LEN);
    CHECK(pm_backup_read_chunk(&session, 4, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 4u);
    for (size_t i = 0; i < chunk_len; i++) {
        CHECK(chunk[i] == 0u);
    }
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 8, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 8, chunk, sizeof(chunk), &chunk_len) == PM_OK);
    CHECK(chunk_len == 0u);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 9, NULL, 0) ==
          PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));

    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, "SiteOne", 7) ==
          PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, NULL, 0) ==
          PM_ERR_INVALID_ARG);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "SiteOne ", 8) ==
          PM_ERR_INVALID_ARG);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, " meta ", 6) ==
          PM_ERR_INVALID_ARG);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "meta", 4) ==
          PM_ERR_INVALID_ARG);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "META", 4) ==
          PM_ERR_INVALID_ARG);

    /* Absent record clears. */
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "Missing", 7) ==
          PM_ERR_NOT_FOUND);
    CHECK(session_is_clear(&session));

    /* Malformed v3 blob under its key is ignored -> NOT_FOUND; malformed key
     * binding fails closed CORRUPT. */
    put_crafted_record(&env, "BadRec", 10, NULL);
    fake_kv_entry_t *badrec = fake_kv_find(&env, "BadRec", false);
    CHECK(badrec != NULL);
    if (badrec) {
        badrec->data[0] = 'X';
    }
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "BadRec", 6) ==
          PM_ERR_NOT_FOUND);
    CHECK(session_is_clear(&session));
    kv_remove(&env, "BadRec");

    put_crafted_record_at(&env, "WrongKey", "StoredName", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "WrongKey", 8) ==
          PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));
    kv_remove(&env, "WrongKey");

    /* Legacy rNN/v2 record is ignored by kind 2. */
    uint8_t v2[64];
    size_t v2_len = craft_v2_blob("Legacy", 7, v2, sizeof(v2));
    kv_put(&env, "r07", v2, v2_len);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "Legacy", 6) ==
          PM_ERR_NOT_FOUND);
    CHECK(session_is_clear(&session));
    kv_remove(&env, "r07");

    /* Duplicate canonical names fail closed with CORRUPT and clear. */
    put_crafted_record(&env, "DupRecA", 10, NULL);
    put_crafted_record(&env, "dupreca", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "SiteOne", 7) ==
          PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) ==
          PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));
    kv_remove(&env, "DupRecA");
    kv_remove(&env, "dupreca");

    /* Missing/corrupt metadata clears selection for every kind. */
    kv_remove(&env, PM_META_NVS_KEY);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "SiteOne", 7) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 0, NULL, 0) ==
          PM_ERR_NOT_INITIALIZED);
    CHECK(session_is_clear(&session));

    setup_vault(&env, &vault, 0xBBBBu);
    const fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    uint8_t bad_meta[PM_META_BLOB_LEN];
    memcpy(bad_meta, meta->data, sizeof(bad_meta));
    bad_meta[0] = 'X';
    kv_put(&env, PM_META_NVS_KEY, bad_meta, sizeof(bad_meta));
    put_crafted_record(&env, "OrphanSite", 10, NULL);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_ERR_CORRUPT);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) == PM_ERR_CORRUPT);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0, "OrphanSite", 10) ==
          PM_ERR_CORRUPT);
    CHECK(session_is_clear(&session));

    /* Two connection sessions are independent. */
    setup_vault(&env, &vault, 0xCCCCu);
    CHECK(pm_vault_add(&vault, "ConnSite", 8, "Password1!", 10) == PM_OK);
    pm_backup_session_t s1;
    pm_backup_session_t s2;
    pm_backup_session_init(&s1);
    pm_backup_session_init(&s2);
    CHECK(pm_backup_select(&vault, &s1, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_select(&vault, &s2, PM_BACKUP_KIND_RECORD, 22, "ConnSite", 8) == PM_OK);
    uint8_t c1[32];
    uint8_t c2[32];
    size_t l1 = 0, l2 = 0;
    CHECK(pm_backup_read_chunk(&s1, 22, c1, sizeof(c1), &l1) == PM_OK && l1 == 22);
    CHECK(pm_backup_read_chunk(&s2, 22, c2, sizeof(c2), &l2) == PM_OK && l2 > 0);
    const fake_kv_entry_t *meta_ok = kv_get(&env, PM_META_NVS_KEY);
    const fake_kv_entry_t *rec_ok = kv_get(&env, "ConnSite");
    CHECK(memcmp(c1, meta_ok->data, l1) == 0);
    CHECK(memcmp(c2, rec_ok->data + 22, l2) == 0);
    CHECK(s1.kind == PM_BACKUP_KIND_META && s1.offset == 0);
    CHECK(s2.kind == PM_BACKUP_KIND_RECORD && s2.offset == 22);

    CHECK(pm_backup_select(NULL, &s1, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(session_is_clear(&s1));
    CHECK(pm_backup_select(&vault, NULL, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(s2.valid);
    pm_backup_session_clear(&s1);
    CHECK(session_is_clear(&s1) && s1.magic == 0);
    CHECK(s2.valid);
    pm_backup_session_clear(&s2);
    CHECK(session_is_clear(&s2) && s2.magic == 0);

    printf("PASS backup session fail-closed, corrupt metadata and connection isolation\n");
}

int main(void)
{
    test_name_list_empty_uninitialized_and_orphans();
    test_name_list_sorting_format_and_ignored_blobs();
    test_raw_blob_equality_and_secret_isolation();
    test_no_unlock_or_crypto_and_state_preserved();
    test_raw_helper_arguments_and_caps();
    test_select_parser();
    test_session_chunks_and_offsets();
    test_name_list_120_maxlen_chunks_and_kind2();
    test_session_fail_closed_and_independence();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password backup tests passed\n");
    return 0;
}
