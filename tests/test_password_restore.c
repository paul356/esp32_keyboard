/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for vault_revision persistence, double-buffer atomic restore
 * (BLE 0xE104 opcodes 5..9 / 0xE105 result), rollback/power-loss behavior,
 * backup kind 3 and revision bumps through on-device and BLE admin paths.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "password_policy.h"
#include "password_vault.h"
#include "password_backup.h"
#include "password_admin.h"
#include "password_restore.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

#define FAKE_SLOTS 2
#define FAKE_MAX_ENTRIES 320
#define FAKE_DATA_MAX 256
#define FAKE_KEY_MAX 16

typedef struct {
    char key[FAKE_KEY_MAX];
    uint8_t data[FAKE_DATA_MAX];
    size_t len;
    bool present;
} fake_entry_t;

typedef struct {
    fake_entry_t slots[FAKE_SLOTS][FAKE_MAX_ENTRIES];
    uint8_t control_blob[PM_CONTROL_BLOB_LEN];
    bool control_present;
    uint8_t active_slot;
    uint32_t rng_state;
    uint64_t now_ms;
    int pbkdf2_calls;
    int encrypt_calls;
    int decrypt_calls;
    int read_calls;
    int write_calls;
    int erase_calls;
    int iterate_calls;
    int clear_calls;
    int control_read_calls;
    int control_write_calls;
    int control_clear_calls;
    bool fail_pbkdf2;
    bool fail_encrypt;
    bool fail_decrypt;
    bool fail_read;
    char fail_read_key[FAKE_KEY_MAX];
    bool fail_write;
    bool fail_write_after_store;
    bool fail_full;
    bool fail_erase;
    char fail_erase_key[FAKE_KEY_MAX];
    bool fail_erase_removes_key;
    bool fail_exists;
    bool fail_iterate;
    bool fail_revision_write;
    int fail_revision_full;
    bool fail_control_write;
    int fail_control_full;
    bool fail_control_clear;
    int fail_clear_remaining[FAKE_SLOTS];
} restore_env_t;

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

static uint32_t fake_rng_next(restore_env_t *env)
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
    restore_env_t *env = (restore_env_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(fake_rng_next(env) & 0xFFu);
    }
}

static uint64_t fake_now_ms(void *ctx)
{
    return ((restore_env_t *)ctx)->now_ms;
}

static int fake_pbkdf2(void *ctx,
                       const char *password, size_t password_len,
                       const uint8_t *salt, size_t salt_len,
                       uint32_t iterations,
                       uint8_t *out, size_t out_len)
{
    restore_env_t *env = (restore_env_t *)ctx;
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
    restore_env_t *env = (restore_env_t *)ctx;
    env->encrypt_calls++;
    if (env->fail_encrypt) {
        return -1;
    }
    for (size_t i = 0; i < plaintext_len; i++) {
        ciphertext[i] = (uint8_t)(plaintext[i] ^
                                  fake_keystream_byte(key, nonce, i));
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
    restore_env_t *env = (restore_env_t *)ctx;
    env->decrypt_calls++;
    if (env->fail_decrypt) {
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
        plaintext[i] = (uint8_t)(ciphertext[i] ^
                                 fake_keystream_byte(key, nonce, i));
    }
    return 0;
}

static fake_entry_t *slot_find(restore_env_t *env, uint8_t slot,
                               const char *key, bool create)
{
    if (slot >= FAKE_SLOTS || !key || strlen(key) >= FAKE_KEY_MAX) {
        return NULL;
    }
    fake_entry_t *free_slot = NULL;
    for (size_t i = 0; i < FAKE_MAX_ENTRIES; i++) {
        fake_entry_t *entry = &env->slots[slot][i];
        if (entry->present && strcmp(entry->key, key) == 0) {
            return entry;
        }
        if (!entry->present && entry->key[0] == '\0' && free_slot == NULL) {
            free_slot = entry;
        }
    }
    if (create && free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        strncpy(free_slot->key, key, sizeof(free_slot->key) - 1u);
        return free_slot;
    }
    return NULL;
}

static int slot_kv_read(restore_env_t *env, uint8_t slot, const char *key,
                        uint8_t *out, size_t cap, size_t *out_len)
{
    env->read_calls++;
    if (env->fail_read ||
        (env->fail_read_key[0] != '\0' && key &&
         strcmp(env->fail_read_key, key) == 0)) {
        if (out_len) {
            *out_len = 0;
        }
        return -1;
    }
    fake_entry_t *entry = slot_find(env, slot, key, false);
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
        return out ? 0 : -1;
    }
    memcpy(out, entry->data, entry->len);
    return 0;
}

static int slot_kv_write(restore_env_t *env, uint8_t slot, const char *key,
                         const uint8_t *data, size_t len)
{
    env->write_calls++;
    if (env->fail_full) {
        return PM_KV_ERR_FULL;
    }
    if (env->fail_write) {
        return -1;
    }
    if (!key || !data || len == 0 || len > FAKE_DATA_MAX ||
        slot >= FAKE_SLOTS || strlen(key) >= FAKE_KEY_MAX) {
        return -1;
    }
    fake_entry_t *entry = slot_find(env, slot, key, true);
    if (!entry) {
        return -1;
    }
    memset(entry->data, 0, sizeof(entry->data));
    memcpy(entry->data, data, len);
    entry->len = len;
    entry->present = true;
    if (env->fail_write_after_store) {
        return -1;
    }
    return 0;
}

static int slot_kv_erase(restore_env_t *env, uint8_t slot, const char *key)
{
    env->erase_calls++;
    if (env->fail_erase) {
        return -1;
    }
    if (env->fail_erase_key[0] != '\0' && key &&
        strcmp(env->fail_erase_key, key) == 0) {
        if (env->fail_erase_removes_key) {
            fake_entry_t *found = slot_find(env, slot, key, false);
            if (found && found->present) {
                memset(found, 0, sizeof(*found));
            }
        }
        return -1;
    }
    fake_entry_t *entry = slot_find(env, slot, key, false);
    if (!entry || !entry->present) {
        return 0; /* erasing an absent key is a successful no-op */
    }
    memset(entry, 0, sizeof(*entry));
    return 0;
}

static int slot_kv_exists(restore_env_t *env, uint8_t slot, const char *key)
{
    if (env->fail_exists) {
        return -1;
    }
    fake_entry_t *entry = slot_find(env, slot, key, false);
    return (entry && entry->present) ? 1 : 0;
}

static int slot_kv_iterate(restore_env_t *env, uint8_t slot,
                           int (*cb)(void *cb_ctx, const char *key),
                           void *cb_ctx)
{
    env->iterate_calls++;
    if (env->fail_iterate) {
        return -1;
    }
    for (size_t i = 0; i < FAKE_MAX_ENTRIES; i++) {
        if (!env->slots[slot][i].present) {
            continue;
        }
        char key[FAKE_KEY_MAX];
        memcpy(key, env->slots[slot][i].key, sizeof(key));
        key[sizeof(key) - 1u] = '\0';
        int r = cb(cb_ctx, key);
        if (r != 0) {
            return (r < 0) ? -1 : 0;
        }
    }
    return 0;
}

/* Vault ops route through the cached active slot, mimicking the firmware
 * adapter context. */
static int vault_kv_read(void *ctx, const char *key,
                         uint8_t *out, size_t cap, size_t *out_len)
{
    restore_env_t *env = (restore_env_t *)ctx;
    return slot_kv_read(env, env->active_slot, key, out, cap, out_len);
}

static int vault_kv_write(void *ctx, const char *key,
                          const uint8_t *data, size_t len)
{
    restore_env_t *env = (restore_env_t *)ctx;
    return slot_kv_write(env, env->active_slot, key, data, len);
}

static int vault_kv_erase(void *ctx, const char *key)
{
    restore_env_t *env = (restore_env_t *)ctx;
    return slot_kv_erase(env, env->active_slot, key);
}

static int vault_kv_exists(void *ctx, const char *key)
{
    restore_env_t *env = (restore_env_t *)ctx;
    return slot_kv_exists(env, env->active_slot, key);
}

static int vault_kv_iterate(void *ctx,
                            int (*cb)(void *cb_ctx, const char *key),
                            void *cb_ctx)
{
    restore_env_t *env = (restore_env_t *)ctx;
    return slot_kv_iterate(env, env->active_slot, cb, cb_ctx);
}

static int env_control_decode(restore_env_t *env, pm_vault_control_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!env->control_present) {
        out->present = false;
        out->active_slot = PM_VAULT_SLOT_A;
        out->revision = 0u;
        return 1;
    }
    return pm_vault_control_decode(env->control_blob, PM_CONTROL_BLOB_LEN, out) ==
           PM_OK;
}

static void env_set_control_raw(restore_env_t *env, uint8_t slot, uint64_t rev)
{
    pm_vault_control_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.present = true;
    ctrl.active_slot = slot;
    ctrl.revision = rev;
    pm_vault_control_encode(&ctrl, env->control_blob);
    env->control_present = true;
    env->active_slot = slot;
}

static int fake_control_read(void *ctx, pm_vault_control_t *out)
{
    restore_env_t *env = (restore_env_t *)ctx;
    env->control_read_calls++;
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (!env->control_present) {
        out->present = false;
        out->active_slot = PM_VAULT_SLOT_A;
        out->revision = 0u;
        return 0;
    }
    return pm_vault_control_decode(env->control_blob, PM_CONTROL_BLOB_LEN, out) ==
           PM_OK ? 0 : -1;
}

static int fake_control_write(void *ctx, uint8_t active_slot, uint64_t revision)
{
    restore_env_t *env = (restore_env_t *)ctx;
    env->control_write_calls++;
    if (env->fail_control_write) {
        return -1;
    }
    if (env->fail_control_full > 0) {
        env->fail_control_full--;
        return PM_KV_ERR_FULL;
    }
    if (active_slot > PM_VAULT_SLOT_B) {
        return -1;
    }
    pm_vault_control_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.present = true;
    ctrl.active_slot = active_slot;
    ctrl.revision = revision;
    pm_vault_control_encode(&ctrl, env->control_blob);
    env->control_present = true;
    env->active_slot = active_slot;
    return 0;
}

static int fake_control_clear(void *ctx)
{
    restore_env_t *env = (restore_env_t *)ctx;
    env->control_clear_calls++;
    if (env->fail_control_clear) {
        return -1;
    }
    memset(env->control_blob, 0, sizeof(env->control_blob));
    env->control_present = false;
    env->active_slot = PM_VAULT_SLOT_A;
    return 0;
}

static int fake_revision_read(void *ctx, uint64_t *revision_out)
{
    pm_vault_control_t ctrl;
    if (!revision_out || !env_control_decode((restore_env_t *)ctx, &ctrl)) {
        return -1;
    }
    *revision_out = ctrl.present ? ctrl.revision : 0u;
    return 0;
}

static int fake_revision_write(void *ctx, uint64_t revision)
{
    restore_env_t *env = (restore_env_t *)ctx;
    if (env->fail_revision_write) {
        return -1;
    }
    if (env->fail_revision_full > 0) {
        env->fail_revision_full--;
        return PM_KV_ERR_FULL;
    }
    pm_vault_control_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.present = true;
    ctrl.active_slot = env->active_slot;
    ctrl.revision = revision;
    pm_vault_control_encode(&ctrl, env->control_blob);
    env->control_present = true;
    return 0;
}

static int fake_clear_namespace(void *ctx, uint8_t slot)
{
    restore_env_t *env = (restore_env_t *)ctx;
    env->clear_calls++;
    if (slot >= FAKE_SLOTS) {
        return -1;
    }
    if (env->fail_clear_remaining[slot] > 0) {
        env->fail_clear_remaining[slot]--;
        return -1;
    }
    memset(env->slots[slot], 0, sizeof(env->slots[slot]));
    return 0;
}

