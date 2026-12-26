/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for authenticated name-keyed vault management (BLE 0xE104/
 * 0xE105): frame validation/status precedence, shared lockout, generated and
 * manual passwords, atomic rename/rollback, name-key NVS storage and legacy
 * rNN exclusion. Uses the real password_policy.c, password_vault.c and
 * password_admin.c with deterministic injected crypto/KV callbacks.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "password_policy.h"
#include "password_vault.h"
#include "password_backup.h"
#include "password_admin.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* ------------------------------------------------------------------------- */
/* Deterministic test doubles                                                */
/* ------------------------------------------------------------------------- */

#define FAKE_KV_MAX_ENTRIES 160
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
    int read_calls;
    int write_calls;
    int erase_calls;
    int iterate_calls;
    bool fail_pbkdf2;
    bool fail_encrypt;
    bool fail_decrypt;
    int fail_decrypt_call_at;
    bool fail_write;
    bool fail_read;
    bool fail_erase;
    bool fail_erase_removes_key;
    bool fail_iterate;
    char fail_erase_key[FAKE_KV_KEY_MAX];
    char fail_exists_key[FAKE_KV_KEY_MAX];
    char corrupt_read_key[FAKE_KV_KEY_MAX];
} admin_env_t;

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

static uint32_t fake_rng_next(admin_env_t *env)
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
    admin_env_t *env = (admin_env_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(fake_rng_next(env) & 0xFFu);
    }
}

static uint64_t fake_now_ms(void *ctx)
{
    return ((admin_env_t *)ctx)->now_ms;
}

static int fake_pbkdf2(void *ctx,
                       const char *password, size_t password_len,
                       const uint8_t *salt, size_t salt_len,
                       uint32_t iterations,
                       uint8_t *out, size_t out_len)
{
    admin_env_t *env = (admin_env_t *)ctx;
    env->pbkdf2_calls++;
    if (env->fail_pbkdf2) {
        return -1;
    }
    uint64_t seed = 0x243F6A8885A308D3ULL;
    seed = fnv_mix(seed, (uint8_t)(iterations));
    seed = fnv_mix(seed, (uint8_t)(iterations >> 8));
    seed = fnv_mix(seed, (uint8_t)(iterations >> 16));
    seed = fnv_mix(seed, (uint8_t)(iterations >> 24));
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
    h = fnv_mix(h, (uint8_t)((pos >> 16) & 0xFFu));
    h = fnv_mix(h, (uint8_t)((pos >> 24) & 0xFFu));
    return (uint8_t)(splitmix64(h) >> 32);
}

static void fake_gcm_tag(const uint8_t key[PM_KEY_LEN],
                         const uint8_t nonce[PM_NONCE_LEN],
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *ciphertext, size_t ciphertext_len,
                         uint8_t tag[PM_TAG_LEN])
{
    uint64_t h = 0xA4093822299F31D0ULL;
    for (size_t i = 0; i < PM_KEY_LEN; i++) {
        h = fnv_mix(h, key[i]);
    }
    for (size_t i = 0; i < PM_NONCE_LEN; i++) {
        h = fnv_mix(h, nonce[i]);
    }
    h = fnv_mix(h, (uint8_t)(aad_len & 0xFFu));
    h = fnv_mix(h, (uint8_t)((aad_len >> 8) & 0xFFu));
    for (size_t i = 0; i < aad_len; i++) {
        h = fnv_mix(h, aad[i]);
    }
    h = fnv_mix(h, (uint8_t)(ciphertext_len & 0xFFu));
    h = fnv_mix(h, (uint8_t)((ciphertext_len >> 8) & 0xFFu));
    for (size_t i = 0; i < ciphertext_len; i++) {
        h = fnv_mix(h, ciphertext[i]);
    }
    uint64_t tag_hi = splitmix64(h);
    uint64_t tag_lo = splitmix64(h ^ 0x082EFA98EC4E6C89ULL);
    for (size_t i = 0; i < 8; i++) {
        tag[i] = (uint8_t)(tag_hi >> (i * 8u));
        tag[8 + i] = (uint8_t)(tag_lo >> (i * 8u));
    }
}

static int fake_gcm_encrypt(void *ctx,
                            const uint8_t key[PM_KEY_LEN],
                            const uint8_t nonce[PM_NONCE_LEN],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *plaintext, size_t plaintext_len,
                            uint8_t *ciphertext, uint8_t tag[PM_TAG_LEN])
{
    admin_env_t *env = (admin_env_t *)ctx;
    env->encrypt_calls++;
    if (env->fail_encrypt) {
        return -1;
    }
    for (size_t i = 0; i < plaintext_len; i++) {
        ciphertext[i] = (uint8_t)(plaintext[i] ^ fake_keystream_byte(key, nonce, i));
    }
    fake_gcm_tag(key, nonce, aad, aad_len, ciphertext, plaintext_len, tag);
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
    admin_env_t *env = (admin_env_t *)ctx;
    env->decrypt_calls++;
    if (env->fail_decrypt ||
        (env->fail_decrypt_call_at > 0 &&
         env->decrypt_calls == env->fail_decrypt_call_at)) {
        return -1;
    }
    uint8_t expected[PM_TAG_LEN];
    fake_gcm_tag(key, nonce, aad, aad_len, ciphertext, ciphertext_len, expected);
    uint8_t diff = 0;
    for (size_t i = 0; i < PM_TAG_LEN; i++) {
        diff |= (uint8_t)(expected[i] ^ tag[i]);
    }
    if (diff != 0) {
        return -1;
    }
    for (size_t i = 0; i < ciphertext_len; i++) {
        plaintext[i] = (uint8_t)(ciphertext[i] ^ fake_keystream_byte(key, nonce, i));
    }
    return 0;
}

static fake_kv_entry_t *fake_kv_find(admin_env_t *env, const char *key, bool create)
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
    if (create && free_slot != NULL) {
        memset(free_slot, 0, sizeof(*free_slot));
        strncpy(free_slot->key, key, sizeof(free_slot->key) - 1);
        return free_slot;
    }
    return NULL;
}

static int fake_kv_read(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    admin_env_t *env = (admin_env_t *)ctx;
    env->read_calls++;
    if (env->fail_read) {
        if (out_len) {
            *out_len = 0;
        }
        return -1;
    }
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
    if (env->corrupt_read_key[0] != '\0' &&
        strcmp(env->corrupt_read_key, key) == 0 && entry->len > 0) {
        out[entry->len - 1u] ^= 0x01u;
    }
    return 0;
}

static int fake_kv_write(void *ctx, const char *key, const uint8_t *data, size_t len)
{
    admin_env_t *env = (admin_env_t *)ctx;
    if (env->fail_write) {
        return -1;
    }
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
    admin_env_t *env = (admin_env_t *)ctx;
    env->erase_calls++;
    if (env->fail_erase) {
        return -1;
    }
    if (env->fail_erase_key[0] != '\0' && key &&
        strcmp(env->fail_erase_key, key) == 0) {
        if (env->fail_erase_removes_key) {
            fake_kv_entry_t *entry = fake_kv_find(env, key, false);
            if (entry && entry->present) {
                memset(entry, 0, sizeof(*entry));
            }
        }
        return -1;
    }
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
    admin_env_t *env = (admin_env_t *)ctx;
    if (env->fail_exists_key[0] != '\0' && key &&
        strcmp(env->fail_exists_key, key) == 0) {
        return -1;
    }
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    return (entry && entry->present) ? 1 : 0;
}

