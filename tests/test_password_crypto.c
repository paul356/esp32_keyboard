/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host round-trip test for the real mbedTLS crypto callbacks and the vault
 * core wired to them (PBKDF2-HMAC-SHA256 + AES-256-GCM).
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

#include "password_policy.h"
#include "password_vault.h"
#include "password_crypto.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* ------------------------------------------------------------------------- */
/* In-memory KV, deterministic RNG and clock                                 */
/* ------------------------------------------------------------------------- */

#define KV_MAX_ENTRIES 128
#define KV_DATA_MAX    256
#define KV_KEY_MAX     16

typedef struct {
    char key[KV_KEY_MAX];
    uint8_t data[KV_DATA_MAX];
    size_t len;
    bool present;
} kv_entry_t;

typedef struct {
    kv_entry_t entries[KV_MAX_ENTRIES];
    uint32_t rng_state;
    uint64_t now_ms;
    int iterate_calls;
    bool fail_iterate;
} crypto_env_t;

static uint32_t rng_next(crypto_env_t *env)
{
    uint32_t x = env->rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    env->rng_state = x;
    return x;
}

static void test_random(void *ctx, uint8_t *buf, size_t len)
{
    crypto_env_t *env = (crypto_env_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(rng_next(env) & 0xFFu);
    }
}

static uint64_t test_now_ms(void *ctx)
{
    return ((crypto_env_t *)ctx)->now_ms;
}