static int fake_restore_kv_read(void *ctx, uint8_t slot, const char *key,
                                uint8_t *out, size_t cap, size_t *out_len)
{
    return slot_kv_read((restore_env_t *)ctx, slot, key, out, cap, out_len);
}

static int fake_restore_kv_write(void *ctx, uint8_t slot, const char *key,
                                 const uint8_t *data, size_t len)
{
    return slot_kv_write((restore_env_t *)ctx, slot, key, data, len);
}

static int fake_restore_kv_iterate(void *ctx, uint8_t slot,
                                   int (*cb)(void *cb_ctx, const char *key),
                                   void *cb_ctx)
{
    return slot_kv_iterate((restore_env_t *)ctx, slot, cb, cb_ctx);
}

static pm_vault_ops_t make_vault_ops(restore_env_t *env)
{
    pm_vault_ops_t ops = {
        .ctx = env,
        .pbkdf2_sha256 = fake_pbkdf2,
        .aes_gcm_encrypt = fake_gcm_encrypt,
        .aes_gcm_decrypt = fake_gcm_decrypt,
        .random_bytes = fake_random,
        .now_ms = fake_now_ms,
        .kv_read = vault_kv_read,
        .kv_write = vault_kv_write,
        .kv_erase = vault_kv_erase,
        .kv_exists = vault_kv_exists,
        .kv_iterate = vault_kv_iterate,
        .revision_read = fake_revision_read,
        .revision_write = fake_revision_write,
    };
    return ops;
}

static pm_vault_ops_t make_legacy_vault_ops(restore_env_t *env)
{
    pm_vault_ops_t ops = make_vault_ops(env);
    ops.revision_read = NULL;
    ops.revision_write = NULL;
    return ops;
}

static pm_restore_ops_t make_restore_ops(restore_env_t *env)
{
    pm_restore_ops_t ops = {
        .ctx = env,
        .clear_namespace = fake_clear_namespace,
        .kv_read = fake_restore_kv_read,
        .kv_write = fake_restore_kv_write,
        .kv_iterate = fake_restore_kv_iterate,
        .control_read = fake_control_read,
        .control_write = fake_control_write,
        .control_clear = fake_control_clear,
    };
    return ops;
}

static void env_reset(restore_env_t *env, uint32_t seed)
{
    memset(env, 0, sizeof(*env));
    env->rng_state = seed ? seed : 1u;
    env->now_ms = 1000u;
    env->active_slot = PM_VAULT_SLOT_A;
}

static void init_ctx(restore_env_t *env, pm_vault_t *vault,
                     pm_restore_t *restore)
{
    pm_vault_ops_t vops = make_vault_ops(env);
    CHECK(pm_vault_init(vault, &vops) == PM_OK);
    pm_restore_ops_t rops = make_restore_ops(env);
    CHECK(pm_restore_init(restore, &rops) == PM_OK);
}

static void reboot_ctx(restore_env_t *env, pm_vault_t *vault,
                       pm_restore_t *restore)
{
    pm_vault_control_t ctrl;
    if (env_control_decode(env, &ctrl)) {
        env->active_slot = ctrl.present ? ctrl.active_slot : PM_VAULT_SLOT_A;
    } else {
        env->active_slot = PM_VAULT_SLOT_A;
    }
    init_ctx(env, vault, restore);
    /* Adapter boot cleanup / reset clears the inactive namespace. */
    pm_restore_reset(restore);
}

static void slot_put(restore_env_t *env, uint8_t slot, const char *key,
                     const uint8_t *data, size_t len)
{
    fake_entry_t *entry = slot_find(env, slot, key, true);
    CHECK(entry != NULL);
    if (!entry) {
        return;
    }
    memset(entry->data, 0, sizeof(entry->data));
    memcpy(entry->data, data, len);
    entry->len = len;
    entry->present = true;
}

static void slot_remove(restore_env_t *env, uint8_t slot, const char *key)
{
    fake_entry_t *entry = slot_find(env, slot, key, false);
    if (entry && entry->present) {
        memset(entry, 0, sizeof(*entry));
    }
}

static const fake_entry_t *slot_get(const restore_env_t *env, uint8_t slot,
                                    const char *key)
{
    for (size_t i = 0; i < FAKE_MAX_ENTRIES; i++) {
        const fake_entry_t *entry = &env->slots[slot][i];
        if (entry->present && strcmp(entry->key, key) == 0) {
            return entry;
        }
    }
    return NULL;
}

static size_t slot_present_count(const restore_env_t *env, uint8_t slot)
{
    size_t count = 0;
    for (size_t i = 0; i < FAKE_MAX_ENTRIES; i++) {
        if (env->slots[slot][i].present) {
            count++;
        }
    }
    return count;
}

static size_t craft_record(const char *name, size_t cipher_len, uint8_t seed,
                           uint8_t *blob, size_t cap)
{
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t cipher[PM_RECORD_PASSWORD_MAX];
    uint8_t tag[PM_TAG_LEN];
    for (size_t i = 0; i < sizeof(nonce); i++) {
        nonce[i] = (uint8_t)(seed + i * 3u);
    }
    for (size_t i = 0; i < sizeof(cipher); i++) {
        cipher[i] = (uint8_t)(seed * 7u + i * 5u + 1u);
    }
    for (size_t i = 0; i < sizeof(tag); i++) {
        tag[i] = (uint8_t)(seed + i * 11u + 0x20u);
    }
    size_t blob_len = 0;
    CHECK(pm_record_build_blob(name, strlen(name), nonce,
                               cipher, cipher_len, tag,
                               blob, cap, &blob_len) == PM_OK);
    return blob_len;
}

static void put_u64le(uint8_t *out, uint64_t value)
{
    for (size_t i = 0; i < 8u; i++) {
        out[i] = (uint8_t)((value >> (i * 8u)) & 0xFFu);
    }
}

static size_t make_begin(uint8_t *frame, uint16_t count, uint64_t rev)
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_BEGIN;
    frame[2] = (uint8_t)(count & 0xFFu);
    frame[3] = (uint8_t)((count >> 8) & 0xFFu);
    put_u64le(&frame[4], rev);
    return PM_RESTORE_BEGIN_FRAME_LEN;
}

static size_t make_begin_short(uint8_t *frame, uint16_t count)
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_BEGIN;
    frame[2] = (uint8_t)(count & 0xFFu);
    frame[3] = (uint8_t)((count >> 8) & 0xFFu);
    return PM_RESTORE_BEGIN_SHORT_FRAME_LEN;
}

static size_t make_meta(uint8_t *frame, const uint8_t meta[PM_META_BLOB_LEN])
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_META;
    memcpy(&frame[2], meta, PM_META_BLOB_LEN);
    return PM_RESTORE_META_FRAME_LEN;
}

static size_t make_record(uint8_t *frame, uint16_t slot,
                          const uint8_t *blob, size_t blob_len)
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_RECORD;
    frame[2] = (uint8_t)(slot & 0xFFu);
    frame[3] = (uint8_t)((slot >> 8) & 0xFFu);
    frame[4] = (uint8_t)blob_len;
    memcpy(&frame[5], blob, blob_len);
    return PM_RESTORE_RECORD_HEADER_LEN + blob_len;
}

static size_t make_commit(uint8_t *frame, uint64_t rev)
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_COMMIT;
    put_u64le(&frame[2], rev);
    return PM_RESTORE_COMMIT_FRAME_LEN;
}

static size_t make_commit_short(uint8_t *frame)
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_COMMIT;
    return PM_RESTORE_COMMIT_SHORT_FRAME_LEN;
}

static size_t make_abort(uint8_t *frame)
{
    frame[0] = PM_RESTORE_VERSION;
    frame[1] = PM_RESTORE_OPCODE_ABORT;
    return PM_RESTORE_ABORT_FRAME_LEN;
}

static void check_restore_result(const uint8_t result[PM_RESTORE_RESULT_LEN],
                                 uint8_t opcode, uint8_t status, uint16_t value)
{
    if (result[0] != PM_RESTORE_VERSION || result[1] != opcode ||
        result[2] != status || result[3] != 0u ||
        result[4] != (uint8_t)(value & 0xFFu) ||
        result[5] != (uint8_t)((value >> 8) & 0xFFu) ||
        result[6] != 0u || result[7] != 0u) {
        fprintf(stderr, "  got [%u,%u,%u,%u,%u,%u,%u,%u] want op=%u st=%u val=%u\n",
                result[0], result[1], result[2], result[3], result[4],
                result[5], result[6], result[7],
                (unsigned)opcode, (unsigned)status, (unsigned)value);
    }
    CHECK(result[0] == PM_RESTORE_VERSION);
    CHECK(result[1] == opcode);
    CHECK(result[2] == status);
    CHECK(result[3] == 0u);
    CHECK(result[4] == (uint8_t)(value & 0xFFu));
    CHECK(result[5] == (uint8_t)((value >> 8) & 0xFFu));
    CHECK(result[6] == 0u);
    CHECK(result[7] == 0u);
}

static void run_restore(pm_restore_t *restore, pm_vault_t *vault,
                        const uint8_t *frame, size_t len, bool busy,
                        uint8_t result[PM_RESTORE_RESULT_LEN])
{
    memset(result, 0xAA, PM_RESTORE_RESULT_LEN);
    pm_restore_execute(restore, vault, frame, len, busy, result);
}

static uint64_t vault_rev(pm_vault_t *vault)
{
    uint64_t rev = 0xDEADBEEFULL;
    CHECK(pm_vault_get_revision(vault, &rev) == PM_OK);
    return rev;
}

static void check_unchanged_slot(const restore_env_t *env, uint8_t slot,
                                 const fake_entry_t *snapshot)
{
    CHECK(memcmp(env->slots[slot], snapshot,
                 sizeof(env->slots[slot])) == 0);
}

static void snapshot_slot(const restore_env_t *env, uint8_t slot,
                          fake_entry_t *snapshot)
{
    memcpy(snapshot, env->slots[slot], sizeof(env->slots[slot]));
}

typedef struct {
    char name[PM_NAME_MAX_LEN + 1];
    size_t name_len;
    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t len;
} backup_rec_t;

typedef struct {
    uint8_t meta[PM_META_BLOB_LEN];
    size_t meta_len;
    size_t count;
    backup_rec_t recs[8];
} backup_snapshot_t;

static void build_backup(uint32_t seed, const char *local,
                         const char *const *names, const char *const *passwords,
                         size_t count, backup_snapshot_t *snap)
{
    restore_env_t env;
    pm_vault_t vault;
    env_reset(&env, seed);
    pm_vault_ops_t ops = make_vault_ops(&env);
    CHECK(pm_vault_init(&vault, &ops) == PM_OK);
    CHECK(pm_vault_setup(&vault, local, strlen(local)) == PM_OK);
    for (size_t i = 0; i < count; i++) {
        CHECK(pm_vault_add(&vault, names[i], strlen(names[i]),
                           passwords[i], strlen(passwords[i])) == PM_OK);
    }
    memset(snap, 0, sizeof(*snap));
    CHECK(pm_vault_read_raw_meta(&vault, snap->meta, sizeof(snap->meta),
                                 &snap->meta_len) == PM_OK);
    CHECK(snap->meta_len == PM_META_BLOB_LEN);
    pm_entry_t entries[8];
    size_t listed = 0;
    CHECK(pm_vault_list(&vault, entries, 8, &listed) == PM_OK);
    CHECK(listed == count);
    snap->count = listed;
    for (size_t i = 0; i < listed; i++) {
        backup_rec_t *rec = &snap->recs[i];
        rec->name_len = entries[i].name_len;
        memcpy(rec->name, entries[i].name, entries[i].name_len);
        rec->name[rec->name_len] = '\0';
        CHECK(pm_vault_read_raw_record(&vault, rec->name, rec->name_len,
                                       rec->blob, sizeof(rec->blob),
                                       &rec->len) == PM_OK);
    }
}