static int fake_kv_iterate(void *ctx,
                           int (*cb)(void *cb_ctx, const char *key),
                           void *cb_ctx)
{
    admin_env_t *env = (admin_env_t *)ctx;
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

static pm_vault_ops_t make_ops(admin_env_t *env)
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

static void env_reset(admin_env_t *env, uint32_t seed)
{
    memset(env, 0, sizeof(*env));
    env->rng_state = seed ? seed : 1u;
    env->now_ms = 1000;
}

static void init_vault(admin_env_t *env, pm_vault_t *vault, uint32_t seed)
{
    env_reset(env, seed);
    pm_vault_ops_t ops = make_ops(env);
    CHECK(pm_vault_init(vault, &ops) == PM_OK);
}

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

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

static bool kv_contains_text(const admin_env_t *env, const char *needle)
{
    for (size_t i = 0; i < FAKE_KV_MAX_ENTRIES; i++) {
        const fake_kv_entry_t *entry = &env->entries[i];
        if (entry->present && bytes_contain_str(entry->data, entry->len, needle)) {
            return true;
        }
    }
    return false;
}

static fake_kv_entry_t *kv_get(admin_env_t *env, const char *key)
{
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    return (entry && entry->present) ? entry : NULL;
}

static void kv_remove(admin_env_t *env, const char *key)
{
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    if (entry && entry->present) {
        memset(entry, 0, sizeof(*entry));
    }
}

static bool kv_entries_unchanged(const admin_env_t *env,
                                 const fake_kv_entry_t *snapshot)
{
    return memcmp(env->entries, snapshot,
                  sizeof(env->entries)) == 0;
}

static void kv_put_raw(admin_env_t *env, const char *key,
                       const uint8_t *data, size_t len)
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

static size_t build_frame(uint8_t *out, size_t cap,
                          uint8_t opcode, uint8_t flags, uint8_t mode,
                          uint8_t mask, uint8_t gen_len,
                          const uint8_t *local, size_t local_len,
                          const uint8_t *target, size_t target_len,
                          const uint8_t *new_name, size_t new_len,
                          const uint8_t *secret, size_t secret_len)
{
    size_t total = PM_ADMIN_FRAME_HEADER_LEN + local_len + target_len +
                   new_len + secret_len;
    if (!out || total > cap || total > PM_ADMIN_FRAME_MAX_LEN ||
        local_len > 255u || target_len > 255u ||
        new_len > 255u || secret_len > 255u) {
        return 0;
    }
    out[0] = PM_ADMIN_VERSION;
    out[1] = opcode;
    out[2] = flags;
    out[3] = mode;
    out[4] = mask;
    out[5] = gen_len;
    out[6] = (uint8_t)local_len;
    out[7] = (uint8_t)target_len;
    out[8] = (uint8_t)new_len;
    out[9] = (uint8_t)secret_len;
    size_t pos = PM_ADMIN_FRAME_HEADER_LEN;
    if (local_len) {
        memcpy(&out[pos], local, local_len);
        pos += local_len;
    }
    if (target_len) {
        memcpy(&out[pos], target, target_len);
        pos += target_len;
    }
    if (new_len) {
        memcpy(&out[pos], new_name, new_len);
        pos += new_len;
    }
    if (secret_len) {
        memcpy(&out[pos], secret, secret_len);
        pos += secret_len;
    }
    return total;
}

static size_t make_frame(uint8_t *out, size_t cap,
                         uint8_t opcode, uint8_t flags, uint8_t mode,
                         uint8_t mask, uint8_t gen_len,
                         const char *local, const char *target,
                         const char *new_name, const char *secret)
{
    const uint8_t *local_p = (const uint8_t *)local;
    const uint8_t *target_p = (const uint8_t *)target;
    const uint8_t *new_p = (const uint8_t *)new_name;
    const uint8_t *secret_p = (const uint8_t *)secret;
    return build_frame(out, cap, opcode, flags, mode, mask, gen_len,
                       local_p, local ? strlen(local) : 0,
                       target_p, target ? strlen(target) : 0,
                       new_p, new_name ? strlen(new_name) : 0,
                       secret_p, secret ? strlen(secret) : 0);
}

static uint16_t result_remaining(const uint8_t r[PM_ADMIN_RESULT_LEN])
{
    return (uint16_t)(r[4] | ((uint16_t)r[5] << 8));
}

static void check_result(const uint8_t r[PM_ADMIN_RESULT_LEN],
                         uint8_t opcode, uint8_t status)
{
    CHECK(r[0] == PM_ADMIN_VERSION);
    CHECK(r[1] == opcode);
    CHECK(r[2] == status);
    CHECK(r[3] == 0);
    CHECK(r[6] == 0);
    CHECK(r[7] == 0);
}

static void run_admin(pm_vault_t *vault, const uint8_t *frame, size_t len,
                      bool busy, uint8_t result[PM_ADMIN_RESULT_LEN])
{
    memset(result, 0xAA, PM_ADMIN_RESULT_LEN);
    pm_admin_execute(vault, frame, len, busy, result);
}

static void do_setup(admin_env_t *env, pm_vault_t *vault,
                     const char *local, uint8_t result[PM_ADMIN_RESULT_LEN])
{
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_SETUP,
                            0, 0, 0, 0, local, NULL, NULL, NULL);
    CHECK(len > 0);
    run_admin(vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_SETUP, PM_ADMIN_STATUS_OK);
    CHECK(!pm_vault_is_unlocked(vault));
    pm_secure_zero(frame, sizeof(frame));
    (void)env;
}

static bool decrypt_via_vault(pm_vault_t *vault, const char *local, uint8_t id,
                              char *out, size_t cap, size_t *out_len)
{
    if (pm_vault_is_unlocked(vault)) {
        pm_vault_lock(vault);
    }
    if (pm_vault_unlock(vault, local, strlen(local)) != PM_OK) {
        return false;
    }
    pm_status_t st = pm_vault_decrypt(vault, id, out, cap, out_len);
    pm_vault_lock(vault);
    return st == PM_OK;
}

static bool password_matches_mask(const char *pw, size_t len, uint8_t mask)
{
    if (!pw || len < PM_GEN_MIN_LEN || len > PM_GEN_MAX_LEN) {
        return false;
    }
    bool seen[4] = { false, false, false, false };
    for (size_t i = 0; i < len; i++) {
        char c = pw[i];
        if (!pm_is_printable_nonspace((uint8_t)c)) {
            return false;
        }
        size_t group = 4;
        if (c >= 'A' && c <= 'Z') {
            group = 0;
        } else if (c >= 'a' && c <= 'z') {
            group = 1;
        } else if (c >= '0' && c <= '9') {
            group = 2;
        } else if (strchr("!@#$%^&*()-_=+[]{};:,.?/|~", c) != NULL) {
            group = 3;
        }
        if (group >= 4 || (mask & (1u << group)) == 0u) {
            return false;
        }
        seen[group] = true;
    }
    for (size_t g = 0; g < 4; g++) {
        if ((mask & (1u << g)) != 0u && !seen[g]) {
            return false;
        }
    }
    return true;
}

static uint8_t blob_header_id(const fake_kv_entry_t *entry)
{
    return (entry && entry->len >= PM_RECORD_HEADER_FIXED_LEN) ? entry->data[3] : 0;
}

static void blob_nonce(const fake_kv_entry_t *entry, uint8_t out[PM_NONCE_LEN])
{
    CHECK(entry != NULL);
    if (!entry || entry->len < PM_RECORD_HEADER_FIXED_LEN) {
        memset(out, 0, PM_NONCE_LEN);
        return;
    }
    size_t name_len = entry->data[4];
    if (PM_RECORD_NONCE_OFFSET(name_len) + PM_NONCE_LEN > entry->len) {
        memset(out, 0, PM_NONCE_LEN);
        return;
    }
    memcpy(out, &entry->data[PM_RECORD_NONCE_OFFSET(name_len)], PM_NONCE_LEN);
}