static kv_entry_t *kv_find(crypto_env_t *env, const char *key, bool create)
{
    kv_entry_t *free_slot = NULL;
    for (size_t i = 0; i < KV_MAX_ENTRIES; i++) {
        kv_entry_t *entry = &env->entries[i];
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

static int test_kv_read(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    crypto_env_t *env = (crypto_env_t *)ctx;
    kv_entry_t *entry = kv_find(env, key, false);
    if (!entry || !entry->present) {
        if (out_len) {
            *out_len = 0;
        }
        return 1;
    }
    if (out_len) {
        *out_len = entry->len;
    }
    if (entry->len > cap) {
        return 0;
    }
    if (out) {
        memcpy(out, entry->data, entry->len);
    }
    return 0;
}

static int test_kv_write(void *ctx, const char *key, const uint8_t *data, size_t len)
{
    crypto_env_t *env = (crypto_env_t *)ctx;
    if (!key || !data || len == 0 || len > KV_DATA_MAX || strlen(key) >= KV_KEY_MAX) {
        return -1;
    }
    kv_entry_t *entry = kv_find(env, key, true);
    if (!entry) {
        return -1;
    }
    memcpy(entry->data, data, len);
    entry->len = len;
    entry->present = true;
    return 0;
}

static int test_kv_erase(void *ctx, const char *key)
{
    crypto_env_t *env = (crypto_env_t *)ctx;
    kv_entry_t *entry = kv_find(env, key, false);
    if (!entry || !entry->present) {
        return -1;
    }
    memset(entry->data, 0, sizeof(entry->data));
    entry->len = 0;
    entry->present = false;
    entry->key[0] = '\0';
    return 0;
}

static int test_kv_exists(void *ctx, const char *key)
{
    crypto_env_t *env = (crypto_env_t *)ctx;
    kv_entry_t *entry = kv_find(env, key, false);
    return (entry && entry->present) ? 1 : 0;
}

static int test_kv_iterate(void *ctx,
                           int (*cb)(void *cb_ctx, const char *key),
                           void *cb_ctx)
{
    crypto_env_t *env = (crypto_env_t *)ctx;
    env->iterate_calls++;
    if (env->fail_iterate) {
        return -1;
    }
    for (size_t i = 0; i < KV_MAX_ENTRIES; i++) {
        if (!env->entries[i].present) {
            continue;
        }
        char key[KV_KEY_MAX];
        memcpy(key, env->entries[i].key, sizeof(key));
        key[sizeof(key) - 1u] = '\0';
        int r = cb(cb_ctx, key);
        if (r != 0) {
            return (r < 0) ? -1 : 0;
        }
    }
    return 0;
}

static pm_vault_ops_t crypto_ops(crypto_env_t *env)
{
    pm_vault_ops_t ops = {
        .ctx = env,
        .pbkdf2_sha256 = pm_crypto_pbkdf2_sha256,
        .aes_gcm_encrypt = pm_crypto_aes_gcm_encrypt,
        .aes_gcm_decrypt = pm_crypto_aes_gcm_decrypt,
        .random_bytes = test_random,
        .now_ms = test_now_ms,
        .kv_read = test_kv_read,
        .kv_write = test_kv_write,
        .kv_erase = test_kv_erase,
        .kv_exists = test_kv_exists,
        .kv_iterate = test_kv_iterate,
    };
    return ops;
}

static void env_init(crypto_env_t *env, uint32_t seed)
{
    memset(env, 0, sizeof(*env));
    env->rng_state = seed ? seed : 1u;
    env->now_ms = 1000;
}

static void fill_chars(char *buf, size_t len, char c)
{
    memset(buf, c, len);
    buf[len] = '\0';
}

static bool bytes_contain(const uint8_t *data, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    if (n == 0 || n > len) {
        return false;
    }
    for (size_t i = 0; i + n <= len; i++) {
        if (memcmp(data + i, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

static bool kv_contains_text(const crypto_env_t *env, const char *needle)
{
    for (size_t i = 0; i < KV_MAX_ENTRIES; i++) {
        const kv_entry_t *entry = &env->entries[i];
        if (entry->present && bytes_contain(entry->data, entry->len, needle)) {
            return true;
        }
    }
    return false;
}

static kv_entry_t *kv_get(crypto_env_t *env, const char *key)
{
    kv_entry_t *entry = kv_find(env, key, false);
    return (entry && entry->present) ? entry : NULL;
}

static bool hex_equal(const uint8_t *data, size_t len, const char *hex)
{
    if (strlen(hex) != len * 2u) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char pair[3] = { hex[i * 2u], hex[i * 2u + 1u], '\0' };
        unsigned value = 0;
        if (sscanf(pair, "%2x", &value) != 1) {
            return false;
        }
        if (data[i] != (uint8_t)value) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Primitive vectors                                                         */
/* ------------------------------------------------------------------------- */

static void test_pbkdf2_vectors(void)
{
    uint8_t out[32];
    CHECK(pm_crypto_pbkdf2_sha256(NULL, "password", 8,
                                  (const uint8_t *)"salt", 4, 1, out, sizeof(out)) == 0);
    CHECK(hex_equal(out, sizeof(out),
                    "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"));

    CHECK(pm_crypto_pbkdf2_sha256(NULL, "password", 8,
                                  (const uint8_t *)"salt", 4, 4096, out, sizeof(out)) == 0);
    CHECK(hex_equal(out, sizeof(out),
                    "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a"));

    CHECK(pm_crypto_pbkdf2_sha256(NULL, NULL, 8,
                                  (const uint8_t *)"salt", 4, 1, out, sizeof(out)) == -1);
    CHECK(pm_crypto_pbkdf2_sha256(NULL, "password", 8,
                                  NULL, 4, 1, out, sizeof(out)) == -1);
    CHECK(pm_crypto_pbkdf2_sha256(NULL, "password", 8,
                                  (const uint8_t *)"salt", 4, 0, out, sizeof(out)) == -1);
    CHECK(pm_crypto_pbkdf2_sha256(NULL, "password", 8,
                                  (const uint8_t *)"salt", 4, 1, out, 0) == -1);

    printf("PASS PBKDF2-HMAC-SHA256 vectors\n");
}

static int stock_pbkdf2_sha256(const char *password, size_t password_len,
                               const uint8_t *salt, size_t salt_len,
                               uint32_t iterations,
                               uint8_t *out, size_t out_len)
{
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                           (const unsigned char *)password, password_len,
                                           salt, salt_len,
                                           (unsigned int)iterations,
                                           (uint32_t)out_len,
                                           out);
    return rc == 0 ? 0 : -1;
}

static void test_pbkdf2_matches_stock(void)
{
    uint8_t want[64];
    uint8_t got[64];

    /* Boundary and multi-block cases, including passwords longer than the
     * 64-byte HMAC block size. */
    struct {
        size_t password_len;
        size_t salt_len;
        uint32_t iterations;
        size_t out_len;
    } fixed[] = {
        { 8, 4, 1, 32 },
        { 8, 4, 4096, 64 },
        { 64, 16, 20, 32 },
        { 65, 16, 20, 48 },
        { 0, 1, 5, 32 },
        { 100, 32, 3, 64 },
    };
    static const char fixed_password[100] = {
        'p','a','s','s','w','o','r','d','P','A','S','S','W','O','R','D',
        '0','1','2','3','4','5','6','7','8','9','!','@','#','$','%','^'
    };
    uint8_t fixed_salt[32];
    for (size_t i = 0; i < sizeof(fixed_salt); i++) {
        fixed_salt[i] = (uint8_t)(0x5Au + i * 7u);
    }
    for (size_t tc = 0; tc < sizeof(fixed) / sizeof(fixed[0]); tc++) {
        memset(want, 0, sizeof(want));
        memset(got, 0, sizeof(got));
        CHECK(stock_pbkdf2_sha256(fixed_password, fixed[tc].password_len,
                                  fixed_salt, fixed[tc].salt_len,
                                  fixed[tc].iterations,
                                  want, fixed[tc].out_len) == 0);
        CHECK(pm_crypto_pbkdf2_sha256(NULL, fixed_password, fixed[tc].password_len,
                                      fixed_salt, fixed[tc].salt_len,
                                      fixed[tc].iterations,
                                      got, fixed[tc].out_len) == 0);
        CHECK(memcmp(want, got, fixed[tc].out_len) == 0);
    }

    /* Deterministic randomized differential cases. */
    uint32_t rng = 0x69C0FFEEu;
    const size_t out_lens[] = { 16u, 32u, 48u, 64u };
    for (int tc = 0; tc < 48; tc++) {
        uint8_t password[100];
        uint8_t salt[32];
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        size_t password_len = (size_t)(rng % 101u);
        size_t salt_len = (size_t)((rng >> 8) % 32u) + 1u;
        uint32_t iterations = (uint32_t)((rng >> 16) % 50u) + 1u;
        size_t out_len = out_lens[tc % (int)(sizeof(out_lens) / sizeof(out_lens[0]))];
        for (size_t i = 0; i < password_len; i++) {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            password[i] = (uint8_t)(rng & 0xFFu);
        }
        for (size_t i = 0; i < salt_len; i++) {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            salt[i] = (uint8_t)(rng & 0xFFu);
        }
        memset(want, 0, sizeof(want));
        memset(got, 0, sizeof(got));
        CHECK(stock_pbkdf2_sha256((const char *)password, password_len,
                                  salt, salt_len, iterations,
                                  want, out_len) == 0);
        CHECK(pm_crypto_pbkdf2_sha256(NULL, (const char *)password, password_len,
                                      salt, salt_len, iterations,
                                      got, out_len) == 0);
        CHECK(memcmp(want, got, out_len) == 0);
    }

    CHECK(pm_crypto_pbkdf2_sha256(NULL, fixed_password, 8,
                                  fixed_salt, 4, 1, NULL, 32) == -1);
    printf("PASS PBKDF2-HMAC-SHA256 optimized output matches stock mbedTLS\n");
}

static void test_aes_gcm_vectors(void)
{
    uint8_t key[PM_KEY_LEN];
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t plaintext[16];
    uint8_t ciphertext[16];
    uint8_t out[16];
    uint8_t tag[PM_TAG_LEN];
    memset(key, 0, sizeof(key));
    memset(nonce, 0, sizeof(nonce));
    memset(plaintext, 0, sizeof(plaintext));

    /* NIST SP 800-38D test case 16 (AES-256-GCM, 128-bit zero block). */
    CHECK(pm_crypto_aes_gcm_encrypt(NULL, key, nonce, NULL, 0,
                                    plaintext, sizeof(plaintext),
                                    ciphertext, tag) == 0);
    CHECK(hex_equal(ciphertext, sizeof(ciphertext), "cea7403d4d606b6e074ec5d3baf39d18"));
    CHECK(hex_equal(tag, sizeof(tag), "d0d1c8a799996bf0265b98b5d48ab919"));

    memset(out, 0xAA, sizeof(out));
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key, nonce, NULL, 0,
                                    ciphertext, sizeof(ciphertext), tag, out) == 0);
    for (size_t i = 0; i < sizeof(out); i++) {
        CHECK(out[i] == 0);
    }

    /* Tampered tag, ciphertext, nonce and AAD all fail authentication. */
    tag[0] ^= 0x01u;
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key, nonce, NULL, 0,
                                    ciphertext, sizeof(ciphertext), tag, out) != 0);
    tag[0] ^= 0x01u;
    ciphertext[0] ^= 0x01u;
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key, nonce, NULL, 0,
                                    ciphertext, sizeof(ciphertext), tag, out) != 0);
    ciphertext[0] ^= 0x01u;
    nonce[0] ^= 0x01u;
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key, nonce, NULL, 0,
                                    ciphertext, sizeof(ciphertext), tag, out) != 0);
    nonce[0] ^= 0x01u;
    uint8_t aad[] = { 1, 2, 3, 4 };
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key, nonce, aad, sizeof(aad),
                                    ciphertext, sizeof(ciphertext), tag, out) != 0);

    /* Authenticated encryption with AAD round-trips. */
    uint8_t key2[PM_KEY_LEN];
    uint8_t nonce2[PM_NONCE_LEN];
    const uint8_t plain2[5] = { 'h', 'e', 'l', 'l', 'o' };
    uint8_t ct2[5];
    uint8_t out2[5];
    for (size_t i = 0; i < sizeof(key2); i++) key2[i] = (uint8_t)(i + 1u);
    for (size_t i = 0; i < sizeof(nonce2); i++) nonce2[i] = (uint8_t)(i + 50u);
    CHECK(pm_crypto_aes_gcm_encrypt(NULL, key2, nonce2, aad, sizeof(aad),
                                    plain2, sizeof(plain2), ct2, tag) == 0);
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key2, nonce2, aad, sizeof(aad),
                                    ct2, sizeof(ct2), tag, out2) == 0);
    CHECK(memcmp(out2, plain2, sizeof(plain2)) == 0);
    aad[0] ^= 0xFFu;
    CHECK(pm_crypto_aes_gcm_decrypt(NULL, key2, nonce2, aad, sizeof(aad),
                                    ct2, sizeof(ct2), tag, out2) != 0);

    printf("PASS AES-256-GCM vectors and tamper rejection\n");
}