static void stage_backup(pm_restore_t *restore, pm_vault_t *vault,
                         const backup_snapshot_t *snap, uint64_t requested)
{
    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN];
    uint8_t result[PM_RESTORE_RESULT_LEN];
    size_t len = make_begin(frame, (uint16_t)snap->count, requested);
    run_restore(restore, vault, frame, len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    len = make_meta(frame, snap->meta);
    run_restore(restore, vault, frame, len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_OK, 0);
    for (size_t i = 0; i < snap->count; i++) {
        len = make_record(frame, (uint16_t)i, snap->recs[i].blob,
                          snap->recs[i].len);
        run_restore(restore, vault, frame, len, false, result);
        check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                             PM_RESTORE_STATUS_OK, (uint16_t)(i + 1u));
    }
}

/* Build one BLE admin frame (password_admin.h). */
static size_t make_admin_frame(uint8_t *out, size_t cap,
                               uint8_t opcode, uint8_t flags, uint8_t mode,
                               uint8_t mask, uint8_t gen_len,
                               const char *local,
                               const char *target, const char *new_name,
                               const char *secret)
{
    size_t local_len = local ? strlen(local) : 0;
    size_t target_len = target ? strlen(target) : 0;
    size_t new_len = new_name ? strlen(new_name) : 0;
    size_t secret_len = secret ? strlen(secret) : 0;
    size_t total = PM_ADMIN_FRAME_HEADER_LEN + local_len + target_len +
                   new_len + secret_len;
    if (total > cap) {
        return 0;
    }
    memset(out, 0, total);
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
    uint8_t *p = out + PM_ADMIN_FRAME_HEADER_LEN;
    if (local_len) {
        memcpy(p, local, local_len);
        p += local_len;
    }
    if (target_len) {
        memcpy(p, target, target_len);
        p += target_len;
    }
    if (new_len) {
        memcpy(p, new_name, new_len);
        p += new_len;
    }
    if (secret_len) {
        memcpy(p, secret, secret_len);
    }
    return total;
}

static void run_admin(pm_vault_t *vault, const uint8_t *frame, size_t len,
                      uint8_t result[PM_ADMIN_RESULT_LEN])
{
    memset(result, 0xAA, PM_ADMIN_RESULT_LEN);
    pm_admin_execute(vault, frame, len, false, result);
}

static void check_admin_result(const uint8_t result[PM_ADMIN_RESULT_LEN],
                               uint8_t opcode, uint8_t status)
{
    CHECK(result[0] == PM_ADMIN_VERSION);
    CHECK(result[1] == opcode);
    CHECK(result[2] == status);
    CHECK(result[3] == 0u);
    CHECK(result[6] == 0u);
    CHECK(result[7] == 0u);
}

/* ------------------------------------------------------------------------- */
/* Control blob and revision                                                 */
/* ------------------------------------------------------------------------- */

static void test_control_codec_and_revision(void)
{
    CHECK(PM_CONTROL_BLOB_LEN == 16u);
    CHECK(PM_CONTROL_NAMESPACE[0] == 'p');
    CHECK(strcmp(PM_VAULT_NAMESPACE_A, "pwvault") == 0);
    CHECK(strcmp(PM_VAULT_NAMESPACE_B, "pwvault_b") == 0);

    pm_vault_control_t ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.present = true;
    ctrl.active_slot = PM_VAULT_SLOT_B;
    ctrl.revision = 0x0102030405060708ULL;
    uint8_t blob[PM_CONTROL_BLOB_LEN];
    memset(blob, 0xAA, sizeof(blob));
    pm_vault_control_encode(&ctrl, blob);
    CHECK(blob[0] == 'P' && blob[1] == 'C' && blob[2] == 1u);
    CHECK(blob[3] == PM_VAULT_SLOT_B);
    CHECK(blob[4] == 0 && blob[5] == 0 && blob[6] == 0 && blob[7] == 0);
    for (size_t i = 0; i < 8u; i++) {
        CHECK(blob[8 + i] == (uint8_t)(8u - i));
    }
    pm_vault_control_t decoded;
    memset(&decoded, 0, sizeof(decoded));
    CHECK(pm_vault_control_decode(blob, sizeof(blob), &decoded) == PM_OK);
    CHECK(decoded.present);
    CHECK(decoded.active_slot == PM_VAULT_SLOT_B);
    CHECK(decoded.revision == ctrl.revision);

    CHECK(pm_vault_control_decode(blob, sizeof(blob) - 1u, &decoded) ==
          PM_ERR_CORRUPT);
    CHECK(pm_vault_control_decode(NULL, sizeof(blob), &decoded) ==
          PM_ERR_INVALID_ARG);
    uint8_t bad[PM_CONTROL_BLOB_LEN];
    memcpy(bad, blob, sizeof(bad));
    bad[0] = 'X';
    CHECK(pm_vault_control_decode(bad, sizeof(bad), &decoded) == PM_ERR_CORRUPT);
    memcpy(bad, blob, sizeof(bad));
    bad[2] = 2u;
    CHECK(pm_vault_control_decode(bad, sizeof(bad), &decoded) == PM_ERR_CORRUPT);
    memcpy(bad, blob, sizeof(bad));
    bad[3] = 2u;
    CHECK(pm_vault_control_decode(bad, sizeof(bad), &decoded) == PM_ERR_CORRUPT);
    memcpy(bad, blob, sizeof(bad));
    bad[4] = 1u;
    CHECK(pm_vault_control_decode(bad, sizeof(bad), &decoded) == PM_ERR_CORRUPT);

    /* Legacy ops with no revision callbacks report 0 and do not persist. */
    restore_env_t env;
    pm_vault_t vault;
    env_reset(&env, 0x1001u);
    pm_vault_ops_t legacy = make_legacy_vault_ops(&env);
    CHECK(pm_vault_init(&vault, &legacy) == PM_OK);
    CHECK(pm_vault_setup(&vault, "LegacyPass1!", 12) == PM_OK);
    CHECK(pm_vault_add(&vault, "Site", 4, "LegacyPw1!", 10) == PM_OK);
    CHECK(vault_rev(&vault) == 0u);
    CHECK(!env.control_present);

    printf("PASS control blob codec/layout and legacy no-callback revision\n");
}