static size_t craft_valid_record(uint8_t id, const char *name,
                                 uint8_t *blob, size_t cap)
{
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t tag[PM_TAG_LEN];
    for (size_t i = 0; i < sizeof(nonce); i++) {
        nonce[i] = (uint8_t)(id * 13u + i + 1u);
    }
    for (size_t i = 0; i < sizeof(ciphertext); i++) {
        ciphertext[i] = (uint8_t)(id * 7u + i + 3u);
    }
    for (size_t i = 0; i < sizeof(tag); i++) {
        tag[i] = (uint8_t)(id * 3u + i + 0x40u);
    }
    size_t blob_len = 0;
    CHECK(pm_record_build_blob(id, name, strlen(name), nonce,
                               ciphertext, 10, tag,
                               blob, cap, &blob_len) == PM_OK);
    return blob_len;
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_setup_add_names_and_nvs_keys(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];

    /* Pin the wire constants/status values from the issue contract. */
    CHECK(PM_ADMIN_VERSION == 1u);
    CHECK(PM_ADMIN_FRAME_HEADER_LEN == 10u);
    CHECK(PM_ADMIN_FRAME_MAX_LEN == 168u);
    CHECK(PM_ADMIN_RESULT_LEN == 8u);
    CHECK(PM_ADMIN_OPCODE_SETUP == 1u);
    CHECK(PM_ADMIN_OPCODE_ADD == 2u);
    CHECK(PM_ADMIN_OPCODE_UPDATE == 3u);
    CHECK(PM_ADMIN_OPCODE_DELETE == 4u);
    CHECK(PM_ADMIN_FLAG_CHANGE_NAME == 1u);
    CHECK(PM_ADMIN_FLAG_REPLACE_PASSWORD == 2u);
    CHECK(PM_ADMIN_MODE_GENERATE == 0u);
    CHECK(PM_ADMIN_MODE_MANUAL == 1u);
    CHECK(PM_ADMIN_STATUS_OK == 0u);
    CHECK(PM_ADMIN_STATUS_INVALID_ARG == 1u);
    CHECK(PM_ADMIN_STATUS_BAD_AUTH == 2u);
    CHECK(PM_ADMIN_STATUS_LOCKED == 3u);
    CHECK(PM_ADMIN_STATUS_NOT_FOUND == 4u);
    CHECK(PM_ADMIN_STATUS_FULL == 5u);
    CHECK(PM_ADMIN_STATUS_NOT_INITIALIZED == 6u);
    CHECK(PM_ADMIN_STATUS_ALREADY_INITIALIZED == 7u);
    CHECK(PM_ADMIN_STATUS_BUSY == 8u);
    CHECK(PM_ADMIN_STATUS_INTERNAL == 9u);
    CHECK(PM_ADMIN_STATUS_DUPLICATE_NAME == 10u);
    CHECK(PM_ADMIN_STATUS_RESERVED_NAME == 11u);

    init_vault(&env, &vault, 0x1001u);

    const char *local = "MasterPass1!";
    do_setup(&env, &vault, local, result);
    CHECK(result_remaining(result) == 0);
    CHECK(kv_get(&env, PM_META_NVS_KEY) != NULL);
    CHECK(kv_get(&env, "r01") == NULL);
    CHECK(!kv_contains_text(&env, local));

    const char *pw1 = "WorkPass1!";
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, " Work ", pw1);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(!pm_vault_is_unlocked(&vault));
    fake_kv_entry_t *work = kv_get(&env, "Work");
    CHECK(work != NULL);
    CHECK(kv_get(&env, " Work ") == NULL);
    CHECK(kv_get(&env, "r01") == NULL);
    CHECK(work && work->data[0] == 'P' && work->data[1] == 'R' &&
          work->data[2] == PM_RECORD_FORMAT_VERSION);
    CHECK(work && work->data[3] == 1 && work->data[4] == 4);
    CHECK(work && memcmp(&work->data[PM_RECORD_NAME_OFFSET], "Work", 4) == 0);
    CHECK(!kv_contains_text(&env, pw1));
    CHECK(!bytes_contain_str(result, sizeof(result), pw1));

    /* Generated My Pass: 16 chars, all sets, no plaintext in NVS/result. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_GENERATE, PM_CHARSET_ALL,
                     PM_GEN_DEFAULT_LEN, local, NULL, "My Pass", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    fake_kv_entry_t *mypass = kv_get(&env, "My Pass");
    CHECK(mypass != NULL && blob_header_id(mypass) == 2);
    char decrypted[PM_PASSWORD_MAX_LEN + 1];
    size_t dec_len = 0;
    memset(decrypted, 0, sizeof(decrypted));
    CHECK(decrypt_via_vault(&vault, local, 2, decrypted, sizeof(decrypted), &dec_len));
    CHECK(dec_len == PM_GEN_DEFAULT_LEN && strlen(decrypted) == PM_GEN_DEFAULT_LEN);
    CHECK(password_matches_mask(decrypted, dec_len, PM_CHARSET_ALL));
    CHECK(!kv_contains_text(&env, decrypted));
    CHECK(!bytes_contain_str(result, sizeof(result), decrypted));
    pm_secure_zero(decrypted, sizeof(decrypted));

    /* Case-preserving display/storage and canonical duplicate rejection. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Alice", "AlicePass1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Alice") != NULL && blob_header_id(kv_get(&env, "Alice")) == 3);
    CHECK(kv_get(&env, "alice") == NULL);

    int writes_before = env.write_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, " alice ", "AlicePass2!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_DUPLICATE_NAME);
    CHECK(env.write_calls == writes_before);

    /* Reserved meta names are rejected before auth/PBKDF2. */
    const char *reserved_names[] = { "meta", "Meta", " meta ", "META" };
    for (size_t i = 0; i < sizeof(reserved_names) / sizeof(reserved_names[0]); i++) {
        int kdf_before = env.pbkdf2_calls;
        writes_before = env.write_calls;
        len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                         0, PM_ADMIN_MODE_MANUAL, 0, 0,
                         local, NULL, reserved_names[i], "SomePass1!");
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_RESERVED_NAME);
        CHECK(env.pbkdf2_calls == kdf_before);
        CHECK(env.write_calls == writes_before);
    }
    CHECK(kv_get(&env, "Meta") == NULL);

    /* Name boundary 15 accepted, 16/empty/space-only/non-ASCII/control rejected. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "ABCDEFGHIJKLMNO", "Fifteen1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "ABCDEFGHIJKLMNO") != NULL);

    struct { const char *name; size_t len; } bad_names[] = {
        { "ABCDEFGHIJKLMNOP", 16 },
        { "", 0 },
        { "   ", 3 },
        { "bad\tname", 8 },
        { "\xc3\xa9", 2 },
        { "bad\x7f", 4 },
    };
    for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        int kdf_before = env.pbkdf2_calls;
        writes_before = env.write_calls;
        len = build_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                          0, PM_ADMIN_MODE_MANUAL, 0, 0,
                          (const uint8_t *)local, strlen(local),
                          NULL, 0,
                          (const uint8_t *)bad_names[i].name, bad_names[i].len,
                          (const uint8_t *)"SomePass1!", 10);
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INVALID_ARG);
        CHECK(env.pbkdf2_calls == kdf_before);
        CHECK(env.write_calls == writes_before);
    }

    /* Internal spaces are significant; legitimate rNN-looking name is a key. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "my site", "MyPass12!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "my site") != NULL);
    CHECK(kv_get(&env, "my") == NULL);

    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "r42", "LegitKey1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    fake_kv_entry_t *legit = kv_get(&env, "r42");
    CHECK(legit != NULL && legit->data[4] == 3);
    CHECK(legit && memcmp(&legit->data[PM_RECORD_NAME_OFFSET], "r42", 3) == 0);
    CHECK(kv_get(&env, "r01") == NULL && kv_get(&env, "r02") == NULL);

    /* Backup index sees the header IDs of name-keyed records only. */
    uint8_t mask[PM_BACKUP_INDEX_LEN];
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask[0] == 0x3Fu); /* ids 1..6 */
    CHECK(mask[1] == 0x00u);

    pm_secure_zero(frame, sizeof(frame));
    printf("PASS admin SETUP/ADD name keys, trimming, duplicates, reserved and bounds\n");
}

static void expect_invalid(pm_vault_t *vault, admin_env_t *env,
                           const uint8_t *frame, size_t len,
                           uint8_t expected_echo, bool busy)
{
    uint8_t result[PM_ADMIN_RESULT_LEN];
    int kdf_before = env->pbkdf2_calls;
    int writes_before = env->write_calls;
    int erases_before = env->erase_calls;
    uint32_t failures_before = vault->lockout.consecutive_failures;
    run_admin(vault, frame, len, busy, result);
    check_result(result, expected_echo, PM_ADMIN_STATUS_INVALID_ARG);
    CHECK(env->pbkdf2_calls == kdf_before);
    CHECK(env->write_calls == writes_before);
    CHECK(env->erase_calls == erases_before);
    CHECK(vault->lockout.consecutive_failures == failures_before);
}