/* ------------------------------------------------------------------------- */
/* Vault round-trip with real crypto                                         */
/* ------------------------------------------------------------------------- */

static void test_real_vault_roundtrip(void)
{
    crypto_env_t env;
    env_init(&env, 0x11223344u);
    pm_vault_ops_t ops = crypto_ops(&env);
    pm_vault_t vault;
    CHECK(pm_vault_init(&vault, &ops) == PM_OK);

    const char *local = "MasterPass1!";
    bool initialized = true;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && !initialized);
    CHECK(pm_vault_setup(&vault, local, strlen(local)) == PM_OK);
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && initialized);

    const char *name1 = "GitHub";
    const char *pw1 = "S3cr3t!Pass";
    const char *name2 = "Mail";
    const char *pw2 = "Another1!Pass";
    const size_t name1_len = strlen(name1);
    const size_t name2_len = strlen(name2);
    CHECK(pm_vault_add(&vault, name1, name1_len, pw1, strlen(pw1)) == PM_OK);
    CHECK(pm_vault_add(&vault, name2, name2_len, pw2, strlen(pw2)) == PM_OK);

    CHECK(!kv_contains_text(&env, local));
    CHECK(kv_contains_text(&env, name1));
    CHECK(kv_contains_text(&env, name2));
    CHECK(!kv_contains_text(&env, pw1));
    CHECK(!kv_contains_text(&env, pw2));

    kv_entry_t *r01 = kv_get(&env, name1);
    kv_entry_t *r02 = kv_get(&env, name2);
    CHECK(r01 != NULL);
    CHECK(r02 != NULL);
    CHECK(kv_get(&env, "r01") == NULL);
    CHECK(kv_get(&env, "r02") == NULL);
    if (r01 && r02) {
        CHECK(r01->len == PM_RECORD_CIPHER_OFFSET(name1_len) + strlen(pw1) + PM_TAG_LEN);
        CHECK(r02->len == PM_RECORD_CIPHER_OFFSET(name2_len) + strlen(pw2) + PM_TAG_LEN);
        CHECK(r01->data[0] == 'P' && r01->data[1] == 'R');
        CHECK(r02->data[2] == 3u);
        CHECK(r02->data[3] == name2_len);
        CHECK(memcmp(&r02->data[PM_RECORD_NAME_OFFSET], name2, name2_len) == 0);
        CHECK(memcmp(&r01->data[PM_RECORD_NONCE_OFFSET(name1_len)],
                     &r02->data[PM_RECORD_NONCE_OFFSET(name2_len)], PM_NONCE_LEN) != 0);
        CHECK(PM_RECORD_HEADER_FIXED_LEN == 4u);
        CHECK(PM_RECORD_FORMAT_VERSION == 3u);
    }

    /* Old v2 blob under a name key is ignored and never overwritten. */
    uint8_t v2[64];
    size_t v2_len = 5u + 7u + PM_NONCE_LEN + 10u + PM_TAG_LEN;
    CHECK(v2_len <= sizeof(v2));
    memset(v2, 0, sizeof(v2));
    v2[0] = 'P';
    v2[1] = 'R';
    v2[2] = 2u;
    v2[3] = 9u;
    v2[4] = 7u;
    memcpy(&v2[5], "OldSite", 7);
    for (size_t i = 12; i < v2_len; i++) {
        v2[i] = (uint8_t)(i + 3u);
    }
    CHECK(test_kv_write(&env, "OldSite", v2, v2_len) == 0);
    CHECK(pm_vault_add(&vault, "OldSite", 7, "NewPass12!", 10) == PM_ERR_DUPLICATE_NAME);
    CHECK(test_kv_erase(&env, "OldSite") == 0);

    /* Wrong local password must fail the wrapped-key GCM authentication, and
     * the locked vault still lists plaintext names without decrypting passwords. */
    pm_vault_lock(&vault);
    CHECK(!pm_vault_is_unlocked(&vault));
    char pw[PM_PASSWORD_MAX_LEN + 1];
    size_t pw_len = 99;
    CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    CHECK(!pm_vault_is_unlocked(&vault));
    CHECK(vault.lockout.consecutive_failures == 1);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_UNLOCKED);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    bool exists = false;
    CHECK(pm_vault_exists(&vault, name1, name1_len, &exists) == PM_OK && exists);
    CHECK(pm_vault_exists(&vault, "OldSite", 7, &exists) == PM_OK && !exists);
    pm_entry_t entries[4];
    size_t count = 0;
    CHECK(pm_vault_list(&vault, entries, 4, &count) == PM_OK);
    CHECK(count == 2);
    CHECK(strcmp(entries[0].name, name1) == 0 && entries[0].name_len == name1_len);
    CHECK(strcmp(entries[1].name, name2) == 0 && entries[1].name_len == name2_len);

    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    CHECK(vault.lockout.consecutive_failures == 0);
    CHECK(pm_vault_decrypt(&vault, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, pw1) == 0);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, "github", 6, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, pw1) == 0);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, name2, name2_len, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, pw2) == 0);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, "OldSite", 7, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_FOUND);

    /* Tampered record ciphertext/tag fails GCM and never yields plaintext. */
    if (r01 && r02) {
        uint8_t saved[KV_DATA_MAX];
        size_t saved_len = r01->len;
        memcpy(saved, r01->data, saved_len);
        r01->data[PM_RECORD_CIPHER_OFFSET(name1_len)] ^= 0x01u;
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
        CHECK(pw[0] == '\0');
        CHECK(pw_len == 0);
        memcpy(r01->data, saved, saved_len);
        r01->data[saved_len - 1u] ^= 0x01u;
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
        CHECK(pw[0] == '\0');
        memcpy(r01->data, saved, saved_len);

        /* Corrupt non-printable name metadata fails parsing -> ignored. */
        r01->data[PM_RECORD_NAME_OFFSET] = 0x7f;
        CHECK(pm_vault_exists(&vault, name1, name1_len, &exists) == PM_OK && !exists);
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_FOUND);
        CHECK(pw[0] == '\0');
        memcpy(r01->data, saved, saved_len);

        /* Stored name mismatch under the same key fails closed as corrupt. */
        r01->data[PM_RECORD_NAME_OFFSET] = 'X';
        CHECK(pm_vault_exists(&vault, name1, name1_len, &exists) == PM_ERR_CORRUPT);
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
        memcpy(r01->data, saved, saved_len);

        /* Old v2 version byte is rejected/ignored, never read. */
        r01->data[2] = 2u;
        CHECK(pm_vault_exists(&vault, name1, name1_len, &exists) == PM_OK && !exists);
        r01->data[2] = 3u;

        /* Consistent key/name pair after renaming the plaintext name still
         * fails GCM because the name is bound into the v3 AAD. */
        uint8_t copied_name[KV_DATA_MAX];
        memcpy(copied_name, saved, saved_len);
        copied_name[PM_RECORD_NAME_OFFSET] = 'X';
        CHECK(test_kv_erase(&env, name1) == 0);
        CHECK(test_kv_write(&env, "XitHub", copied_name, saved_len) == 0);
        CHECK(pm_vault_exists(&vault, "XitHub", 6, &exists) == PM_OK && exists);
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault, "XitHub", 6, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
        CHECK(pw[0] == '\0');
        CHECK(test_kv_erase(&env, "XitHub") == 0);
        CHECK(test_kv_write(&env, name1, saved, saved_len) == 0);
        r01 = NULL;
    }

    /* Tampered metadata tag fails authentication. */
    kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    CHECK(meta != NULL);
    if (meta) {
        uint8_t saved_meta[KV_DATA_MAX];
        size_t saved_len = meta->len;
        memcpy(saved_meta, meta->data, saved_len);
        pm_vault_lock(&vault);
        meta->data[PM_META_TAG_OFFSET] ^= 0x01u;
        CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_AUTH);
        memcpy(meta->data, saved_meta, saved_len);
        pm_lockout_record_success(&vault.lockout);
        CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    }

    /* Simulated reboot: metadata/records persist and unlock again with real crypto. */
    pm_vault_t rebooted;
    CHECK(pm_vault_init(&rebooted, &ops) == PM_OK);
    CHECK(pm_vault_probe(&rebooted, &initialized) == PM_OK && initialized);
    CHECK(pm_vault_exists(&rebooted, name1, name1_len, &exists) == PM_OK && exists);
    CHECK(pm_vault_unlock(&rebooted, local, strlen(local)) == PM_OK);
    CHECK(pm_vault_decrypt(&rebooted, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, pw1) == 0);
    CHECK(pw_len == strlen(pw1));

    /* A record copied into another vault with the same local password still fails:
     * the vault key and nonce/AAD context are different. */
    crypto_env_t env2;
    env_init(&env2, 0x55667788u);
    pm_vault_ops_t ops2 = crypto_ops(&env2);
    pm_vault_t vault2;
    CHECK(pm_vault_init(&vault2, &ops2) == PM_OK);
    CHECK(pm_vault_setup(&vault2, local, strlen(local)) == PM_OK);
    kv_entry_t *r01_1 = kv_get(&env, name1);
    CHECK(r01_1 != NULL);
    if (r01_1) {
        CHECK(test_kv_write(&env2, name1, r01_1->data, r01_1->len) == 0);
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault2, name1, name1_len, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
        CHECK(pw[0] == '\0');
        CHECK(pw_len == 0);
    }

    printf("PASS real mbedTLS v3 vault encrypt/decrypt/auth/name-AAD/tamper/v2-reject/reboot flow\n");
}

int main(void)
{
    test_pbkdf2_vectors();
    test_pbkdf2_matches_stock();
    test_aes_gcm_vectors();
    test_real_vault_roundtrip();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password crypto tests passed\n");
    return 0;
}