static void test_revision_mutations_and_failures(void)
{
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    pm_entry_t entries[16];
    size_t count = 0;
    env_reset(&env, 0x2001u);
    init_ctx(&env, &vault, &restore);

    CHECK(vault_rev(&vault) == 0u);
    CHECK(pm_vault_setup(&vault, "LocalPass1!", 11) == PM_OK);
    CHECK(vault_rev(&vault) == 1u);
    CHECK(env.control_present);
    pm_vault_control_t ctrl;
    CHECK(env_control_decode(&env, &ctrl));
    CHECK(ctrl.active_slot == PM_VAULT_SLOT_A && ctrl.revision == 1u);

    CHECK(pm_vault_add(&vault, "Alpha", 5, "AlphaPass1!", 11) == PM_OK);
    CHECK(vault_rev(&vault) == 2u);
    CHECK(pm_vault_add(&vault, "Beta", 4, "BetaPass1!", 10) == PM_OK);
    CHECK(vault_rev(&vault) == 3u);

    pm_vault_ref_t ref;
    CHECK(pm_vault_manage_lookup(&vault, "Alpha", 5, &ref) == PM_OK);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "Alpha2", 6, NULL, 0) == PM_OK);
    CHECK(vault_rev(&vault) == 4u);
    CHECK(pm_vault_manage_lookup(&vault, "Alpha2", 6, &ref) == PM_OK);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 NULL, 0, "NewPass123!", 11) == PM_OK);
    CHECK(vault_rev(&vault) == 5u);

    /* On-device delete and admin-style delete each bump exactly once. */
    CHECK(pm_vault_delete(&vault, "Beta", 4) == PM_OK);
    CHECK(vault_rev(&vault) == 6u);
    CHECK(pm_vault_manage_lookup(&vault, "Alpha2", 6, &ref) == PM_OK);
    CHECK(pm_vault_manage_delete(&vault, &ref) == PM_OK);
    CHECK(vault_rev(&vault) == 7u);

    /* Failed/no-op operations never bump the revision. */
    CHECK(pm_vault_setup(&vault, "LocalPass1!", 11) == PM_ERR_ALREADY_INITIALIZED);
    CHECK(vault_rev(&vault) == 7u);
    CHECK(pm_vault_unlock(&vault, "LocalPass1!", 11) == PM_OK);
    CHECK(pm_vault_add(&vault, "Alpha", 5, "AlphaPass1!", 11) == PM_OK);
    CHECK(vault_rev(&vault) == 8u);
    CHECK(pm_vault_add(&vault, "alpha", 5, "AlphaPass1!", 11) ==
          PM_ERR_DUPLICATE_NAME);
    CHECK(vault_rev(&vault) == 8u);
    CHECK(pm_vault_add(&vault, "meta", 4, "AlphaPass1!", 11) ==
          PM_ERR_RESERVED_NAME);
    CHECK(vault_rev(&vault) == 8u);
    CHECK(pm_vault_add(&vault, "bad\tname", 8, "AlphaPass1!", 11) ==
          PM_ERR_NAME);
    CHECK(vault_rev(&vault) == 8u);
    CHECK(pm_vault_delete(&vault, "Missing", 7) == PM_ERR_NOT_FOUND);
    CHECK(vault_rev(&vault) == 8u);
    CHECK(pm_vault_add(&vault, "Other", 5, "OtherPass1!", 11) == PM_OK);
    CHECK(vault_rev(&vault) == 9u);

    CHECK(pm_vault_manage_lookup(&vault, "Alpha", 5, &ref) == PM_OK);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "other", 5, NULL, 0) == PM_ERR_DUPLICATE_NAME);
    CHECK(vault_rev(&vault) == 9u);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "Meta", 4, NULL, 0) == PM_ERR_RESERVED_NAME);
    CHECK(vault_rev(&vault) == 9u);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 NULL, 0, NULL, 0) == PM_ERR_INVALID_ARG);
    CHECK(vault_rev(&vault) == 9u);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 NULL, 0, "Replace12!", 10) == PM_OK);
    CHECK(vault_rev(&vault) == 10u);
    CHECK(pm_vault_delete(&vault, "Other", 5) == PM_OK);
    CHECK(vault_rev(&vault) == 11u);

    /* Write/erase failures roll the reserved revision back. */
    uint64_t before = vault_rev(&vault);
    env.fail_write = true;
    CHECK(pm_vault_add(&vault, "FailAdd", 7, "FailPass1!", 10) ==
          PM_ERR_STORAGE);
    env.fail_write = false;
    CHECK(vault_rev(&vault) == before);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "FailAdd") == NULL);

    env.fail_erase = true;
    CHECK(pm_vault_delete(&vault, "Alpha", 5) == PM_ERR_STORAGE);
    env.fail_erase = false;
    CHECK(vault_rev(&vault) == before);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "Alpha") != NULL);

    CHECK(pm_vault_manage_lookup(&vault, "Alpha", 5, &ref) == PM_OK);
    env.fail_write = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 NULL, 0, "OtherPass1!", 11) == PM_ERR_STORAGE);
    env.fail_write = false;
    CHECK(vault_rev(&vault) == before);

    env.fail_full = true;
    CHECK(pm_vault_add(&vault, "FullAdd", 7, "FullPass1!", 10) == PM_ERR_FULL);
    env.fail_full = false;
    CHECK(vault_rev(&vault) == before);

    env.fail_revision_write = true;
    CHECK(pm_vault_add(&vault, "RevFail", 7, "RevFail1!", 9) == PM_ERR_STORAGE);
    env.fail_revision_write = false;
    CHECK(vault_rev(&vault) == before);

    /* Locked vault cannot mutate; revision unchanged. */
    pm_vault_lock(&vault);
    CHECK(pm_vault_add(&vault, "Locked", 6, "LockedPass1!", 11) ==
          PM_ERR_NOT_UNLOCKED);
    CHECK(pm_vault_delete(&vault, "Alpha", 5) == PM_ERR_NOT_UNLOCKED);
    CHECK(vault_rev(&vault) == before);
    CHECK(pm_vault_unlock(&vault, "LocalPass1!", 11) == PM_OK);

    /* Read/list/backup/export/unlock/lock never bump. */
    CHECK(pm_vault_list(&vault, entries, 16, &count) == PM_OK);
    CHECK(count == 1u);
    CHECK(pm_vault_count(&vault, &count) == PM_OK);
    CHECK(vault_rev(&vault) == before);
    uint8_t raw[PM_META_BLOB_LEN];
    size_t raw_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, raw, sizeof(raw), &raw_len) == PM_OK);
    uint8_t raw_rec[PM_RECORD_BLOB_MAX];
    CHECK(pm_vault_read_raw_record(&vault, "Alpha", 5, raw_rec, sizeof(raw_rec),
                                   &raw_len) == PM_OK);
    uint8_t *names = NULL;
    size_t names_len = 0;
    CHECK(pm_vault_snapshot_name_list(&vault, &names, &names_len) == PM_OK);
    if (names) {
        free(names);
    }
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    for (uint8_t kind = 0; kind <= PM_BACKUP_KIND_REVISION; kind++) {
        const char *name = (kind == PM_BACKUP_KIND_RECORD) ? "Alpha" : NULL;
        size_t name_len = (kind == PM_BACKUP_KIND_RECORD) ? 5u : 0u;
        CHECK(pm_backup_select(&vault, &session, kind, 0, name, name_len) == PM_OK);
        CHECK(pm_backup_read_chunk(&session, 16, raw_rec, sizeof(raw_rec),
                                   &raw_len) == PM_OK);
    }
    pm_backup_session_clear(&session);
    pm_vault_lock(&vault);
    CHECK(pm_vault_unlock(&vault, "LocalPass1!", 11) == PM_OK);
    CHECK(vault_rev(&vault) == before);

    /* Reboot persistence with control state. */
    uint64_t persisted = vault_rev(&vault);
    pm_vault_t rebooted;
    pm_restore_t rebooted_restore;
    reboot_ctx(&env, &rebooted, &rebooted_restore);
    CHECK(vault_rev(&rebooted) == persisted);
    CHECK(pm_vault_unlock(&rebooted, "LocalPass1!", 11) == PM_OK);
    char pw[PM_PASSWORD_MAX_LEN + 1];
    memset(pw, 0, sizeof(pw));
    size_t pw_len = 0;
    CHECK(pm_vault_decrypt(&rebooted, "Alpha", 5, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(pw_len == strlen("Replace12!") && strcmp(pw, "Replace12!") == 0);
    CHECK(vault_rev(&rebooted) == persisted);

    printf("PASS revision increments, failed-op rollback and reboot persistence\n");
}

static void test_revision_partial_rename_delete(void)
{
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    pm_vault_ref_t ref;
    env_reset(&env, 0x2501u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "LocalPass1!", 11) == PM_OK);

    /* Rename write failure before storing anything: old state intact, roll back. */
    CHECK(pm_vault_add(&vault, "RenameA", 7, "PassA123!", 9) == PM_OK);
    uint64_t rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "RenameA", 7, &ref) == PM_OK);
    env.fail_write = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "RenameB", 7, NULL, 0) == PM_ERR_STORAGE);
    env.fail_write = false;
    CHECK(vault_rev(&vault) == rev);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "RenameA") != NULL);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "RenameB") == NULL);

    /* Rename write fails after storing new key and cleanup erase fails too:
     * new key remains, so the reserved revision must stay. */
    CHECK(pm_vault_add(&vault, "RenameC", 7, "PassC123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "RenameC", 7, &ref) == PM_OK);
    env.fail_write_after_store = true;
    env.fail_erase = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "RenameD", 7, NULL, 0) == PM_ERR_STORAGE);
    env.fail_write_after_store = false;
    env.fail_erase = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "RenameC") != NULL);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "RenameD") != NULL);

    /* Verification read failure removes the new key successfully: old state
     * restored and revision rolled back. */
    CHECK(pm_vault_add(&vault, "VerifyOld", 9, "PassV123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "VerifyOld", 9, &ref) == PM_OK);
    strncpy(env.fail_read_key, "VerifyNew", sizeof(env.fail_read_key) - 1u);
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "VerifyNew", 9, NULL, 0) == PM_ERR_STORAGE);
    env.fail_read_key[0] = '\0';
    CHECK(vault_rev(&vault) == rev);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "VerifyOld") != NULL);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "VerifyNew") == NULL);

    /* Erase-old reports an error after removing old: verified new stays, revision stays. */
    CHECK(pm_vault_add(&vault, "GoneOld", 7, "PassG123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "GoneOld", 7, &ref) == PM_OK);
    strncpy(env.fail_erase_key, "GoneOld", sizeof(env.fail_erase_key) - 1u);
    env.fail_erase_removes_key = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "GoneNew", 7, NULL, 0) == PM_ERR_STORAGE);
    env.fail_erase_key[0] = '\0';
    env.fail_erase_removes_key = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "GoneOld") == NULL);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "GoneNew") != NULL);

    /* Erase-old fails leaving old present, cleanup erase new succeeds:
     * old state restored and revision rolled back. */
    CHECK(pm_vault_add(&vault, "KeepOld", 7, "PassK123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "KeepOld", 7, &ref) == PM_OK);
    strncpy(env.fail_erase_key, "KeepOld", sizeof(env.fail_erase_key) - 1u);
    env.fail_erase_removes_key = false;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "KeepNew", 7, NULL, 0) == PM_ERR_STORAGE);
    env.fail_erase_key[0] = '\0';
    CHECK(vault_rev(&vault) == rev);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "KeepOld") != NULL);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "KeepNew") == NULL);

    /* Erase-old fails leaving old and cleanup erase new fails leaving new:
     * both may remain, revision retained. */
    CHECK(pm_vault_add(&vault, "BothOld", 7, "PassB123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "BothOld", 7, &ref) == PM_OK);
    env.fail_erase = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 "BothNew", 7, NULL, 0) == PM_ERR_STORAGE);
    env.fail_erase = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "BothOld") != NULL);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "BothNew") != NULL);

    /* Same-key update write failure before storing anything keeps old bytes and
     * rolls back; failure after replacing bytes retains revision. */
    CHECK(pm_vault_add(&vault, "SameKey", 7, "PassS123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "SameKey", 7, &ref) == PM_OK);
    env.fail_write = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 NULL, 0, "SameNew1!", 9) == PM_ERR_STORAGE);
    env.fail_write = false;
    CHECK(vault_rev(&vault) == rev);
    env.fail_write_after_store = true;
    CHECK(pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                 NULL, 0, "SameNew2!", 9) == PM_ERR_STORAGE);
    env.fail_write_after_store = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "SameKey") != NULL);

    /* Delete: failed erase leaving key rolls back; failed erase that removed
     * the key or cannot probe keeps revision; add write after store keeps it. */
    CHECK(pm_vault_add(&vault, "DelKeep", 7, "PassD123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    env.fail_erase = true;
    CHECK(pm_vault_delete(&vault, "DelKeep", 7) == PM_ERR_STORAGE);
    env.fail_erase = false;
    CHECK(vault_rev(&vault) == rev);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "DelKeep") != NULL);

    CHECK(pm_vault_add(&vault, "DelGone", 7, "PassE123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    strncpy(env.fail_erase_key, "DelGone", sizeof(env.fail_erase_key) - 1u);
    env.fail_erase_removes_key = true;
    CHECK(pm_vault_delete(&vault, "DelGone", 7) == PM_ERR_STORAGE);
    env.fail_erase_key[0] = '\0';
    env.fail_erase_removes_key = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "DelGone") == NULL);

    CHECK(pm_vault_add(&vault, "DelProbe", 8, "PassP123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    env.fail_erase = true;
    env.fail_exists = true;
    CHECK(pm_vault_delete(&vault, "DelProbe", 8) == PM_ERR_STORAGE);
    env.fail_exists = false;
    env.fail_erase = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "DelProbe") != NULL);

    CHECK(pm_vault_add(&vault, "MDelKeep", 8, "PassM123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "MDelKeep", 8, &ref) == PM_OK);
    env.fail_erase = true;
    CHECK(pm_vault_manage_delete(&vault, &ref) == PM_ERR_STORAGE);
    env.fail_erase = false;
    CHECK(vault_rev(&vault) == rev);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "MDelKeep") != NULL);

    CHECK(pm_vault_add(&vault, "MDelGone", 8, "PassN123!", 9) == PM_OK);
    rev = vault_rev(&vault);
    CHECK(pm_vault_manage_lookup(&vault, "MDelGone", 8, &ref) == PM_OK);
    strncpy(env.fail_erase_key, "MDelGone", sizeof(env.fail_erase_key) - 1u);
    env.fail_erase_removes_key = true;
    CHECK(pm_vault_manage_delete(&vault, &ref) == PM_ERR_STORAGE);
    env.fail_erase_key[0] = '\0';
    env.fail_erase_removes_key = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "MDelGone") == NULL);

    rev = vault_rev(&vault);
    env.fail_write_after_store = true;
    CHECK(pm_vault_add(&vault, "AddPartial", 10, "PassX123!", 9) == PM_ERR_STORAGE);
    env.fail_write_after_store = false;
    CHECK(vault_rev(&vault) == rev + 1u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "AddPartial") != NULL);

    printf("PASS revision retention/rollback on partial rename, delete and write failures\n");
}

static void test_legacy_zero_and_overflow(void)
{
    restore_env_t src;
    pm_vault_t legacy_vault;
    env_reset(&src, 0x3001u);
    pm_vault_ops_t legacy_ops = make_legacy_vault_ops(&src);
    CHECK(pm_vault_init(&legacy_vault, &legacy_ops) == PM_OK);
    CHECK(pm_vault_setup(&legacy_vault, "LegacyPass1!", 12) == PM_OK);
    CHECK(pm_vault_add(&legacy_vault, "Old", 3, "OldPass12!", 10) == PM_OK);

    /* Copy legacy active namespace into a revision-aware environment with
     * no control state (legacy -> active A, revision 0). */
    restore_env_t env;
    env_reset(&env, 0x3002u);
    memcpy(env.slots[PM_VAULT_SLOT_A], src.slots[PM_VAULT_SLOT_A],
           sizeof(env.slots[PM_VAULT_SLOT_A]));
    env.active_slot = PM_VAULT_SLOT_A;
    pm_vault_t vault;
    pm_restore_t restore;
    init_ctx(&env, &vault, &restore);
    CHECK(vault_rev(&vault) == 0u);
    bool initialized = false;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && initialized);
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 0, NULL, 0) == PM_OK);
    uint8_t rev_bytes[8];
    size_t rev_len = 0;
    CHECK(pm_backup_read_chunk(&session, 8, rev_bytes, sizeof(rev_bytes), &rev_len) == PM_OK);
    CHECK(rev_len == 8u);
    for (size_t i = 0; i < 8u; i++) {
        CHECK(rev_bytes[i] == 0u);
    }
    pm_backup_session_clear(&session);
    CHECK(pm_vault_unlock(&vault, "LegacyPass1!", 12) == PM_OK);
    CHECK(pm_vault_add(&vault, "New", 3, "NewPass12!", 10) == PM_OK);
    CHECK(vault_rev(&vault) == 1u);

    /* UINT64_MAX cannot be incremented: fail closed without changes. */
    restore_env_t overflow;
    env_reset(&overflow, 0x3003u);
    pm_vault_t ov;
    pm_restore_t ovr;
    init_ctx(&overflow, &ov, &ovr);
    CHECK(pm_vault_setup(&ov, "OverPass1!", 10) == PM_OK);
    CHECK(pm_vault_add(&ov, "Keep", 4, "KeepPass1!", 10) == PM_OK);
    env_set_control_raw(&overflow, PM_VAULT_SLOT_A, UINT64_MAX);
    uint64_t before_rev = vault_rev(&ov);
    CHECK(before_rev == UINT64_MAX);
    CHECK(pm_vault_add(&ov, "Wrap", 4, "WrapPass1!", 10) == PM_ERR_STORAGE);
    CHECK(vault_rev(&ov) == UINT64_MAX);
    CHECK(slot_get(&overflow, PM_VAULT_SLOT_A, "Wrap") == NULL);
    CHECK(pm_vault_delete(&ov, "Keep", 4) == PM_ERR_STORAGE);
    CHECK(vault_rev(&ov) == UINT64_MAX);
    CHECK(slot_get(&overflow, PM_VAULT_SLOT_A, "Keep") != NULL);

    /* BLE admin maps overflow to INTERNAL and leaves state unchanged. */
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    uint8_t result[PM_ADMIN_RESULT_LEN];
    size_t flen = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                                   0, PM_ADMIN_MODE_MANUAL, 0, 0,
                                   "OverPass1!", NULL, "AdmWrap", "AdmPass12!");
    run_admin(&ov, frame, flen, result);
    check_admin_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    CHECK(vault_rev(&ov) == UINT64_MAX);
    CHECK(slot_get(&overflow, PM_VAULT_SLOT_A, "AdmWrap") == NULL);

    printf("PASS legacy revision 0 migration and UINT64_MAX fail-closed\n");
}