static void test_frame_validation(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN + 8];
    const char *local = "MasterPass1!";
    init_vault(&env, &vault, 0x2001u);
    do_setup(&env, &vault, local, result);

    /* NULL/short/oversize/version/opcode/length mismatch. */
    expect_invalid(&vault, &env, NULL, 0, 0, false);
    expect_invalid(&vault, &env, NULL, 5, 0, false);
    uint8_t one[1] = { 1 };
    expect_invalid(&vault, &env, one, 1, 0, false);
    uint8_t version_bad[PM_ADMIN_FRAME_MAX_LEN + 8];
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Name", "Secret1!");
    CHECK(len > PM_ADMIN_FRAME_HEADER_LEN);
    memcpy(version_bad, frame, len);
    version_bad[0] = 2;
    expect_invalid(&vault, &env, version_bad, len, PM_ADMIN_OPCODE_ADD, false);
    expect_invalid(&vault, &env, frame, len - 1u, PM_ADMIN_OPCODE_ADD, false);
    memcpy(frame + len, &(uint8_t){ 0 }, 1);
    expect_invalid(&vault, &env, frame, len + 1u, PM_ADMIN_OPCODE_ADD, false);
    /* Oversize (>168) */
    memset(frame, 0, sizeof(frame));
    frame[0] = 1;
    frame[1] = PM_ADMIN_OPCODE_ADD;
    expect_invalid(&vault, &env, frame, PM_ADMIN_FRAME_MAX_LEN + 1u,
                   PM_ADMIN_OPCODE_ADD, false);

    const uint8_t bad_opcodes[] = { 0, 5, 6, 255 };
    for (size_t i = 0; i < sizeof(bad_opcodes); i++) {
        uint8_t b[PM_ADMIN_FRAME_HEADER_LEN];
        memset(b, 0, sizeof(b));
        b[0] = 1;
        b[1] = bad_opcodes[i];
        b[6] = 8;
        uint8_t p[18];
        memcpy(p, b, sizeof(b));
        memcpy(p + sizeof(b), "Abcdef1!", 8);
        expect_invalid(&vault, &env, p, sizeof(p), bad_opcodes[i], false);
    }

    /* Field rules per opcode: flags, mode, mask, gen_len, local, names, secret. */
    struct {
        uint8_t opcode, flags, mode, mask, gen;
        const char *loc, *target, *new_name, *secret;
    } cases[] = {
        { 1, 1, 0, 0, 0, local, NULL, NULL, NULL },
        { 1, 0, 1, 0, 0, local, NULL, NULL, NULL },
        { 1, 0, 0, 1, 0, local, NULL, NULL, NULL },
        { 1, 0, 0, 0, 16, local, NULL, NULL, NULL },
        { 1, 0, 0, 0, 0, local, "x", NULL, NULL },
        { 1, 0, 0, 0, 0, local, NULL, "Name", NULL },
        { 1, 0, 0, 0, 0, local, NULL, NULL, "Secret1!" },
        { 2, 1, 1, 0, 0, local, NULL, "Name", "Secret1!" },
        { 2, 0, 1, 0, 0, local, "x", "Name", "Secret1!" },
        { 2, 0, 1, 0, 0, local, NULL, NULL, "Secret1!" },
        { 2, 0, 2, 0, 0, local, NULL, "Name", "Secret1!" },
        { 2, 0, 0, 0, 0, local, NULL, "Name", NULL },
        { 2, 0, 0, 0x10, 16, local, NULL, "Name", NULL },
        { 2, 0, 0, 1, 0, local, NULL, "Name", NULL },
        { 2, 0, 0, 1, 7, local, NULL, "Name", NULL },
        { 2, 0, 0, 1, 65, local, NULL, "Name", NULL },
        { 2, 0, 0, 1, 16, local, NULL, "Name", "Secret1!" },
        { 2, 0, 1, 1, 0, local, NULL, "Name", "Secret1!" },
        { 2, 0, 1, 0, 16, local, NULL, "Name", "Secret1!" },
        { 2, 0, 1, 0, 0, local, NULL, "Name", NULL },
        { 2, 0, 1, 0, 0, local, NULL, "Name", "Short1!" },
        { 2, 0, 1, 0, 0, local, NULL, "Name", "Has space1" },
        { 2, 0, 1, 0, 0, "Short1!", NULL, "Name", "Secret1!" },
        { 2, 0, 1, 0, 0, "Has space1", NULL, "Name", "Secret1!" },
        { 3, 0, 0, 0, 0, local, "Work", NULL, NULL },
        { 3, 4, 0, 0, 0, local, "Work", NULL, NULL },
        { 3, 1, 1, 0, 0, local, "Work", "New", NULL },
        { 3, 1, 0, 1, 0, local, "Work", "New", NULL },
        { 3, 1, 0, 0, 16, local, "Work", "New", NULL },
        { 3, 1, 0, 0, 0, local, "Work", "New", "Secret1!" },
        { 3, 1, 0, 0, 0, local, NULL, "New", NULL },
        { 3, 1, 0, 0, 0, local, "Work", NULL, NULL },
        { 3, 1, 0, 0, 0, local, "Work", "ABCDEFGHIJKLMNOP", NULL },
        { 3, 2, 0, 0, 0, local, "Work", "New", NULL },
        { 3, 3, 1, 0, 0, local, "Work", NULL, "Secret1!" },
        { 3, 3, 0, 0, 0, local, "Work", "New", NULL },
        { 3, 2, 0, 0, 0, local, NULL, NULL, NULL },
        { 4, 1, 0, 0, 0, local, "Work", NULL, NULL },
        { 4, 0, 1, 0, 0, local, "Work", NULL, NULL },
        { 4, 0, 0, 1, 0, local, "Work", NULL, NULL },
        { 4, 0, 0, 0, 8, local, "Work", NULL, NULL },
        { 4, 0, 0, 0, 0, local, "Work", "New", NULL },
        { 4, 0, 0, 0, 0, local, "Work", NULL, "Secret1!" },
        { 4, 0, 0, 0, 0, local, NULL, NULL, NULL },
        { 4, 0, 0, 0, 0, local, "ABCDEFGHIJKLMNOP", NULL, NULL },
        { 4, 0, 0, 0, 0, local, "bad\tname", NULL, NULL },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        len = make_frame(frame, sizeof(frame), cases[i].opcode, cases[i].flags,
                         cases[i].mode, cases[i].mask, cases[i].gen,
                         cases[i].loc, cases[i].target, cases[i].new_name,
                         cases[i].secret);
        if (len == 0) {
            /* Rebuild local 8 chars for "Short1!" is 7, so build failed? */
            uint8_t raw[PM_ADMIN_FRAME_MAX_LEN];
            memset(raw, 0, sizeof(raw));
            raw[0] = 1;
            raw[1] = cases[i].opcode;
            raw[2] = cases[i].flags;
            raw[3] = cases[i].mode;
            raw[4] = cases[i].mask;
            raw[5] = cases[i].gen;
            size_t llen = strlen(cases[i].loc);
            raw[6] = (uint8_t)llen;
            memcpy(raw + 10, cases[i].loc, llen);
            len = 10 + llen;
            expect_invalid(&vault, &env, raw, len, cases[i].opcode, false);
        } else {
            expect_invalid(&vault, &env, frame, len, cases[i].opcode, false);
        }
    }

    /* Local-password length/character violations incl. NUL/control/non-ASCII. */
    const char *seven = "Short1!";
    const char *sixty_five = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA1";
    CHECK(strlen(sixty_five) == 65);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD, 0,
                     PM_ADMIN_MODE_MANUAL, 0, 0, seven, NULL, "Name", "Secret1!");
    expect_invalid(&vault, &env, frame, len, PM_ADMIN_OPCODE_ADD, false);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD, 0,
                     PM_ADMIN_MODE_MANUAL, 0, 0, sixty_five, NULL, "Name", "Secret1!");
    expect_invalid(&vault, &env, frame, len, PM_ADMIN_OPCODE_ADD, false);
    /* NUL/0x1f/0x7f/0x80 inside local password. */
    const uint8_t bad_local_bytes[] = { 0x00, 0x1f, 0x7f, 0x80 };
    for (size_t i = 0; i < sizeof(bad_local_bytes); i++) {
        len = build_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD, 0,
                          PM_ADMIN_MODE_MANUAL, 0, 0,
                          (const uint8_t *)"Abcdef1!", 8,
                          NULL, 0, (const uint8_t *)"Name", 4,
                          (const uint8_t *)"Secret1!", 8);
        frame[PM_ADMIN_FRAME_HEADER_LEN + 3u] = bad_local_bytes[i];
        expect_invalid(&vault, &env, frame, len, PM_ADMIN_OPCODE_ADD, false);
    }
    /* NUL/control in secret and names. */
    const uint8_t bad_secret_bytes[] = { 0x00, 0x1f, 0x7f, 0x80 };
    for (size_t i = 0; i < sizeof(bad_secret_bytes); i++) {
        len = build_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD, 0,
                          PM_ADMIN_MODE_MANUAL, 0, 0,
                          (const uint8_t *)local, strlen(local),
                          NULL, 0, (const uint8_t *)"Name", 4,
                          (const uint8_t *)"Secret1!", 8);
        frame[10 + strlen(local) + 4 + 2] = bad_secret_bytes[i];
        expect_invalid(&vault, &env, frame, len, PM_ADMIN_OPCODE_ADD, false);
        len = build_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD, 0,
                          PM_ADMIN_MODE_MANUAL, 0, 0,
                          (const uint8_t *)local, strlen(local),
                          NULL, 0, (const uint8_t *)"NewName", 7,
                          (const uint8_t *)"Secret1!", 8);
        frame[10 + strlen(local) + 2] = bad_secret_bytes[i];
        expect_invalid(&vault, &env, frame, len, PM_ADMIN_OPCODE_ADD, false);
    }

    /* 64-byte local and manual secret accepted; exact max frame 168 bytes. */
    char local64[65];
    char secret64[65];
    memset(local64, 'L', 64);
    local64[64] = '\0';
    memset(secret64, 'S', 64);
    secret64[64] = '\0';
    const char *name15 = "ABCDEFGHIJKLMNO";
    /* First create a 15-char record with normal local? Setup local is fixed.
     * A 168-byte ADD manual frame: 10 + local64 + name15 + secret64 = 153. */
    len = build_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD, 0,
                      PM_ADMIN_MODE_MANUAL, 0, 0,
                      (const uint8_t *)local, 12,
                      NULL, 0, (const uint8_t *)name15, 15,
                      (const uint8_t *)secret64, 64);
    CHECK(len == 10 + 12 + 15 + 64);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, name15) != NULL);

    /* Exact 168-byte UPDATE both manual frame, local64 auth must fail first
     * (BAD_AUTH) but proves parse accepted length 168; then with real local? */
    char target64name[16];
    memcpy(target64name, name15, 16);
    len = build_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                      PM_ADMIN_FLAG_CHANGE_NAME | PM_ADMIN_FLAG_REPLACE_PASSWORD,
                      PM_ADMIN_MODE_MANUAL, 0, 0,
                      (const uint8_t *)local64, 64,
                      (const uint8_t *)name15, 15,
                      (const uint8_t *)"NewName12345678", 15,
                      (const uint8_t *)secret64, 64);
    CHECK(len == PM_ADMIN_FRAME_MAX_LEN);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_BAD_AUTH);
    CHECK(result_remaining(result) == 0);

    pm_secure_zero(frame, sizeof(frame));
    printf("PASS admin frame validation, opcodes and 168-byte boundary\n");
}

static void test_generation_and_manual_passwords(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    init_vault(&env, &vault, 0x3001u);
    do_setup(&env, &vault, local, result);

    const size_t lengths[] = { 8, 16, 23, 37, 64 };
    uint8_t id = 0;
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "Gen %zu", i);
        size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                                0, PM_ADMIN_MODE_GENERATE, PM_CHARSET_ALL,
                                (uint8_t)lengths[i], local, NULL, name, NULL);
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
        id++;
        fake_kv_entry_t *entry = kv_get(&env, name);
        CHECK(entry != NULL && blob_header_id(entry) == id);
        char pw[PM_PASSWORD_MAX_LEN + 1];
        size_t pw_len = 0;
        memset(pw, 0, sizeof(pw));
        CHECK(decrypt_via_vault(&vault, local, id, pw, sizeof(pw), &pw_len));
        CHECK(pw_len == lengths[i]);
        CHECK(password_matches_mask(pw, pw_len, PM_CHARSET_ALL));
        CHECK(!kv_contains_text(&env, pw));
        CHECK(!bytes_contain_str(result, sizeof(result), pw));
        pm_secure_zero(pw, sizeof(pw));
    }

    /* Every non-empty charset subset at length 16 and a mid length. */
    for (uint8_t mask = 1; mask < 16; mask++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "Mask %u", (unsigned)mask);
        size_t gen_len = (mask == 15u) ? 31u : 16u;
        size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                                0, PM_ADMIN_MODE_GENERATE, mask,
                                (uint8_t)gen_len, local, NULL, name, NULL);
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
        id++;
        fake_kv_entry_t *entry = kv_get(&env, name);
        CHECK(entry != NULL && blob_header_id(entry) == id);
        char pw[PM_PASSWORD_MAX_LEN + 1];
        size_t pw_len = 0;
        memset(pw, 0, sizeof(pw));
        CHECK(decrypt_via_vault(&vault, local, id, pw, sizeof(pw), &pw_len));
        CHECK(pw_len == gen_len);
        CHECK(password_matches_mask(pw, pw_len, mask));
        pm_secure_zero(pw, sizeof(pw));
    }

    /* Fresh nonce for consecutive writes. */
    uint8_t nonce_a[PM_NONCE_LEN];
    uint8_t nonce_b[PM_NONCE_LEN];
    blob_nonce(kv_get(&env, "Gen 0"), nonce_a);
    blob_nonce(kv_get(&env, "Gen 1"), nonce_b);
    CHECK(memcmp(nonce_a, nonce_b, PM_NONCE_LEN) != 0);

    /* Manual password lengths 8 and 64 accepted and stored/decrypted exactly. */
    const char *manual8 = "Manual1!";
    char manual64[65];
    memset(manual64, 'M', 64);
    manual64[64] = '\0';
    const char *names[] = { "Manual Eight", "Manual64" };
    const char *passwords[] = { manual8, manual64 };
    const size_t pw_lens[] = { 8, 64 };
    for (size_t i = 0; i < 2; i++) {
        size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                                0, PM_ADMIN_MODE_MANUAL, 0, 0,
                                local, NULL, names[i], passwords[i]);
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
        id++;
        char pw[PM_PASSWORD_MAX_LEN + 1];
        size_t pw_len = 0;
        memset(pw, 0, sizeof(pw));
        CHECK(decrypt_via_vault(&vault, local, id, pw, sizeof(pw), &pw_len));
        CHECK(pw_len == pw_lens[i] && memcmp(pw, passwords[i], pw_len) == 0);
        CHECK(!kv_contains_text(&env, passwords[i]));
        pm_secure_zero(pw, sizeof(pw));
    }

    pm_secure_zero(frame, sizeof(frame));
    printf("PASS admin generated lengths/masks and manual password rules\n");
}