/* ------------------------------------------------------------------------- */
/* Restore protocol                                                          */
/* ------------------------------------------------------------------------- */

static void test_restore_frame_and_state_errors(void)
{
    static fake_entry_t snapshot[FAKE_MAX_ENTRIES];
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x4001u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "OldLocal1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "OldOnly", 7, "OldOnly1!", 9) == PM_OK);
    CHECK(pm_vault_add(&vault, "SiteA", 5, "OldSite1!", 9) == PM_OK);
    uint64_t current_rev = vault_rev(&vault);
    CHECK(current_rev == 3u);

    const char *names[] = { "SiteA", "SiteB" };
    const char *pws[] = { "BackupA1!", "BackupB1!" };
    backup_snapshot_t backup;
    build_backup(0x4101u, "BackupPass1!", names, pws, 2, &backup);
    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN + 8];
    uint8_t result[PM_RESTORE_RESULT_LEN];
    snapshot_slot(&env, PM_VAULT_SLOT_A, snapshot);
    const fake_entry_t *old_meta = slot_get(&env, PM_VAULT_SLOT_A, "meta");
    CHECK(old_meta != NULL);
    uint8_t old_meta_copy[PM_META_BLOB_LEN];
    memcpy(old_meta_copy, old_meta->data, PM_META_BLOB_LEN);
    const fake_entry_t *old_a = slot_get(&env, PM_VAULT_SLOT_A, "SiteA");
    CHECK(old_a != NULL);
    uint8_t old_a_copy[PM_RECORD_BLOB_MAX];
    size_t old_a_len = old_a->len;
    memcpy(old_a_copy, old_a->data, old_a_len);

    /* NULL/short/wrong opcode/version frame handling. */
    run_restore(&restore, &vault, NULL, 0, false, result);
    check_restore_result(result, 0, PM_RESTORE_STATUS_INVALID_ARG, 0);
    uint8_t one[1] = { 1 };
    run_restore(&restore, &vault, one, 1, false, result);
    check_restore_result(result, 0, PM_RESTORE_STATUS_INVALID_ARG, 0);
    uint8_t bad_op[2] = { 1, 10 };
    run_restore(&restore, &vault, bad_op, 2, false, result);
    check_restore_result(result, 10, PM_RESTORE_STATUS_INVALID_ARG, 0);

    /* Nothing active yet. */
    size_t mlen = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, mlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_NOT_ACTIVE, 0);
    size_t rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_NOT_ACTIVE, 0);
    slot_put(&env, PM_VAULT_SLOT_B, "StaleStage", (const uint8_t *)"junk", 4);
    size_t clen = make_commit(frame, current_rev + 1u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_NOT_ACTIVE, 0);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    size_t alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);

    /* BEGIN exact length/version/count/revision rules. */
    size_t blen = make_begin_short(frame, 1);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_REVISION_REQUIRED, 0);
    blen = make_begin(frame, 1, current_rev + 1u);
    frame[0] = 2;
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    const size_t bad_begin_lens[] = { 0, 1, 2, 3, 5, 11, 13, 169 };
    for (size_t i = 0; i < sizeof(bad_begin_lens) / sizeof(bad_begin_lens[0]); i++) {
        blen = make_begin(frame, 1, current_rev + 1u);
        run_restore(&restore, &vault, frame, bad_begin_lens[i], false, result);
        check_restore_result(result,
                             bad_begin_lens[i] < 2u ? 0u : PM_RESTORE_OPCODE_BEGIN,
                             PM_RESTORE_STATUS_INVALID_ARG, 0);
    }
    blen = make_begin(frame, 256, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    blen = make_begin(frame, 1, current_rev);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_REVISION_STALE, 0);
    blen = make_begin(frame, 1, current_rev - 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_REVISION_STALE, 0);
    blen = make_begin(frame, 1, UINT64_MAX);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_INTERNAL, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    /* Valid begin accepts 0 and 255 counts, resets prior staging, and busy
     * rejects without touching state. */
    blen = make_begin(frame, 0, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, true, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN,
                         PM_RESTORE_STATUS_BUSY, 0);
    CHECK(!restore.active);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    CHECK(restore.active && restore.expected_count == 0u);
    blen = make_begin(frame, 255, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    CHECK(restore.active && restore.expected_count == 255u);
    alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);
    CHECK(!restore.active);

    /* META frame validation and sequencing. */
    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    size_t meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len - 1u, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    uint8_t bad_meta[PM_META_BLOB_LEN];
    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    memcpy(bad_meta, backup.meta, sizeof(bad_meta));
    bad_meta[0] = 'X';
    meta_len = make_meta(frame, bad_meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    memcpy(bad_meta, backup.meta, sizeof(bad_meta));
    bad_meta[2] = 2u;
    meta_len = make_meta(frame, bad_meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    memcpy(bad_meta, backup.meta, sizeof(bad_meta));
    bad_meta[3] = 1u;
    meta_len = make_meta(frame, bad_meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    memcpy(bad_meta, backup.meta, sizeof(bad_meta));
    bad_meta[4] = 0xE7u; /* iterations 999 */
    bad_meta[5] = 0x03u;
    bad_meta[6] = 0x00u;
    bad_meta[7] = 0x00u;
    meta_len = make_meta(frame, bad_meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_OK, 0);
    /* Second META -> sequence error, staging remains usable. */
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_SEQUENCE, 0);
    const fake_entry_t *staged_meta = slot_get(&env, PM_VAULT_SLOT_B,
                                               PM_META_NVS_KEY);
    CHECK(staged_meta != NULL && staged_meta->len == PM_META_BLOB_LEN);
    CHECK(memcmp(staged_meta->data, backup.meta, PM_META_BLOB_LEN) == 0);

    /* RECORD sequence errors keep staging. */
    rlen = make_record(frame, 1, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_SEQUENCE, 0);
    CHECK(restore.active);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD, PM_RESTORE_STATUS_OK, 1);
    const fake_entry_t *staged_rec = slot_get(&env, PM_VAULT_SLOT_B,
                                              backup.recs[0].name);
    CHECK(staged_rec != NULL && staged_rec->len == backup.recs[0].len);
    CHECK(memcmp(staged_rec->data, backup.recs[0].blob, backup.recs[0].len) == 0);
    /* Extra slot at next_index == count -> sequence. */
    blen = make_begin(frame, 1, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_OK, 1);
    rlen = make_record(frame, 1, backup.recs[1].blob, backup.recs[1].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_SEQUENCE, 0);

    /* RECORD before META -> sequence. */
    blen = make_begin(frame, 1, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_SEQUENCE, 0);
    CHECK(restore.active && !restore.meta_received);

    /* RECORD malformed/oversize/duplicate abort staging. */
    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    /* blob_len below 41 / above 111 / mismatch / frame >116 */
    uint8_t bad_frame[PM_RESTORE_RECORD_FRAME_MAX_LEN + 8];
    memset(bad_frame, 0, sizeof(bad_frame));
    bad_frame[0] = 1;
    bad_frame[1] = PM_RESTORE_OPCODE_RECORD;
    bad_frame[4] = 40;
    run_restore(&restore, &vault, bad_frame, 45, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    memset(bad_frame, 0, sizeof(bad_frame));
    bad_frame[0] = 1;
    bad_frame[1] = PM_RESTORE_OPCODE_RECORD;
    bad_frame[4] = 112;
    run_restore(&restore, &vault, bad_frame, 117, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD, PM_RESTORE_STATUS_OK, 1);
    /* Duplicate canonical name (case-insensitive). */
    uint8_t dup_blob[PM_RECORD_BLOB_MAX];
    size_t dup_len = craft_record("sitea", 8, 0x33u, dup_blob, sizeof(dup_blob));
    rlen = make_record(frame, 1, dup_blob, dup_len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    /* Reserved "meta", bad magic/version/v2, bad name, bad ciphertext. */
    uint8_t bad_rec[PM_RECORD_BLOB_MAX];
    size_t bad_rec_len = craft_record("meta", 8, 0x44u, bad_rec, sizeof(bad_rec));
    blen = make_begin(frame, 1, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, bad_rec, bad_rec_len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);

    bad_rec_len = craft_record("GoodName", 8, 0x45u, bad_rec, sizeof(bad_rec));
    bad_rec[2] = 2u; /* legacy v2 never accepted */
    blen = make_begin(frame, 1, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, bad_rec, bad_rec_len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);

    bad_rec_len = craft_record("GoodName", 8, 0x46u, bad_rec, sizeof(bad_rec));
    bad_rec[0] = 'X';
    blen = make_begin(frame, 1, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, bad_rec, bad_rec_len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);

    /* Max record blob 111 bytes (15-char name, 64-byte ciphertext). */
    uint8_t max_blob[PM_RECORD_BLOB_MAX];
    size_t max_len = craft_record("123456789012345", 64, 0x47u,
                                  max_blob, sizeof(max_blob));
    CHECK(max_len == PM_RECORD_BLOB_MAX);
    int pbkdf2_before = env.pbkdf2_calls;
    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, max_blob, max_len);
    CHECK(rlen == PM_RESTORE_RECORD_FRAME_MAX_LEN);
    /* No decrypt/encrypt/PBKDF2 during staging commands. */
    int decrypts_before = env.decrypt_calls;
    int encrypts_before = env.encrypt_calls;
    run_restore(&restore, &vault, frame, rlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD, PM_RESTORE_STATUS_OK, 1);
    CHECK(env.decrypt_calls == decrypts_before);
    CHECK(env.encrypt_calls == encrypts_before);
    CHECK(env.pbkdf2_calls == pbkdf2_before);
    /* Clear stage with ABORT. */
    alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);

    /* COMMIT frame/status errors. */
    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    clen = make_commit_short(frame);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_REVISION_REQUIRED, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    clen = make_commit(frame, current_rev + 1u);
    run_restore(&restore, &vault, frame, clen - 1u, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);

    blen = make_begin(frame, 2, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    clen = make_commit(frame, current_rev + 1u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INCOMPLETE, 0);
    CHECK(!restore.active);

    blen = make_begin(frame, 1, current_rev + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    clen = make_commit(frame, current_rev + 3u); /* mismatch staged rev */
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);

    /* COMMIT max revision -> INTERNAL fail closed. */
    blen = make_begin(frame, 1, current_rev + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    clen = make_commit(frame, UINT64_MAX);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INTERNAL, 0);
    CHECK(!restore.active);

    /* All rejected restores so far left the old active slot byte-identical. */
    check_unchanged_slot(&env, PM_VAULT_SLOT_A, snapshot);

    /* COMMIT stale recheck after a concurrent vault mutation. */
    blen = make_begin(frame, 1, current_rev + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    CHECK(pm_vault_add(&vault, "Concurrent", 10, "ConcurPw1!", 10) == PM_OK);
    clen = make_commit(frame, current_rev + 1u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_REVISION_STALE, 0);
    CHECK(!restore.active);
    CHECK(vault_rev(&vault) == current_rev + 1u);

    /* COMMIT invalid staged bytes -> INVALID_ARG, old unchanged, cleared. */
    uint64_t rev_before_tamper = vault_rev(&vault);
    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    fake_entry_t *tampered = slot_find(&env, PM_VAULT_SLOT_B,
                                       backup.recs[0].name, false);
    CHECK(tampered != NULL);
    tampered->data[2] = 2u; /* legacy v2 staged blob must fail validation */
    clen = make_commit(frame, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active);
    CHECK(vault_rev(&vault) == rev_before_tamper);

    /* COMMIT control write failure -> old active/revision unchanged. */
    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    env.fail_control_write = true;
    clen = make_commit(frame, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INTERNAL, 0);
    env.fail_control_write = false;
    CHECK(!restore.active);
    CHECK(vault_rev(&vault) == rev_before_tamper);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, rlen, false, result);
    env.fail_control_full = 1;
    clen = make_commit(frame, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_FULL, 0);
    CHECK(!restore.active);
    CHECK(vault_rev(&vault) == rev_before_tamper);

    /* ABORT always clears staging and inactive data. */
    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) >= 1u);
    alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen - 1u, false, result);
    check_restore_result(result, 0, PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    /* Reset (disconnect/init) clears staging and inactive namespace. */
    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    pm_restore_reset(&restore);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_NOT_ACTIVE, 0);

    /* Wrong version clears an active staging session fail-closed. */
    blen = make_begin(frame, 1, rev_before_tamper + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    meta_len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, meta_len, false, result);
    uint8_t bad_version[PM_RESTORE_META_FRAME_LEN];
    memcpy(bad_version, frame, meta_len);
    bad_version[0] = 9u;
    run_restore(&restore, &vault, bad_version, meta_len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_INVALID_ARG, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    /* Old vault bytes and revision untouched by all rejected operations. */
    CHECK(vault_rev(&vault) == rev_before_tamper);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "meta") != NULL);
    CHECK(memcmp(slot_get(&env, PM_VAULT_SLOT_A, "meta")->data,
                 old_meta_copy, PM_META_BLOB_LEN) == 0);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "SiteA") != NULL);
    CHECK(memcmp(slot_get(&env, PM_VAULT_SLOT_A, "SiteA")->data,
                 old_a_copy, old_a_len) == 0);

    printf("PASS restore frame/length/version/count/staging/status errors\n");
}