static void test_update_delete_rollback_and_ids(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    init_vault(&env, &vault, 0x4001u);
    do_setup(&env, &vault, local, result);

    const char *pw1 = "WorkPass1!";
    const char *pw2 = "HomePass2!";
    const char *pw3 = "FarmPass3!";
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Work", pw1);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);

    fake_kv_entry_t *work = kv_get(&env, "Work");
    CHECK(work != NULL && blob_header_id(work) == 1);
    CHECK(pm_vault_backup_index(&vault, (uint8_t[PM_BACKUP_INDEX_LEN]){0}) == PM_OK);
    uint8_t mask[PM_BACKUP_INDEX_LEN];
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK && mask[0] == 0x01u);
    uint8_t old_blob[FAKE_KV_DATA_MAX];
    size_t old_blob_len = work ? work->len : 0;
    uint8_t old_nonce[PM_NONCE_LEN];
    if (work) {
        memcpy(old_blob, work->data, old_blob_len);
        blob_nonce(work, old_nonce);
    }

    /* Rename-only Work -> Home with fresh nonce, same ID/password. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Work", "Home", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    CHECK(!pm_vault_is_unlocked(&vault));
    CHECK(kv_get(&env, "Work") == NULL);
    fake_kv_entry_t *home = kv_get(&env, "Home");
    CHECK(home != NULL && blob_header_id(home) == 1);
    CHECK(home && home->data[4] == 4 &&
          memcmp(&home->data[PM_RECORD_NAME_OFFSET], "Home", 4) == 0);
    uint8_t home_nonce[PM_NONCE_LEN];
    blob_nonce(home, home_nonce);
    CHECK(memcmp(old_nonce, home_nonce, PM_NONCE_LEN) != 0);
    char decrypted[PM_PASSWORD_MAX_LEN + 1];
    size_t dec_len = 0;
    memset(decrypted, 0, sizeof(decrypted));
    CHECK(decrypt_via_vault(&vault, local, 1, decrypted, sizeof(decrypted), &dec_len));
    CHECK(dec_len == strlen(pw1) && strcmp(decrypted, pw1) == 0);
    CHECK(!kv_contains_text(&env, pw1));
    CHECK(!bytes_contain_str(result, sizeof(result), pw1));
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK && mask[0] == 0x01u);

    /* Backup selector maps header ID 1 to the renamed name-key blob bytes. */
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(pm_backup_select(&vault, &session, 1, 0) == PM_OK);
    uint8_t backup_buf[PM_BACKUP_MAX_BLOB_LEN];
    size_t backup_len = 0;
    CHECK(pm_backup_read_chunk(&session, sizeof(backup_buf), backup_buf,
                               sizeof(backup_buf), &backup_len) == PM_OK);
    CHECK(home && backup_len == home->len &&
          memcmp(backup_buf, home->data, backup_len) == 0);
    pm_secure_zero(backup_buf, sizeof(backup_buf));

    /* Password-only Home -> pw2 with fresh nonce, same key/ID. */
    uint8_t nonce_before[PM_NONCE_LEN];
    blob_nonce(home, nonce_before);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_REPLACE_PASSWORD, PM_ADMIN_MODE_MANUAL,
                     0, 0, local, "Home", NULL, pw2);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    home = kv_get(&env, "Home");
    CHECK(home != NULL && blob_header_id(home) == 1);
    uint8_t nonce_after[PM_NONCE_LEN];
    blob_nonce(home, nonce_after);
    CHECK(memcmp(nonce_before, nonce_after, PM_NONCE_LEN) != 0);
    memset(decrypted, 0, sizeof(decrypted));
    CHECK(decrypt_via_vault(&vault, local, 1, decrypted, sizeof(decrypted), &dec_len));
    CHECK(strcmp(decrypted, pw2) == 0);

    /* Both rename + generate: Home -> Garden (20 chars lower+digits). */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME | PM_ADMIN_FLAG_REPLACE_PASSWORD,
                     PM_ADMIN_MODE_GENERATE, PM_CHARSET_LOWER | PM_CHARSET_DIGITS,
                     20, local, "Home", "Garden", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Home") == NULL);
    fake_kv_entry_t *garden = kv_get(&env, "Garden");
    CHECK(garden != NULL && blob_header_id(garden) == 1);
    char garden_pw[PM_PASSWORD_MAX_LEN + 1];
    size_t garden_len = 0;
    memset(garden_pw, 0, sizeof(garden_pw));
    CHECK(decrypt_via_vault(&vault, local, 1, garden_pw, sizeof(garden_pw), &garden_len));
    CHECK(garden_len == 20);
    CHECK(password_matches_mask(garden_pw, garden_len,
                                PM_CHARSET_LOWER | PM_CHARSET_DIGITS));

    /* Case-only key move (same canonical name allowed) + same-exact rewrite. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Garden", "GARDEN", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Garden") == NULL);
    fake_kv_entry_t *upper = kv_get(&env, "GARDEN");
    CHECK(upper != NULL && blob_header_id(upper) == 1);
    char upper_pw[PM_PASSWORD_MAX_LEN + 1];
    size_t upper_len = 0;
    memset(upper_pw, 0, sizeof(upper_pw));
    CHECK(decrypt_via_vault(&vault, local, 1, upper_pw, sizeof(upper_pw), &upper_len));
    CHECK(upper_len == garden_len && memcmp(upper_pw, garden_pw, garden_len) == 0);
    uint8_t upper_nonce_before[PM_NONCE_LEN];
    blob_nonce(upper, upper_nonce_before);
    int erases_before = env.erase_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "GARDEN", "GARDEN", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    upper = kv_get(&env, "GARDEN");
    CHECK(upper != NULL && blob_header_id(upper) == 1);
    CHECK(env.erase_calls == erases_before);
    uint8_t upper_nonce_after[PM_NONCE_LEN];
    blob_nonce(upper, upper_nonce_after);
    CHECK(memcmp(upper_nonce_before, upper_nonce_after, PM_NONCE_LEN) != 0);

    /* Save current state for rollback tests. */
    uint8_t keep_blob[FAKE_KV_DATA_MAX];
    size_t keep_len = upper ? upper->len : 0;
    if (upper) {
        memcpy(keep_blob, upper->data, keep_len);
    }

    /* Rename write failure keeps old key unchanged and creates no new key. */
    env.fail_write = true;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "GARDEN", "Farm", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.fail_write = false;
    fake_kv_entry_t *old_after = kv_get(&env, "GARDEN");
    CHECK(old_after != NULL && old_after->len == keep_len);
    CHECK(old_after && memcmp(old_after->data, keep_blob, keep_len) == 0);
    CHECK(kv_get(&env, "Farm") == NULL);

    /* Rename read-back verify mismatch rolls back new key and keeps old. */
    strncpy(env.corrupt_read_key, "Farm", sizeof(env.corrupt_read_key) - 1u);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "GARDEN", "Farm", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.corrupt_read_key[0] = '\0';
    old_after = kv_get(&env, "GARDEN");
    CHECK(old_after != NULL && old_after->len == keep_len);
    CHECK(old_after && memcmp(old_after->data, keep_blob, keep_len) == 0);
    CHECK(kv_get(&env, "Farm") == NULL);

    /* Erase-old failure rolls back new key and keeps old record. */
    strncpy(env.fail_erase_key, "GARDEN", sizeof(env.fail_erase_key) - 1u);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "GARDEN", "Farm", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.fail_erase_key[0] = '\0';
    old_after = kv_get(&env, "GARDEN");
    CHECK(old_after != NULL && old_after->len == keep_len);
    CHECK(old_after && memcmp(old_after->data, keep_blob, keep_len) == 0);
    CHECK(kv_get(&env, "Farm") == NULL);
    memset(decrypted, 0, sizeof(decrypted));
    CHECK(decrypt_via_vault(&vault, local, 1, decrypted, sizeof(decrypted), &dec_len));
    CHECK(dec_len == garden_len && memcmp(decrypted, garden_pw, garden_len) == 0);

    /* Both rename+replace write failure leaves old record/password intact. */
    env.fail_write = true;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME | PM_ADMIN_FLAG_REPLACE_PASSWORD,
                     PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, "GARDEN", "Farm", pw3);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.fail_write = false;
    old_after = kv_get(&env, "GARDEN");
    CHECK(old_after != NULL && old_after->len == keep_len);
    CHECK(old_after && memcmp(old_after->data, keep_blob, keep_len) == 0);
    CHECK(kv_get(&env, "Farm") == NULL);
    memset(decrypted, 0, sizeof(decrypted));
    CHECK(decrypt_via_vault(&vault, local, 1, decrypted, sizeof(decrypted), &dec_len));
    CHECK(dec_len == garden_len && memcmp(decrypted, garden_pw, garden_len) == 0);

    /* Password-only same-key write failure keeps the previous blob. */
    env.fail_write = true;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_REPLACE_PASSWORD, PM_ADMIN_MODE_MANUAL,
                     0, 0, local, "GARDEN", NULL, pw3);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.fail_write = false;
    old_after = kv_get(&env, "GARDEN");
    CHECK(old_after != NULL && old_after->len == keep_len);
    CHECK(old_after && memcmp(old_after->data, keep_blob, keep_len) == 0);

    /* Second record for duplicate rename and canonical delete. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Other", pw2);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Other") != NULL && blob_header_id(kv_get(&env, "Other")) == 2);

    int kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "GARDEN", " other ", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_DUPLICATE_NAME);
    CHECK(env.pbkdf2_calls == kdf_before + 1); /* auth ran; duplicate after auth */
    CHECK(kv_get(&env, "GARDEN") != NULL && kv_get(&env, "Other") != NULL);
    CHECK(kv_get(&env, "other") == NULL && kv_get(&env, " other ") == NULL);

    /* Reserved names on update/delete precede auth. */
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "GARDEN", " meta ", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_RESERVED_NAME);
    CHECK(env.pbkdf2_calls == kdf_before);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "META", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_RESERVED_NAME);
    CHECK(env.pbkdf2_calls == kdf_before);

    /* Missing targets after auth -> NOT_FOUND. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Missing", "NewName", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_NOT_FOUND);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Missing", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_NOT_FOUND);

    /* Delete resolves canonical target (case-insensitive) and erases exact key. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "other", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Other") == NULL);
    CHECK(!pm_vault_is_unlocked(&vault));
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK && mask[0] == 0x01u);
    CHECK(pm_vault_read_raw_record(&vault, 2, keep_blob, sizeof(keep_blob), &keep_len) ==
          PM_ERR_NOT_FOUND);
    pm_backup_session_init(&session);
    CHECK(pm_backup_select(&vault, &session, 2, 0) == PM_ERR_NOT_FOUND);

    /* ID reuse: delete id1 then ADD gets smallest free ID 1. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "garden", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "GARDEN") == NULL);
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK && mask[0] == 0);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Reused", "Reused1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    fake_kv_entry_t *reused = kv_get(&env, "Reused");
    CHECK(reused != NULL && blob_header_id(reused) == 1);
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK && mask[0] == 0x01u);

    pm_secure_zero(garden_pw, sizeof(garden_pw));
    pm_secure_zero(upper_pw, sizeof(upper_pw));
    pm_secure_zero(decrypted, sizeof(decrypted));
    pm_secure_zero(frame, sizeof(frame));
    printf("PASS admin UPDATE rename/password/both, fresh nonce/AAD and rollback\n");
}

static void test_rename_rollback_kv_exists_edges(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    const char *pw = "OldPass11!";
    char decrypted[PM_PASSWORD_MAX_LEN + 1];
    size_t dec_len = 0;

    init_vault(&env, &vault, 0x4101u);
    do_setup(&env, &vault, local, result);
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Old", pw);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);

    /* old erase removes the old key then reports failure: kv_exists() == 0.
     * The verified new key must be kept, never rolled back into data loss. */
    strncpy(env.fail_erase_key, "Old", sizeof(env.fail_erase_key) - 1u);
    env.fail_erase_removes_key = true;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Old", "New", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.fail_erase_key[0] = '\0';
    env.fail_erase_removes_key = false;
    CHECK(kv_get(&env, "Old") == NULL);
    fake_kv_entry_t *new_key = kv_get(&env, "New");
    CHECK(new_key != NULL && blob_header_id(new_key) == 1);
    CHECK(new_key && new_key->data[4] == 3 &&
          memcmp(&new_key->data[PM_RECORD_NAME_OFFSET], "New", 3) == 0);
    uint8_t mask[PM_BACKUP_INDEX_LEN];
    memset(mask, 0, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK && mask[0] == 0x01u);
    memset(decrypted, 0, sizeof(decrypted));
    CHECK(decrypt_via_vault(&vault, local, 1, decrypted, sizeof(decrypted), &dec_len));
    CHECK(dec_len == strlen(pw) && strcmp(decrypted, pw) == 0);

    /* old erase fails while old remains, and kv_exists() errors (< 0): keep
     * the verified new key too; do not delete it on an unproven probe. */
    admin_env_t env2;
    pm_vault_t vault2;
    init_vault(&env2, &vault2, 0x4201u);
    do_setup(&env2, &vault2, local, result);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Old", pw);
    run_admin(&vault2, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    fake_kv_entry_t *old_entry = kv_get(&env2, "Old");
    uint8_t old_blob[FAKE_KV_DATA_MAX];
    size_t old_len = old_entry ? old_entry->len : 0;
    if (old_entry) {
        memcpy(old_blob, old_entry->data, old_len);
    }
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Old", "New", NULL);
    strncpy(env2.fail_erase_key, "Old", sizeof(env2.fail_erase_key) - 1u);
    strncpy(env2.fail_exists_key, "Old", sizeof(env2.fail_exists_key) - 1u);
    env2.fail_erase_removes_key = false;
    run_admin(&vault2, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env2.fail_erase_key[0] = '\0';
    env2.fail_exists_key[0] = '\0';
    old_entry = kv_get(&env2, "Old");
    CHECK(old_entry != NULL && old_entry->len == old_len &&
          memcmp(old_entry->data, old_blob, old_len) == 0);
    fake_kv_entry_t *new2 = kv_get(&env2, "New");
    CHECK(new2 != NULL && blob_header_id(new2) == 1);
    CHECK(new2 && new2->data[4] == 3 &&
          memcmp(&new2->data[PM_RECORD_NAME_OFFSET], "New", 3) == 0);
    /* Old still exists after failed erase; removing it proves the kept new
     * record decrypts under ID 1 (old behavior for present=1 is covered in
     * test_update_delete_rollback_and_ids). */
    kv_remove(&env2, "Old");
    memset(decrypted, 0, sizeof(decrypted));
    dec_len = 0;
    CHECK(decrypt_via_vault(&vault2, local, 1, decrypted, sizeof(decrypted), &dec_len));
    CHECK(dec_len == strlen(pw) && strcmp(decrypted, pw) == 0);

    pm_secure_zero(old_blob, sizeof(old_blob));
    pm_secure_zero(decrypted, sizeof(decrypted));
    pm_secure_zero(frame, sizeof(frame));
    printf("PASS admin rename rollback keeps verified new key on kv_exists 0/<0\n");
}

static void test_corrupt_duplicate_ids_fail_closed(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    const char *wrong = "WrongPass1!";
    const char *pw = "AlphaPass1!";
    const char *pw2 = "BetaPass2!";
    init_vault(&env, &vault, 0x7101u);
    do_setup(&env, &vault, local, result);

    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Alpha", pw);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Beta", pw2);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(blob_header_id(kv_get(&env, "Alpha")) == 1);
    CHECK(blob_header_id(kv_get(&env, "Beta")) == 2);

    /* Valid-looking name-key record with header ID 1 duplicates Alpha's ID. */
    uint8_t duplicate[PM_RECORD_BLOB_MAX];
    size_t duplicate_len = craft_valid_record(1, "Duplicate", duplicate,
                                               sizeof(duplicate));
    kv_put_raw(&env, "Duplicate", duplicate, duplicate_len);
    fake_kv_entry_t snapshot[FAKE_KV_MAX_ENTRIES];
    memcpy(snapshot, env.entries, sizeof(snapshot));

    int kdf_before = env.pbkdf2_calls;
    int writes_before = env.write_calls;
    int erases_before = env.erase_calls;
    int encrypts_before = env.encrypt_calls;
    int decrypts_before = env.decrypt_calls;

    /* Auth runs, then duplicate header IDs fail closed as INTERNAL before
     * target lookup, decrypt/encrypt, write or erase. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Beta", "Renamed", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(env.encrypt_calls == encrypts_before);
    CHECK(env.decrypt_calls == decrypts_before + 1); /* meta auth only */
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* DELETE of a non-duplicate-ID target and of a duplicate-ID target both
     * fail closed with no erase/repair. */
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Beta", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(kv_entries_unchanged(&env, snapshot));
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Alpha", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* ADD (unique or duplicate name) fails closed before any encrypt/write. */
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "NewName", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(env.encrypt_calls == encrypts_before);
    CHECK(kv_entries_unchanged(&env, snapshot));
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Alpha", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* Malformed/reserved frames still precede corruption and never run PBKDF2. */
    kdf_before = env.pbkdf2_calls;
    uint8_t malformed[PM_ADMIN_FRAME_MAX_LEN];
    size_t malformed_len = make_frame(malformed, sizeof(malformed),
                                      PM_ADMIN_OPCODE_DELETE,
                                      0, 0, 0, 0, local, "Beta", NULL, NULL);
    CHECK(malformed_len > PM_ADMIN_FRAME_HEADER_LEN);
    run_admin(&vault, malformed, malformed_len - 1u, false, result);
    CHECK(result[1] == PM_ADMIN_OPCODE_DELETE &&
          result[2] == PM_ADMIN_STATUS_INVALID_ARG);
    CHECK(env.pbkdf2_calls == kdf_before);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Beta", "meta", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_RESERVED_NAME);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* Wrong auth precedes corruption: BAD_AUTH and shared lockout failure. */
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     wrong, "Beta", "Renamed", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_BAD_AUTH);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(vault.lockout.consecutive_failures == 1);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* Correct auth succeeds (resets failure count) then fails closed. */
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Beta", "Renamed", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(vault.lockout.consecutive_failures == 0);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* BUSY precedes lockout/auth/corruption. */
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Beta", NULL, NULL);
    run_admin(&vault, frame, len, true, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_BUSY);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* LOCKED still precedes corruption/auth and does not run PBKDF2. */
    env.now_ms = 10000;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     wrong, "Beta", "Renamed", NULL);
    for (int i = 0; i < 5; i++) {
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_BAD_AUTH);
    }
    CHECK(vault.lockout.consecutive_failures == PM_LOCKOUT_THRESHOLD);
    CHECK(vault.lockout.locked);
    int kdf_locked = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Beta", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_LOCKED);
    CHECK(env.pbkdf2_calls == kdf_locked);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(kv_entries_unchanged(&env, snapshot));

    /* After corruption is removed and lockout expires, normal operations work. */
    env.now_ms += 61000u;
    CHECK(pm_vault_lockout_remaining_s(&vault) == 0u);
    kv_remove(&env, "Duplicate");
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Beta", "Gamma", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Beta") == NULL);
    fake_kv_entry_t *gamma = kv_get(&env, "Gamma");
    CHECK(gamma != NULL && blob_header_id(gamma) == 2);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Gamma", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Gamma") == NULL);

    /* SETUP on an uninitialized vault with duplicate orphan header IDs fails
     * closed before writing metadata or invoking crypto/PBKDF2. */
    admin_env_t env_u;
    pm_vault_t vault_u;
    init_vault(&env_u, &vault_u, 0x7201u);
    uint8_t one[PM_RECORD_BLOB_MAX];
    uint8_t two[PM_RECORD_BLOB_MAX];
    size_t one_len = craft_valid_record(1, "One", one, sizeof(one));
    size_t two_len = craft_valid_record(1, "Two", two, sizeof(two));
    kv_put_raw(&env_u, "One", one, one_len);
    kv_put_raw(&env_u, "Two", two, two_len);
    fake_kv_entry_t snapshot_u[FAKE_KV_MAX_ENTRIES];
    memcpy(snapshot_u, env_u.entries, sizeof(snapshot_u));
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_SETUP,
                     0, 0, 0, 0, local, NULL, NULL, NULL);
    run_admin(&vault_u, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_SETUP, PM_ADMIN_STATUS_INTERNAL);
    CHECK(env_u.pbkdf2_calls == 0);
    CHECK(env_u.write_calls == 0 && env_u.erase_calls == 0 &&
          env_u.encrypt_calls == 0);
    CHECK(kv_entries_unchanged(&env_u, snapshot_u));
    CHECK(kv_get(&env_u, PM_META_NVS_KEY) == NULL);

    pm_secure_zero(duplicate, sizeof(duplicate));
    pm_secure_zero(malformed, sizeof(malformed));
    pm_secure_zero(frame, sizeof(frame));
    printf("PASS duplicate header IDs fail closed for admin mutations and SETUP\n");
}

static void test_full_capacity_and_delete_by_name(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    init_vault(&env, &vault, 0x4501u);
    do_setup(&env, &vault, local, result);

    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    for (uint32_t i = 1; i <= PM_ID_MAX; i++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "Rec %02u", (unsigned)i);
        uint8_t id = 0;
        CHECK(pm_vault_add(&vault, name, strlen(name), "Password1!", 10, &id) == PM_OK);
        CHECK(id == (uint8_t)i);
    }
    pm_vault_lock(&vault);
    CHECK(kv_get(&env, "r99") == NULL);
    CHECK(kv_get(&env, "Rec 99") != NULL);

    int writes_before = env.write_calls;
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Overflow", "Overflow1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_FULL);
    CHECK(env.write_calls == writes_before);

    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "rec 37", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env, "Rec 37") == NULL);

    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Reused", "Reused1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    fake_kv_entry_t *reused = kv_get(&env, "Reused");
    CHECK(reused != NULL && blob_header_id(reused) == 37);

    /* Backup selector maps header ID 37 back to the name-keyed record. */
    uint8_t raw[PM_RECORD_BLOB_MAX];
    size_t raw_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, 37, raw, sizeof(raw), &raw_len) == PM_OK);
    CHECK(raw_len == reused->len && memcmp(raw, reused->data, raw_len) == 0);

    pm_secure_zero(frame, sizeof(frame));
    printf("PASS admin FULL capacity, delete by canonical name and ID reuse\n");
}

static void test_status_precedence_lockout_and_busy(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    const char *wrong = "WrongPass1!";
    init_vault(&env, &vault, 0x5001u);

    /* Uninitialized state: malformed/reserved precede NOT_INITIALIZED. */
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Name", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_NOT_INITIALIZED);
    CHECK(env.pbkdf2_calls == 0);
    run_admin(&vault, frame, len, true, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_NOT_INITIALIZED);

    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "meta", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_RESERVED_NAME);
    CHECK(env.pbkdf2_calls == 0);

    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Name", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_NOT_INITIALIZED);

    /* Setup then ALREADY_INITIALIZED. */
    do_setup(&env, &vault, local, result);
    int kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_SETUP,
                     0, 0, 0, 0, local, NULL, NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_SETUP, PM_ADMIN_STATUS_ALREADY_INITIALIZED);
    CHECK(env.pbkdf2_calls == kdf_before);

    /* Seed one record for update/delete tests. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Keep", "KeepPass1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    uint8_t keep_blob[FAKE_KV_DATA_MAX];
    size_t keep_len = kv_get(&env, "Keep") ? kv_get(&env, "Keep")->len : 0;
    if (kv_get(&env, "Keep")) {
        memcpy(keep_blob, kv_get(&env, "Keep")->data, keep_len);
    }

    /* Malformed and reserved frames do not update lockout/PBKDF2. */
    kdf_before = env.pbkdf2_calls;
    uint8_t bad_ver[PM_ADMIN_FRAME_HEADER_LEN] = { 2, PM_ADMIN_OPCODE_ADD };
    expect_invalid(&vault, &env, bad_ver, sizeof(bad_ver),
                   PM_ADMIN_OPCODE_ADD, false);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "Meta", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_RESERVED_NAME);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(vault.lockout.consecutive_failures == 0);

    /* Wrong local password failures share the 5/60s lockout. */
    env.now_ms = 10000;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_REPLACE_PASSWORD, PM_ADMIN_MODE_MANUAL,
                     0, 0, wrong, "Keep", NULL, "NewPass1!");
    for (uint32_t i = 1; i <= 4; i++) {
        kdf_before = env.pbkdf2_calls;
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_BAD_AUTH);
        CHECK(env.pbkdf2_calls == kdf_before + 1);
        CHECK(vault.lockout.consecutive_failures == i);
        CHECK(result_remaining(result) == 0);
        CHECK(kv_get(&env, "Keep") && memcmp(kv_get(&env, "Keep")->data,
                                             keep_blob, keep_len) == 0);
        CHECK(!pm_vault_is_unlocked(&vault));
    }
    int writes_before = env.write_calls;
    int erases_before = env.erase_calls;
    kdf_before = env.pbkdf2_calls;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_BAD_AUTH);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(vault.lockout.consecutive_failures == PM_LOCKOUT_THRESHOLD);
    CHECK(vault.lockout.locked);
    CHECK(result_remaining(result) == 60u);
    CHECK(env.write_calls == writes_before && env.erase_calls == erases_before);
    CHECK(kv_get(&env, "Keep") && memcmp(kv_get(&env, "Keep")->data,
                                         keep_blob, keep_len) == 0);

    /* Locked: correct local is rejected without PBKDF2; status precedence. */
    env.now_ms += 1000;
    kdf_before = env.pbkdf2_calls;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "LockedAdd", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_LOCKED);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(result_remaining(result) == 59u);
    CHECK(kv_get(&env, "LockedAdd") == NULL);

    /* Malformed/reserved/SETUP/busy take precedence over LOCKED. */
    uint8_t bad_frame[PM_ADMIN_FRAME_HEADER_LEN] = { 1, PM_ADMIN_OPCODE_ADD };
    run_admin(&vault, bad_frame, sizeof(bad_frame), false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INVALID_ARG);
    CHECK(result_remaining(result) == 59u);
    CHECK(env.pbkdf2_calls == kdf_before);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, " meta ", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_RESERVED_NAME);
    CHECK(result_remaining(result) == 59u);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_SETUP,
                     0, 0, 0, 0, local, NULL, NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_SETUP, PM_ADMIN_STATUS_ALREADY_INITIALIZED);
    CHECK(result_remaining(result) == 59u);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "BusyAdd", "Secret1!");
    run_admin(&vault, frame, len, true, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_BUSY);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(result_remaining(result) == 59u);

    /* Expiry then failure doubles to 120 s, continuing to 3600 s cap. */
    env.now_ms += 59000;
    CHECK(pm_vault_lockout_remaining_s(&vault) == 0);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     wrong, NULL, "Fail", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_BAD_AUTH);
    CHECK(result_remaining(result) == 120u);
    const uint32_t durations[] = { 240, 480, 960, 1920, 3600, 3600 };
    for (size_t i = 0; i < sizeof(durations) / sizeof(durations[0]); i++) {
        env.now_ms += (uint64_t)result_remaining(result) * 1000u;
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_BAD_AUTH);
        CHECK(result_remaining(result) == durations[i]);
    }
    /* Locked response reports remaining and skips PBKDF2. */
    kdf_before = env.pbkdf2_calls;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_LOCKED);
    CHECK(result_remaining(result) == 3600u);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(kv_get(&env, "Fail") == NULL);

    /* Success after expiry resets the failure counter and lockout. */
    env.now_ms += (uint64_t)result_remaining(result) * 1000u;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "AfterLock", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(result_remaining(result) == 0);
    CHECK(vault.lockout.consecutive_failures == 0);
    CHECK(!vault.lockout.locked);
    CHECK(kv_get(&env, "AfterLock") != NULL);

    printf("PASS admin status precedence, shared lockout and busy ordering\n");
}