static void test_restore_staging_failures_and_tamper(void)
{
    static fake_entry_t snapshot[FAKE_MAX_ENTRIES];
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x4601u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "OldLocal1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "OldSite", 7, "OldSite1!", 9) == PM_OK);
    uint64_t old_rev = vault_rev(&vault);
    snapshot_slot(&env, PM_VAULT_SLOT_A, snapshot);

    const char *names[] = { "SiteA", "SiteB" };
    const char *pws[] = { "BackupA1!", "BackupB1!" };
    backup_snapshot_t backup;
    build_backup(0x4701u, "BackupPass1!", names, pws, 2, &backup);

    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN];
    uint8_t result[PM_RESTORE_RESULT_LEN];

    /* FULL from staged META write clears staging and preserves old vault/rev. */
    size_t blen = make_begin(frame, 2, old_rev + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    size_t mlen = make_meta(frame, backup.meta);
    env.fail_full = true;
    run_restore(&restore, &vault, frame, mlen, false, result);
    env.fail_full = false;
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_FULL, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(vault_rev(&vault) == old_rev);
    check_unchanged_slot(&env, PM_VAULT_SLOT_A, snapshot);

    /* FULL from staged RECORD write clears staging and preserves old vault/rev. */
    blen = make_begin(frame, 2, old_rev + 2u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    mlen = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, mlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_OK, 0);
    size_t rlen = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    env.fail_full = true;
    run_restore(&restore, &vault, frame, rlen, false, result);
    env.fail_full = false;
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD, PM_RESTORE_STATUS_FULL, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(vault_rev(&vault) == old_rev);
    check_unchanged_slot(&env, PM_VAULT_SLOT_A, snapshot);

    /* Commit-time stage validation read/iterate failures -> INTERNAL. */
    stage_backup(&restore, &vault, &backup, old_rev + 2u);
    size_t clen = make_commit(frame, old_rev + 2u);
    env.fail_read = true;
    run_restore(&restore, &vault, frame, clen, false, result);
    env.fail_read = false;
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT, PM_RESTORE_STATUS_INTERNAL, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(vault_rev(&vault) == old_rev);
    check_unchanged_slot(&env, PM_VAULT_SLOT_A, snapshot);

    stage_backup(&restore, &vault, &backup, old_rev + 2u);
    clen = make_commit(frame, old_rev + 2u);
    env.fail_iterate = true;
    run_restore(&restore, &vault, frame, clen, false, result);
    env.fail_iterate = false;
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT, PM_RESTORE_STATUS_INTERNAL, 0);
    CHECK(!restore.active && slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(vault_rev(&vault) == old_rev);
    check_unchanged_slot(&env, PM_VAULT_SLOT_A, snapshot);

    /* Commit-time tampering of the staged namespace -> INVALID_ARG, old active
     * untouched, staging cleared. */
    enum {
        TAMPER_NO_META,
        TAMPER_NO_RECORD,
        TAMPER_EXTRA_KEY,
        TAMPER_KEY_NAME_MISMATCH,
        TAMPER_CANONICAL_DUP,
        TAMPER_MALFORMED_RECORD,
        TAMPER_OVERSIZED_RECORD,
        TAMPER_MALFORMED_META,
        TAMPER_OVERSIZED_META,
        TAMPER_CASE_COUNT
    };
    for (int tc = 0; tc < TAMPER_CASE_COUNT; tc++) {
        stage_backup(&restore, &vault, &backup, old_rev + 2u);
        switch (tc) {
        case TAMPER_NO_META:
            slot_remove(&env, PM_VAULT_SLOT_B, "meta");
            break;
        case TAMPER_NO_RECORD:
            slot_remove(&env, PM_VAULT_SLOT_B, backup.recs[0].name);
            break;
        case TAMPER_EXTRA_KEY: {
            const uint8_t junk[4] = { 'j', 'u', 'n', 'k' };
            slot_put(&env, PM_VAULT_SLOT_B, "Extra", junk, sizeof(junk));
            break;
        }
        case TAMPER_KEY_NAME_MISMATCH: {
            uint8_t wrong[PM_RECORD_BLOB_MAX];
            size_t wrong_len = craft_record("OtherName", 8, 0x55u,
                                            wrong, sizeof(wrong));
            slot_put(&env, PM_VAULT_SLOT_B, backup.recs[0].name,
                     wrong, wrong_len);
            break;
        }
        case TAMPER_CANONICAL_DUP: {
            uint8_t dup[PM_RECORD_BLOB_MAX];
            size_t dup_len = craft_record("sitea", 8, 0x56u,
                                          dup, sizeof(dup));
            slot_remove(&env, PM_VAULT_SLOT_B, backup.recs[1].name);
            slot_put(&env, PM_VAULT_SLOT_B, "sitea", dup, dup_len);
            memcpy(restore.staged_names[1], "sitea", 6);
            break;
        }
        case TAMPER_MALFORMED_RECORD: {
            uint8_t bad[10];
            memcpy(bad, backup.recs[0].blob, sizeof(bad));
            slot_put(&env, PM_VAULT_SLOT_B, backup.recs[0].name,
                     bad, sizeof(bad));
            break;
        }
        case TAMPER_OVERSIZED_RECORD: {
            uint8_t big[PM_RECORD_BLOB_MAX + 1u];
            memcpy(big, backup.recs[0].blob, backup.recs[0].len);
            big[PM_RECORD_BLOB_MAX] = 0u;
            slot_put(&env, PM_VAULT_SLOT_B, backup.recs[0].name,
                     big, sizeof(big));
            break;
        }
        case TAMPER_MALFORMED_META: {
            uint8_t bad_meta[PM_META_BLOB_LEN];
            memcpy(bad_meta, backup.meta, sizeof(bad_meta));
            bad_meta[0] = 'X';
            slot_put(&env, PM_VAULT_SLOT_B, "meta", bad_meta, sizeof(bad_meta));
            break;
        }
        case TAMPER_OVERSIZED_META: {
            uint8_t big_meta[PM_META_BLOB_LEN + 1u];
            memcpy(big_meta, backup.meta, PM_META_BLOB_LEN);
            big_meta[PM_META_BLOB_LEN] = 0u;
            slot_put(&env, PM_VAULT_SLOT_B, "meta", big_meta, sizeof(big_meta));
            break;
        }
        default:
            break;
        }
        clen = make_commit(frame, old_rev + 2u);
        run_restore(&restore, &vault, frame, clen, false, result);
        check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                             PM_RESTORE_STATUS_INVALID_ARG, 0);
        CHECK(!restore.active);
        CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
        CHECK(vault_rev(&vault) == old_rev);
        check_unchanged_slot(&env, PM_VAULT_SLOT_A, snapshot);
    }

    printf("PASS restore staging FULL/read/iterate failures and commit tamper rejection\n");
}

static void test_restore_commit_success(void)
{
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x5001u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "OldLocal1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "SiteA", 5, "OldSite1!", 9) == PM_OK);
    CHECK(pm_vault_add(&vault, "OldOnly", 7, "OldOnly1!", 9) == PM_OK);
    uint64_t old_rev = vault_rev(&vault);
    CHECK(old_rev == 3u);

    /* Trigger shared lock and confirm commit success resets it. */
    for (int i = 0; i < 5; i++) {
        CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    }
    CHECK(vault.lockout.consecutive_failures == 5u);
    CHECK(vault.lockout.locked);
    CHECK(pm_vault_lockout_remaining_s(&vault) > 0u);
    int decrypt_before = env.decrypt_calls;
    int encrypt_before = env.encrypt_calls;

    const char *names[] = { "SiteA", "SiteB" };
    const char *pws[] = { "BackupA1!", "BackupB1!" };
    backup_snapshot_t backup;
    build_backup(0x5101u, "BackupPass1!", names, pws, 2, &backup);

    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN];
    uint8_t result[PM_RESTORE_RESULT_LEN];
    uint64_t requested = old_rev + 6u; /* 9 */
    stage_backup(&restore, &vault, &backup, requested);

    /* Staged inactive namespace has raw meta/record blobs byte-identical. */
    const fake_entry_t *staged_meta = slot_get(&env, PM_VAULT_SLOT_B,
                                               PM_META_NVS_KEY);
    CHECK(staged_meta && staged_meta->len == PM_META_BLOB_LEN &&
          memcmp(staged_meta->data, backup.meta, PM_META_BLOB_LEN) == 0);
    for (size_t i = 0; i < backup.count; i++) {
        const fake_entry_t *rec = slot_get(&env, PM_VAULT_SLOT_B,
                                           backup.recs[i].name);
        CHECK(rec && rec->len == backup.recs[i].len &&
              memcmp(rec->data, backup.recs[i].blob, rec->len) == 0);
    }
    CHECK(env.decrypt_calls == decrypt_before);
    CHECK(env.encrypt_calls == encrypt_before);
    int pbkdf2_before = env.pbkdf2_calls;

    size_t clen = make_commit(frame, requested);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_OK, (uint16_t)backup.count);
    CHECK(env.pbkdf2_calls == pbkdf2_before);
    CHECK(!restore.active);

    /* New active slot, revision, locked vault, reset lockout. */
    CHECK(env.active_slot == PM_VAULT_SLOT_B);
    pm_vault_control_t ctrl;
    CHECK(env_control_decode(&env, &ctrl));
    CHECK(ctrl.present && ctrl.active_slot == PM_VAULT_SLOT_B &&
          ctrl.revision == requested);
    CHECK(vault_rev(&vault) == requested);
    CHECK(!pm_vault_is_unlocked(&vault));
    CHECK(vault.lockout.consecutive_failures == 0u);
    CHECK(!vault.lockout.locked);
    CHECK(pm_vault_lockout_remaining_s(&vault) == 0u);
    /* Old active namespace cleaned, new active has meta + records only. */
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 3u);

    /* Old vault disappears; new raw blobs are byte-exact. */
    bool exists = true;
    CHECK(pm_vault_exists(&vault, "OldOnly", 7, &exists) == PM_OK && !exists);
    uint8_t raw_meta[PM_META_BLOB_LEN];
    size_t raw_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, raw_meta, sizeof(raw_meta), &raw_len) == PM_OK);
    CHECK(raw_len == PM_META_BLOB_LEN &&
          memcmp(raw_meta, backup.meta, PM_META_BLOB_LEN) == 0);
    for (size_t i = 0; i < backup.count; i++) {
        uint8_t raw_rec[PM_RECORD_BLOB_MAX];
        size_t rec_len = 0;
        CHECK(pm_vault_read_raw_record(&vault, backup.recs[i].name,
                                       backup.recs[i].name_len,
                                       raw_rec, sizeof(raw_rec), &rec_len) == PM_OK);
        CHECK(rec_len == backup.recs[i].len &&
              memcmp(raw_rec, backup.recs[i].blob, rec_len) == 0);
    }
    pm_entry_t entries[8];
    size_t listed = 0;
    CHECK(pm_vault_list(&vault, entries, 8, &listed) == PM_OK);
    CHECK(listed == backup.count);
    for (size_t i = 0; i < listed; i++) {
        CHECK(entries[i].name_len == backup.recs[i].name_len &&
              memcmp(entries[i].name, backup.recs[i].name,
                     entries[i].name_len) == 0);
    }

    /* Backup kind 0/1/2/3 reflect new vault. */
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    uint8_t chunk[PM_META_BLOB_LEN];
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_META, 0, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, sizeof(chunk), chunk, sizeof(chunk), &raw_len) == PM_OK);
    CHECK(raw_len == PM_META_BLOB_LEN &&
          memcmp(chunk, backup.meta, PM_META_BLOB_LEN) == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_NAME_LIST, 0, NULL, 0) == PM_OK);
    uint8_t list_buf[64];
    size_t list_len = 0;
    CHECK(pm_backup_read_chunk(&session, sizeof(list_buf), list_buf, sizeof(list_buf), &list_len) == PM_OK);
    /* Sorted canonical: SiteA, SiteB */
    const char expected_list[] = "\x05SiteA\x05SiteB";
    CHECK(list_len == sizeof(expected_list) - 1u &&
          memcmp(list_buf, expected_list, list_len) == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_RECORD, 0,
                           "SiteB", 5) == PM_OK);
    uint8_t rec_buf[PM_RECORD_BLOB_MAX];
    size_t rec_len = 0;
    CHECK(pm_backup_read_chunk(&session, sizeof(rec_buf), rec_buf, sizeof(rec_buf), &rec_len) == PM_OK);
    CHECK(rec_len == backup.recs[1].len &&
          memcmp(rec_buf, backup.recs[1].blob, rec_len) == 0);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 0, NULL, 0) == PM_OK);
    uint8_t rev_bytes[8];
    size_t rev_len = 0;
    CHECK(pm_backup_read_chunk(&session, 4, rev_bytes, sizeof(rev_bytes), &rev_len) == PM_OK);
    CHECK(rev_len == 4u);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 4, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 8, rev_bytes + 4, 4, &rev_len) == PM_OK);
    CHECK(rev_len == 4u);
    uint64_t decoded_rev = 0;
    for (size_t i = 0; i < 8u; i++) {
        decoded_rev |= ((uint64_t)rev_bytes[i]) << (i * 8u);
    }
    CHECK(decoded_rev == requested);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 8, NULL, 0) == PM_OK);
    CHECK(pm_backup_read_chunk(&session, 8, rev_bytes, sizeof(rev_bytes), &rev_len) == PM_OK);
    CHECK(rev_len == 0u);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 9, NULL, 0) ==
          PM_ERR_INVALID_ARG);
    pm_backup_session_clear(&session);
    CHECK(vault_rev(&vault) == requested);

    /* Old local password fails; backup local password unlocks and decrypts. */
    CHECK(pm_vault_unlock(&vault, "OldLocal1!", 10) == PM_ERR_AUTH);
    CHECK(vault_rev(&vault) == requested);
    CHECK(pm_vault_unlock(&vault, "BackupPass1!", 12) == PM_OK);
    char pw[PM_PASSWORD_MAX_LEN + 1];
    size_t pw_len = 0;
    CHECK(pm_vault_decrypt(&vault, "SiteA", 5, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(pw_len == strlen("BackupA1!") && strcmp(pw, "BackupA1!") == 0);
    CHECK(pm_vault_decrypt(&vault, "SiteB", 5, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(pw_len == strlen("BackupB1!") && strcmp(pw, "BackupB1!") == 0);
    CHECK(pm_vault_decrypt(&vault, "OldOnly", 7, pw, sizeof(pw), &pw_len) ==
          PM_ERR_NOT_FOUND);
    CHECK(vault_rev(&vault) == requested);

    /* Mutation after restore bumps from requested; equal/lower restore stale. */
    CHECK(pm_vault_add(&vault, "Post", 4, "PostPass1!", 10) == PM_OK);
    CHECK(vault_rev(&vault) == requested + 1u);
    pm_vault_lock(&vault);
    CHECK(vault_rev(&vault) == requested + 1u);

    printf("PASS restore commit success: byte-exact replace, revision, lock/lockout, backup kinds, decrypt\n");
}

static void test_restore_zero_and_255(void)
{
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x6001u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "OldLocal1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "Old", 3, "OldPass1!", 9) == PM_OK);

    restore_env_t backup_env;
    pm_vault_t backup_vault;
    backup_snapshot_t backup;
    env_reset(&backup_env, 0x6101u);
    pm_vault_ops_t bops = make_vault_ops(&backup_env);
    CHECK(pm_vault_init(&backup_vault, &bops) == PM_OK);
    CHECK(pm_vault_setup(&backup_vault, "BackupPass1!", 12) == PM_OK);
    CHECK(pm_vault_read_raw_meta(&backup_vault, backup.meta,
                                 sizeof(backup.meta), &backup.meta_len) == PM_OK);

    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN];
    uint8_t result[PM_RESTORE_RESULT_LEN];
    /* Target old bucket count 2 max, then replace with 255 records. */
    size_t blen = make_begin(frame, 255, 20u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    size_t mlen = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, mlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_OK, 0);
    uint8_t rec_blob[PM_RECORD_BLOB_MAX];
    for (uint16_t i = 0; i < 255; i++) {
        char name[PM_NAME_MAX_LEN + 1];
        snprintf(name, sizeof(name), "n%03u", (unsigned)i);
        size_t rl = craft_record(name, 8, (uint8_t)(i & 0xFFu),
                                 rec_blob, sizeof(rec_blob));
        size_t fl = make_record(frame, i, rec_blob, rl);
        run_restore(&restore, &vault, frame, fl, false, result);
        check_restore_result(result, PM_RESTORE_OPCODE_RECORD,
                             PM_RESTORE_STATUS_OK, (uint16_t)(i + 1u));
    }
    size_t clen = make_commit(frame, 20u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_OK, 255u);
    CHECK(vault_rev(&vault) == 20u);
    size_t count = 0;
    CHECK(pm_vault_count(&vault, &count) == PM_OK && count == 255u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 256u);

    /* Count 0 full replace leaves an initialized empty vault. */
    blen = make_begin(frame, 0, 21u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    mlen = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, mlen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_OK, 0);
    clen = make_commit(frame, 21u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT, PM_RESTORE_STATUS_OK, 0);
    CHECK(vault_rev(&vault) == 21u);
    CHECK(pm_vault_count(&vault, &count) == PM_OK && count == 0u);
    bool initialized = false;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && initialized);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 1u);

    printf("PASS restore count 255 full replace and count 0 empty vault\n");
}

static void test_restore_power_loss_abort_factory(void)
{
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x7001u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "OldLocal1!", 10) == PM_OK);
    CHECK(pm_vault_add(&vault, "OldSite", 7, "OldSite1!", 9) == PM_OK);
    uint64_t old_rev = vault_rev(&vault);
    CHECK(old_rev == 2u);

    const char *names[] = { "NewSite" };
    const char *pws[] = { "NewSite1!" };
    backup_snapshot_t backup;
    build_backup(0x7101u, "BackupPass1!", names, pws, 1, &backup);
    uint8_t old_meta[PM_META_BLOB_LEN];
    size_t old_meta_len = 0;
    CHECK(pm_vault_read_raw_meta(&vault, old_meta, sizeof(old_meta),
                                 &old_meta_len) == PM_OK);
    uint8_t old_rec[PM_RECORD_BLOB_MAX];
    size_t old_rec_len = 0;
    CHECK(pm_vault_read_raw_record(&vault, "OldSite", 7,
                                   old_rec, sizeof(old_rec), &old_rec_len) == PM_OK);

    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN];
    uint8_t result[PM_RESTORE_RESULT_LEN];
    uint64_t requested = 10u;

    /* Power loss / control write failure before the control blob changes. */
    stage_backup(&restore, &vault, &backup, requested);
    env.fail_control_write = true;
    size_t clen = make_commit(frame, requested);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_INTERNAL, 0);
    env.fail_control_write = false;
    CHECK(vault_rev(&vault) == old_rev);
    CHECK(env.active_slot == PM_VAULT_SLOT_A);
    CHECK(pm_vault_read_raw_meta(&vault, old_meta, sizeof(old_meta),
                                 &old_meta_len) == PM_OK);
    CHECK(pm_vault_read_raw_record(&vault, "OldSite", 7, old_rec,
                                   sizeof(old_rec), &old_rec_len) == PM_OK);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    /* Simulated reboot before any control write keeps old active/revision. */
    pm_vault_t rebooted;
    pm_restore_t rebooted_restore;
    reboot_ctx(&env, &rebooted, &rebooted_restore);
    CHECK(vault_rev(&rebooted) == old_rev);
    CHECK(pm_vault_unlock(&rebooted, "OldLocal1!", 10) == PM_OK);
    bool old_exists = false;
    CHECK(pm_vault_exists(&rebooted, "OldSite", 7, &old_exists) == PM_OK && old_exists);
    vault = rebooted;
    restore = rebooted_restore;

    /* Cleanup failure after control write: new active wins; old data remains
     * in the inactive namespace but is invisible and retried on next begin. */
    stage_backup(&restore, &vault, &backup, requested);
    env.fail_clear_remaining[PM_VAULT_SLOT_A] = 1;
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_OK, 1);
    CHECK(env.active_slot == PM_VAULT_SLOT_B);
    CHECK(vault_rev(&vault) == requested);
    size_t count = 0;
    CHECK(pm_vault_count(&vault, &count) == PM_OK && count == 1u);
    bool exists = true;
    CHECK(pm_vault_exists(&vault, "OldSite", 7, &exists) == PM_OK && !exists);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) > 0u); /* cleanup failed */
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 2u);
    /* Next BEGIN clears the stale inactive namespace, then abort. */
    size_t blen = make_begin(frame, 1, requested + 1u);
    run_restore(&restore, &vault, frame, blen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 2u);
    size_t alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);

    /* Power loss after control write before cleanup: reboot reads new active
     * and boot cleanup erases old inactive namespace. */
    stage_backup(&restore, &vault, &backup, requested + 1u);
    env.fail_clear_remaining[PM_VAULT_SLOT_B] = 1; /* old active is B now */
    clen = make_commit(frame, requested + 1u);
    run_restore(&restore, &vault, frame, clen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT,
                         PM_RESTORE_STATUS_OK, 1);
    CHECK(env.active_slot == PM_VAULT_SLOT_A);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) > 0u); /* old B not cleaned */
    reboot_ctx(&env, &rebooted, &rebooted_restore);
    CHECK(env.active_slot == PM_VAULT_SLOT_A);
    CHECK(vault_rev(&rebooted) == requested + 1u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(pm_vault_count(&rebooted, &count) == PM_OK && count == 1u);
    vault = rebooted;
    restore = rebooted_restore;

    /* ABORT clears staging and leaves old/current active untouched. */
    uint64_t active_rev = vault_rev(&vault);
    stage_backup(&restore, &vault, &backup, active_rev + 5u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 2u);
    alen = make_abort(frame);
    run_restore(&restore, &vault, frame, alen, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);
    CHECK(!restore.active);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(vault_rev(&vault) == active_rev);
    CHECK(pm_vault_count(&vault, &count) == PM_OK && count == 1u);

    /* Factory reset erases both vault namespaces and control state, even
     * when the control blob itself is corrupt. */
    slot_put(&env, PM_VAULT_SLOT_B, "Junk", (const uint8_t *)"junk", 4);
    env.control_blob[0] = 0xEEu;
    CHECK(pm_restore_factory_reset(&restore) == PM_OK);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(!env.control_present);
    CHECK(env.active_slot == PM_VAULT_SLOT_A);
    bool initialized = true;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && !initialized);
    CHECK(pm_vault_get_revision(&vault, &active_rev) == PM_OK && active_rev == 0u);

    /* Factory reset failure reports storage error but attempts all stores. */
    CHECK(pm_restore_factory_reset(&restore) == PM_OK);
    env.fail_control_clear = true;
    slot_put(&env, PM_VAULT_SLOT_A, "Keep", (const uint8_t *)"x", 1);
    CHECK(pm_restore_factory_reset(&restore) == PM_ERR_STORAGE);
    env.fail_control_clear = false;
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);

    printf("PASS restore power-loss before/after control write, cleanup retry, abort and factory reset\n");
}