static void test_admin_lockout_shared_and_reset(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    init_vault(&env, &vault, 0x5101u);
    do_setup(&env, &vault, local, result);

    /* On-device failures lock admin too, without calling PBKDF2. */
    env.now_ms = 5000;
    for (uint32_t i = 0; i < PM_LOCKOUT_THRESHOLD; i++) {
        CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    }
    CHECK(vault.lockout.locked);
    int kdf_before = env.pbkdf2_calls;
    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Shared", "Shared1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_LOCKED);
    CHECK(result_remaining(result) == 60u);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(kv_get(&env, "Shared") == NULL);

    env.now_ms += 60000;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(vault.lockout.consecutive_failures == 0);
    CHECK(!vault.lockout.locked);
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    pm_vault_lock(&vault);

    /* Admin failures lock on-device unlock; successful unlock resets admin. */
    env.now_ms += 10000;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, "WrongPass1!", "Shared", NULL, NULL);
    for (uint32_t i = 0; i < PM_LOCKOUT_THRESHOLD; i++) {
        run_admin(&vault, frame, len, false, result);
        check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_BAD_AUTH);
    }
    CHECK(result_remaining(result) == 60u);
    kdf_before = env.pbkdf2_calls;
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_LOCKED);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(kv_get(&env, "Shared") != NULL);

    env.now_ms += 60000;
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    pm_vault_lock(&vault);
    CHECK(vault.lockout.consecutive_failures == 0);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Shared", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);

    /* INTERNAL mapping for storage/crypto/iteration failures. */
    env.fail_write = true;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "FailWrite", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    env.fail_write = false;
    CHECK(kv_get(&env, "FailWrite") == NULL);

    env.fail_encrypt = true;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    env.fail_encrypt = false;
    CHECK(kv_get(&env, "FailWrite") == NULL);

    env.fail_iterate = true;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    env.fail_iterate = false;
    CHECK(kv_get(&env, "FailWrite") == NULL);

    env.fail_pbkdf2 = true;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    env.fail_pbkdf2 = false;

    env.fail_read = true;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    env.fail_read = false;

    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "One", "Secret1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "One", "Two", NULL);
    /* Rename-only decrypts the old password after successful metadata auth;
     * fail that second GCM decrypt call (the first is meta auth). */
    env.fail_decrypt_call_at = env.decrypt_calls + 2;
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_INTERNAL);
    env.fail_decrypt_call_at = 0;
    CHECK(kv_get(&env, "One") != NULL && kv_get(&env, "Two") == NULL);

    /* Setup failure maps to INTERNAL without leaving initialized state. */
    admin_env_t env2;
    pm_vault_t vault2;
    init_vault(&env2, &vault2, 0x5201u);
    env2.fail_write = true;
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_SETUP,
                     0, 0, 0, 0, local, NULL, NULL, NULL);
    run_admin(&vault2, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_SETUP, PM_ADMIN_STATUS_INTERNAL);
    CHECK(kv_get(&env2, PM_META_NVS_KEY) == NULL);
    env2.fail_write = false;

    printf("PASS admin/on-device shared lockout, reset and INTERNAL mapping\n");
}

static void test_legacy_rnn_ignored_and_backup_mapping(void)
{
    admin_env_t env;
    pm_vault_t vault;
    uint8_t result[PM_ADMIN_RESULT_LEN];
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    const char *local = "MasterPass1!";
    init_vault(&env, &vault, 0x6001u);
    do_setup(&env, &vault, local, result);

    size_t len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                            0, PM_ADMIN_MODE_MANUAL, 0, 0,
                            local, NULL, "Real", "RealPass1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);

    /* Legacy rNN blob whose stored name differs from the NVS key. */
    uint8_t legacy[PM_RECORD_BLOB_MAX];
    size_t legacy_len = craft_valid_record(7, "Legacy", legacy, sizeof(legacy));
    kv_put_raw(&env, "r07", legacy, legacy_len);
    /* Copy of a valid blob under a legacy key also mismatches its name. */
    fake_kv_entry_t *real = kv_get(&env, "Real");
    CHECK(real != NULL);
    if (real) {
        kv_put_raw(&env, "r02", real->data, real->len);
    }

    uint8_t mask[PM_BACKUP_INDEX_LEN];
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault, mask) == PM_OK);
    CHECK(mask[0] == 0x01u);
    for (size_t i = 1; i < sizeof(mask); i++) {
        CHECK(mask[i] == 0);
    }
    uint8_t raw[PM_RECORD_BLOB_MAX];
    size_t raw_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, 7, raw, sizeof(raw), &raw_len) ==
          PM_ERR_NOT_FOUND);
    CHECK(pm_vault_read_raw_record(&vault, 2, raw, sizeof(raw), &raw_len) ==
          PM_ERR_NOT_FOUND);
    CHECK(pm_vault_read_raw_record(&vault, 1, raw, sizeof(raw), &raw_len) == PM_OK);
    CHECK(real && raw_len == real->len && memcmp(raw, real->data, raw_len) == 0);

    /* Admin target resolution never sees/counts/deletes legacy entries. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                     PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                     local, "Legacy", "Moved", NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_NOT_FOUND);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "Legacy", NULL, NULL);
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_NOT_FOUND);
    CHECK(kv_get(&env, "r07") != NULL && kv_get(&env, "r02") != NULL);

    /* Adding a name whose exact NVS key holds a legacy blob does not overwrite. */
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "r07", "OtherPass1!");
    run_admin(&vault, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_DUPLICATE_NAME);
    CHECK(kv_get(&env, "r07") && kv_get(&env, "r07")->len == legacy_len);

    /* A legitimate name like "r07" works in a clean namespace. */
    admin_env_t env2;
    pm_vault_t vault2;
    init_vault(&env2, &vault2, 0x6101u);
    do_setup(&env2, &vault2, local, result);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                     0, PM_ADMIN_MODE_MANUAL, 0, 0,
                     local, NULL, "r07", "LegitPass1!");
    run_admin(&vault2, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    fake_kv_entry_t *legit = kv_get(&env2, "r07");
    CHECK(legit != NULL && blob_header_id(legit) == 1);
    memset(mask, 0xAA, sizeof(mask));
    CHECK(pm_vault_backup_index(&vault2, mask) == PM_OK && mask[0] == 0x01u);
    CHECK(pm_vault_read_raw_record(&vault2, 1, raw, sizeof(raw), &raw_len) == PM_OK);
    CHECK(legit && raw_len == legit->len && memcmp(raw, legit->data, raw_len) == 0);
    len = make_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                     0, 0, 0, 0, local, "R07", NULL, NULL);
    run_admin(&vault2, frame, len, false, result);
    check_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);
    CHECK(kv_get(&env2, "r07") == NULL);

    pm_secure_zero(frame, sizeof(frame));
    printf("PASS legacy rNN exclusion and name-key backup selector mapping\n");
}

int main(void)
{
    test_setup_add_names_and_nvs_keys();
    test_frame_validation();
    test_generation_and_manual_passwords();
    test_update_delete_rollback_and_ids();
    test_rename_rollback_kv_exists_edges();
    test_corrupt_duplicate_ids_fail_closed();
    test_full_capacity_and_delete_by_name();
    test_status_precedence_lockout_and_busy();
    test_admin_lockout_shared_and_reset();
    test_legacy_rnn_ignored_and_backup_mapping();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password admin tests passed\n");
    return 0;
}