static void test_factory_reset_active_slot_b(void)
{
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x7501u);
    init_ctx(&env, &vault, &restore);
    const uint8_t junk[4] = { 'j', 'u', 'n', 'k' };

    /* Active slot B success clears both namespaces and control state. */
    env_set_control_raw(&env, PM_VAULT_SLOT_B, 42u);
    slot_put(&env, PM_VAULT_SLOT_A, "StaleA", junk, sizeof(junk));
    slot_put(&env, PM_VAULT_SLOT_B, "ActiveB", junk, sizeof(junk));
    CHECK(vault_rev(&vault) == 42u);
    CHECK(pm_restore_factory_reset(&restore) == PM_OK);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(!env.control_present);
    CHECK(env.active_slot == PM_VAULT_SLOT_A);
    CHECK(vault_rev(&vault) == 0u);

    /* Active slot B partial failure: control clear fails while namespaces
     * clear; persisted control still consistently names slot B/revision 55. */
    env_set_control_raw(&env, PM_VAULT_SLOT_B, 55u);
    slot_put(&env, PM_VAULT_SLOT_A, "StaleA", junk, sizeof(junk));
    slot_put(&env, PM_VAULT_SLOT_B, "ActiveB", junk, sizeof(junk));
    env.fail_control_clear = true;
    CHECK(pm_restore_factory_reset(&restore) == PM_ERR_STORAGE);
    env.fail_control_clear = false;
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_A) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);
    CHECK(env.control_present);
    CHECK(env.active_slot == PM_VAULT_SLOT_B);
    CHECK(vault_rev(&vault) == 55u);

    /* Active slot B namespace-clear failure after control clears leaves the
     * persisted context at slot A/revision 0; stale slot B is inactive and a
     * later reset clears it. */
    env_set_control_raw(&env, PM_VAULT_SLOT_B, 60u);
    slot_put(&env, PM_VAULT_SLOT_B, "StaleB", junk, sizeof(junk));
    env.fail_clear_remaining[PM_VAULT_SLOT_B] = 1;
    CHECK(pm_restore_factory_reset(&restore) == PM_ERR_STORAGE);
    env.fail_clear_remaining[PM_VAULT_SLOT_B] = 0;
    CHECK(!env.control_present);
    CHECK(env.active_slot == PM_VAULT_SLOT_A);
    CHECK(vault_rev(&vault) == 0u);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 1u);
    pm_restore_reset(&restore);
    CHECK(slot_present_count(&env, PM_VAULT_SLOT_B) == 0u);

    printf("PASS factory reset active slot B success/partial-failure consistency\n");
}

static void test_revision_admin_mutations(void)
{
    restore_env_t env;
    pm_vault_t vault;
    env_reset(&env, 0x8001u);
    pm_vault_ops_t ops = make_vault_ops(&env);
    CHECK(pm_vault_init(&vault, &ops) == PM_OK);
    uint8_t frame[PM_ADMIN_FRAME_MAX_LEN];
    uint8_t result[PM_ADMIN_RESULT_LEN];
    const char *local = "MasterPass1!";

    size_t len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_SETUP,
                                  0, 0, 0, 0, local, NULL, NULL, NULL);
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_SETUP, PM_ADMIN_STATUS_OK);
    CHECK(vault_rev(&vault) == 1u);

    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                           0, PM_ADMIN_MODE_MANUAL, 0, 0,
                           local, NULL, "AdmOne", "AdmPass12!");
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(vault_rev(&vault) == 2u);

    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                           PM_ADMIN_FLAG_REPLACE_PASSWORD, PM_ADMIN_MODE_MANUAL,
                           0, 0, local, "AdmOne", NULL, "AdmPass34!");
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    CHECK(vault_rev(&vault) == 3u);

    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_UPDATE,
                           PM_ADMIN_FLAG_CHANGE_NAME, 0, 0, 0,
                           local, "AdmOne", "AdmTwo", NULL);
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_UPDATE, PM_ADMIN_STATUS_OK);
    CHECK(vault_rev(&vault) == 4u);

    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                           0, 0, 0, 0, local, "AdmTwo", NULL, NULL);
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_OK);
    CHECK(vault_rev(&vault) == 5u);

    /* Failed validation/auth/not-found/duplicate/write leave revision alone. */
    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                           0, PM_ADMIN_MODE_MANUAL, 0, 0,
                           "WrongPass1!", NULL, "AdmBad", "AdmPass12!");
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_BAD_AUTH);
    CHECK(vault_rev(&vault) == 5u);

    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_DELETE,
                           0, 0, 0, 0, local, "Missing", NULL, NULL);
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_DELETE, PM_ADMIN_STATUS_NOT_FOUND);
    CHECK(vault_rev(&vault) == 5u);

    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                           0, PM_ADMIN_MODE_MANUAL, 0, 0,
                           local, NULL, "AdmOne", "AdmPass12!");
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_OK);
    CHECK(vault_rev(&vault) == 6u);
    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                           0, PM_ADMIN_MODE_MANUAL, 0, 0,
                           local, NULL, "admoNE", "AdmPass12!");
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_DUPLICATE_NAME);
    CHECK(vault_rev(&vault) == 6u);

    env.fail_write = true;
    len = make_admin_frame(frame, sizeof(frame), PM_ADMIN_OPCODE_ADD,
                           0, PM_ADMIN_MODE_MANUAL, 0, 0,
                           local, NULL, "FailAdm", "AdmPass12!");
    run_admin(&vault, frame, len, result);
    check_admin_result(result, PM_ADMIN_OPCODE_ADD, PM_ADMIN_STATUS_INTERNAL);
    env.fail_write = false;
    CHECK(vault_rev(&vault) == 6u);
    CHECK(slot_get(&env, PM_VAULT_SLOT_A, "FailAdm") == NULL);

    /* Backup export/read never bumps revision. */
    pm_backup_session_t session;
    pm_backup_session_init(&session);
    CHECK(pm_backup_select(&vault, &session, PM_BACKUP_KIND_REVISION, 0, NULL, 0) == PM_OK);
    uint8_t buf[PM_META_BLOB_LEN];
    size_t len_out = 0;
    CHECK(pm_backup_read_chunk(&session, sizeof(buf), buf, sizeof(buf), &len_out) == PM_OK);
    pm_backup_session_clear(&session);
    CHECK(vault_rev(&vault) == 6u);

    printf("PASS BLE admin setup/add/update/delete revision increments and failed-op preservation\n");
}

static void test_restore_result_encoding_edges(void)
{
    /* Every status/opcode result layout is exercised across the tests above;
     * this spot-checks value encoding on OK for each restore opcode. */
    restore_env_t env;
    pm_vault_t vault;
    pm_restore_t restore;
    env_reset(&env, 0x9001u);
    init_ctx(&env, &vault, &restore);
    CHECK(pm_vault_setup(&vault, "OldLocal1!", 10) == PM_OK);

    restore_env_t benv;
    pm_vault_t bvault;
    backup_snapshot_t backup;
    env_reset(&benv, 0x9101u);
    pm_vault_ops_t bops = make_vault_ops(&benv);
    CHECK(pm_vault_init(&bvault, &bops) == PM_OK);
    CHECK(pm_vault_setup(&bvault, "BackupPass1!", 12) == PM_OK);
    CHECK(pm_vault_add(&bvault, "R1", 2, "BackupR1!", 9) == PM_OK);
    CHECK(pm_vault_read_raw_meta(&bvault, backup.meta, sizeof(backup.meta),
                                 &backup.meta_len) == PM_OK);
    backup.count = 1;
    backup.recs[0].name_len = 2;
    memcpy(backup.recs[0].name, "R1", 3);
    CHECK(pm_vault_read_raw_record(&bvault, "R1", 2,
                                   backup.recs[0].blob,
                                   sizeof(backup.recs[0].blob),
                                   &backup.recs[0].len) == PM_OK);

    uint8_t frame[PM_RESTORE_FRAME_MAX_LEN];
    uint8_t result[PM_RESTORE_RESULT_LEN];
    size_t len = make_begin(frame, 1, 5u);
    run_restore(&restore, &vault, frame, len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_BEGIN, PM_RESTORE_STATUS_OK, 0);
    len = make_meta(frame, backup.meta);
    run_restore(&restore, &vault, frame, len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META, PM_RESTORE_STATUS_OK, 0);
    len = make_record(frame, 0, backup.recs[0].blob, backup.recs[0].len);
    run_restore(&restore, &vault, frame, len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_RECORD, PM_RESTORE_STATUS_OK, 1);
    len = make_commit(frame, 5u);
    run_restore(&restore, &vault, frame, len, false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_COMMIT, PM_RESTORE_STATUS_OK, 1);
    uint8_t abort_frame[PM_RESTORE_ABORT_FRAME_LEN];
    len = make_abort(abort_frame);
    run_restore(&restore, &vault, abort_frame, len, true, result);
    check_restore_result(result, PM_RESTORE_OPCODE_ABORT, PM_RESTORE_STATUS_OK, 0);

    /* Error result value bytes are always zero, including inactive errors. */
    memset(result, 0xAA, sizeof(result));
    pm_restore_execute(&restore, &vault, frame, make_meta(frame, backup.meta),
                       false, result);
    check_restore_result(result, PM_RESTORE_OPCODE_META,
                         PM_RESTORE_STATUS_NOT_ACTIVE, 0);

    printf("PASS restore result encoding for every opcode/status path\n");
}

int main(void)
{
    test_control_codec_and_revision();
    test_revision_mutations_and_failures();
    test_revision_partial_rename_delete();
    test_legacy_zero_and_overflow();
    test_restore_frame_and_state_errors();
    test_restore_staging_failures_and_tamper();
    test_restore_commit_success();
    test_restore_zero_and_255();
    test_restore_power_loss_abort_factory();
    test_factory_reset_active_slot_b();
    test_revision_admin_mutations();
    test_restore_result_encoding_edges();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password restore/revision tests passed\n");
    return 0;
}
