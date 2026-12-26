/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for password manager policy, format codecs, lockout policy
 * and the pure encrypted vault core (with deterministic injected crypto/KV).
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "password_policy.h"
#include "password_vault.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* ------------------------------------------------------------------------- */
/* Deterministic test doubles for crypto, RNG, time and storage              */
/* ------------------------------------------------------------------------- */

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
    int read_calls;
    int write_calls;
    int erase_calls;
    int exists_calls;
    bool fail_pbkdf2;
    bool fail_encrypt;
    bool fail_write;
} test_env_t;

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

static uint32_t fake_rng_next(test_env_t *env)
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
    test_env_t *env = (test_env_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(fake_rng_next(env) & 0xFFu);
    }
}

static uint64_t fake_now_ms(void *ctx)
{
    return ((test_env_t *)ctx)->now_ms;
}

static void stuck_zero_rng(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;
    memset(buf, 0, len);
}

static void stuck_ff_rng(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;
    memset(buf, 0xFF, len);
}

static int fake_pbkdf2(void *ctx,
                       const char *password, size_t password_len,
                       const uint8_t *salt, size_t salt_len,
                       uint32_t iterations,
                       uint8_t *out, size_t out_len)
{
    test_env_t *env = (test_env_t *)ctx;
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
    test_env_t *env = (test_env_t *)ctx;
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
    test_env_t *env = (test_env_t *)ctx;
    env->decrypt_calls++;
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

static fake_kv_entry_t *fake_kv_find(test_env_t *env, const char *key, bool create)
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
    if (create && free_slot != NULL) {
        memset(free_slot, 0, sizeof(*free_slot));
        strncpy(free_slot->key, key, sizeof(free_slot->key) - 1);
        return free_slot;
    }
    return NULL;
}

static int fake_kv_read(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    test_env_t *env = (test_env_t *)ctx;
    env->read_calls++;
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
    if (entry->len > cap) {
        return 0;
    }
    if (out) {
        memcpy(out, entry->data, entry->len);
    }
    return 0;
}

static int fake_kv_write(void *ctx, const char *key, const uint8_t *data, size_t len)
{
    test_env_t *env = (test_env_t *)ctx;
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
    test_env_t *env = (test_env_t *)ctx;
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
    test_env_t *env = (test_env_t *)ctx;
    env->exists_calls++;
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    return (entry && entry->present) ? 1 : 0;
}

static pm_vault_ops_t make_ops(test_env_t *env)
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
    };
    return ops;
}

static void env_reset(test_env_t *env, uint32_t seed)
{
    memset(env, 0, sizeof(*env));
    env->rng_state = seed ? seed : 1u;
    env->now_ms = 1000;
}

static void make_unlocked_vault(test_env_t *env, pm_vault_t *vault,
                                uint32_t seed, const char *local)
{
    env_reset(env, seed);
    pm_vault_ops_t ops = make_ops(env);
    CHECK(pm_vault_init(vault, &ops) == PM_OK);
    CHECK(pm_vault_setup(vault, local, strlen(local)) == PM_OK);
    CHECK(pm_vault_is_unlocked(vault));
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

static bool kv_contains_text(const test_env_t *env, const char *needle)
{
    for (size_t i = 0; i < FAKE_KV_MAX_ENTRIES; i++) {
        const fake_kv_entry_t *entry = &env->entries[i];
        if (entry->present && bytes_contain(entry->data, entry->len, needle)) {
            return true;
        }
    }
    return false;
}

static fake_kv_entry_t *kv_get(test_env_t *env, const char *key)
{
    fake_kv_entry_t *entry = fake_kv_find(env, key, false);
    if (!entry || !entry->present) {
        return NULL;
    }
    return entry;
}

static void fill_chars(char *buf, size_t len, char c)
{
    memset(buf, c, len);
    buf[len] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Validation and generation                                                 */
/* ------------------------------------------------------------------------- */

static void test_validation(void)
{
    char name[PM_NAME_MAX_LEN + 1];
    char pw[PM_PASSWORD_MAX_LEN + 1];

    CHECK(pm_is_printable_ascii(0x20));
    CHECK(pm_is_printable_ascii(0x7E));
    CHECK(!pm_is_printable_ascii(0x1F));
    CHECK(!pm_is_printable_ascii(0x7F));
    CHECK(!pm_is_printable_nonspace(0x20));
    CHECK(pm_is_printable_nonspace(0x21));

    CHECK(pm_validate_name("a", 1) == PM_OK);
    CHECK(pm_validate_name("My Site", 7) == PM_OK);
    fill_chars(name, PM_NAME_MAX_LEN, 'n');
    CHECK(pm_validate_name(name, PM_NAME_MAX_LEN) == PM_OK);
    CHECK(pm_validate_name(name, PM_NAME_MAX_LEN + 1) == PM_ERR_NAME);
    CHECK(pm_validate_name("", 0) == PM_ERR_NAME);
    CHECK(pm_validate_name("bad\tname", 8) == PM_ERR_NAME);
    CHECK(pm_validate_name("bad\x7f", 4) == PM_ERR_NAME);
    CHECK(pm_validate_name("\xc3\xa9", 2) == PM_ERR_NAME);
    CHECK(pm_validate_name(NULL, 1) == PM_ERR_INVALID_ARG);

    CHECK(pm_validate_password("Abcdef1!", 8) == PM_OK);
    CHECK(pm_validate_password("~", 1) == PM_ERR_PASSWORD);
    fill_chars(pw, PM_PASSWORD_MAX_LEN, 'P');
    CHECK(pm_validate_password(pw, PM_PASSWORD_MAX_LEN) == PM_OK);
    CHECK(pm_validate_password(pw, PM_PASSWORD_MAX_LEN + 1) == PM_ERR_PASSWORD);
    fill_chars(pw, PM_PASSWORD_MIN_LEN - 1, 'P');
    CHECK(pm_validate_password(pw, PM_PASSWORD_MIN_LEN - 1) == PM_ERR_PASSWORD);
    CHECK(pm_validate_password("Has space1", 10) == PM_ERR_PASSWORD);
    CHECK(pm_validate_password("Abcdef1\x7f", 8) == PM_ERR_PASSWORD);
    CHECK(pm_validate_password("Abcde\x1f" "1", 8) == PM_ERR_PASSWORD);
    CHECK(pm_validate_password(NULL, 8) == PM_ERR_INVALID_ARG);

    CHECK(pm_validate_local_password("LocalPass1", 10) == PM_OK);
    CHECK(pm_validate_local_password("LocalPas", 8) == PM_OK);
    CHECK(pm_validate_local_password("Short1!", 7) == PM_ERR_LOCAL_PASSWORD);
    CHECK(pm_validate_local_password("Has space1", 10) == PM_ERR_LOCAL_PASSWORD);
    CHECK(pm_validate_local_password(NULL, 8) == PM_ERR_INVALID_ARG);
    CHECK(pm_validate_local_password(pw, PM_LOCAL_MAX_LEN + 1) == PM_ERR_LOCAL_PASSWORD);

    CHECK(pm_id_is_valid(1));
    CHECK(pm_id_is_valid(99));
    CHECK(!pm_id_is_valid(0));
    CHECK(!pm_id_is_valid(100));

    printf("PASS validation limits and character rules\n");
}

static bool password_has_class(const char *pw, size_t len, bool upper, bool lower,
                               bool digit, bool symbol)
{
    if (len == 0) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = pw[i];
        if (c >= 'A' && c <= 'Z') {
            upper = true;
        } else if (c >= 'a' && c <= 'z') {
            lower = true;
        } else if (c >= '0' && c <= '9') {
            digit = true;
        } else if (pm_is_printable_nonspace((uint8_t)c)) {
            symbol = true;
        }
        if (upper && lower && digit && symbol) {
            return true;
        }
    }
    return upper && lower && digit && symbol;
}

static bool password_matches_mask(const char *pw, size_t len, uint8_t mask)
{
    bool seen[4] = { false, false, false, false };
    for (size_t i = 0; i < len; i++) {
        char c = pw[i];
        size_t group = 4;
        if (c >= 'A' && c <= 'Z') {
            group = 0;
        } else if (c >= 'a' && c <= 'z') {
            group = 1;
        } else if (c >= '0' && c <= '9') {
            group = 2;
        } else if (c != '\0' &&
                   strchr("!@#$%^&*()-_=+[]{};:,.?/|~", c) != NULL) {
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

static bool password_only_printable_nonspace(const char *pw, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (!pm_is_printable_nonspace((uint8_t)pw[i])) {
            return false;
        }
    }
    return true;
}

static void test_generation(void)
{
    test_env_t env;
    env_reset(&env, 0x12345678u);

    const size_t lengths[] = { PM_GEN_MIN_LEN, PM_GEN_DEFAULT_LEN, PM_GEN_MAX_LEN };
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        char buf[PM_GEN_MAX_LEN + 4];
        memset(buf, 0xAA, sizeof(buf));
        size_t len = lengths[i];
        CHECK(pm_generate_password(buf, len + 1u, len, PM_CHARSET_ALL,
                                   fake_random, &env) == PM_OK);
        CHECK(strlen(buf) == len);
        CHECK(buf[len] == '\0');
        CHECK(buf[len + 1u] == (char)0xAA);
        CHECK(password_only_printable_nonspace(buf, len));
        CHECK(password_has_class(buf, len, false, false, false, false));
    }

    char first[PM_GEN_DEFAULT_LEN + 1];
    char second[PM_GEN_DEFAULT_LEN + 1];
    env_reset(&env, 0xCAFEBABEu);
    CHECK(pm_generate_password(first, sizeof(first), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) == PM_OK);
    env_reset(&env, 0xCAFEBABEu);
    CHECK(pm_generate_password(second, sizeof(second), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) == PM_OK);
    CHECK(strcmp(first, second) == 0);
    env_reset(&env, 0xCAFEBABFu);
    CHECK(pm_generate_password(second, sizeof(second), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) == PM_OK);
    CHECK(strcmp(first, second) != 0);

    char small[PM_GEN_DEFAULT_LEN];
    memset(small, 'S', sizeof(small));
    CHECK(pm_generate_password(small, sizeof(small), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) ==
          PM_ERR_BUFFER_TOO_SMALL);
    CHECK(small[0] == '\0');

    CHECK(pm_generate_password(second, sizeof(second), PM_GEN_MIN_LEN - 1u,
                               PM_CHARSET_ALL, fake_random, &env) == PM_ERR_INVALID_ARG);
    CHECK(pm_generate_password(second, sizeof(second), PM_GEN_MAX_LEN + 1u,
                               PM_CHARSET_ALL, fake_random, &env) == PM_ERR_INVALID_ARG);
    CHECK(pm_generate_password(NULL, sizeof(second), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) == PM_ERR_INVALID_ARG);
    CHECK(pm_generate_password(second, sizeof(second), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, NULL, &env) == PM_ERR_INVALID_ARG);

    /* Stuck RNG values must still terminate and produce valid classes. */
    CHECK(pm_generate_password(first, sizeof(first), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, stuck_zero_rng, NULL) == PM_OK);
    CHECK(password_has_class(first, PM_GEN_DEFAULT_LEN, false, false, false, false));
    CHECK(pm_generate_password(first, sizeof(first), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, stuck_ff_rng, NULL) == PM_OK);
    CHECK(password_has_class(first, PM_GEN_DEFAULT_LEN, false, false, false, false));

    printf("PASS password generation classes, bounds and determinism\n");
}

static void test_generation_charset_masks(void)
{
    test_env_t env;
    char pw[PM_GEN_DEFAULT_LEN + 1];

    /* Every non-empty subset: only selected classes, at least one of each,
     * fixed 16-character length and NUL termination. */
    for (uint8_t mask = 1u; mask < 16u; mask++) {
        for (uint32_t sample = 0; sample < 64u; sample++) {
            env_reset(&env, 0x9E3779B9u ^ (sample * 2654435761u) ^
                             ((uint32_t)mask * 40503u));
            memset(pw, 0x5A, sizeof(pw));
            CHECK(pm_generate_password(pw, sizeof(pw), PM_GEN_DEFAULT_LEN, mask,
                                       fake_random, &env) == PM_OK);
            CHECK(strlen(pw) == PM_GEN_DEFAULT_LEN);
            CHECK(pw[PM_GEN_DEFAULT_LEN] == '\0');
            CHECK(password_matches_mask(pw, PM_GEN_DEFAULT_LEN, mask));
        }
        /* Stuck RNG fallback must still honor the mask and all enabled groups. */
        CHECK(pm_generate_password(pw, sizeof(pw), PM_GEN_DEFAULT_LEN, mask,
                                   stuck_zero_rng, NULL) == PM_OK);
        CHECK(password_matches_mask(pw, PM_GEN_DEFAULT_LEN, mask));
        CHECK(pm_generate_password(pw, sizeof(pw), PM_GEN_DEFAULT_LEN, mask,
                                   stuck_ff_rng, NULL) == PM_OK);
        CHECK(password_matches_mask(pw, PM_GEN_DEFAULT_LEN, mask));
    }

    const uint8_t subset_masks[] = {
        PM_CHARSET_UPPER,
        PM_CHARSET_LOWER,
        PM_CHARSET_DIGITS,
        PM_CHARSET_SYMBOLS,
        PM_CHARSET_UPPER | PM_CHARSET_DIGITS,
        PM_CHARSET_LOWER | PM_CHARSET_SYMBOLS,
        PM_CHARSET_UPPER | PM_CHARSET_LOWER | PM_CHARSET_DIGITS,
        PM_CHARSET_ALL,
    };
    for (size_t i = 0; i < sizeof(subset_masks) / sizeof(subset_masks[0]); i++) {
        env_reset(&env, 0x13579BDFu + (uint32_t)i);
        CHECK(pm_generate_password(pw, sizeof(pw), PM_GEN_DEFAULT_LEN,
                                   subset_masks[i], fake_random, &env) == PM_OK);
        CHECK(password_matches_mask(pw, PM_GEN_DEFAULT_LEN, subset_masks[i]));
        CHECK(pm_generate_password(pw, sizeof(pw), PM_GEN_MIN_LEN,
                                   subset_masks[i], fake_random, &env) == PM_OK);
        CHECK(strlen(pw) == PM_GEN_MIN_LEN);
        CHECK(pw[PM_GEN_MIN_LEN] == '\0');
        CHECK(password_matches_mask(pw, PM_GEN_MIN_LEN, subset_masks[i]));
    }

    /* Same seed/mask reproduces the same password. */
    char first[PM_GEN_DEFAULT_LEN + 1];
    char second[PM_GEN_DEFAULT_LEN + 1];
    env_reset(&env, 0xCAFEBABEu);
    CHECK(pm_generate_password(first, sizeof(first), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_DIGITS, fake_random, &env) == PM_OK);
    env_reset(&env, 0xCAFEBABEu);
    CHECK(pm_generate_password(second, sizeof(second), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_DIGITS, fake_random, &env) == PM_OK);
    CHECK(strcmp(first, second) == 0);
    CHECK(password_matches_mask(first, PM_GEN_DEFAULT_LEN, PM_CHARSET_DIGITS));

    /* Exact character membership for each single-set mask. */
    const char *upper = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const char *lower = "abcdefghijklmnopqrstuvwxyz";
    const char *digits = "0123456789";
    const char *symbols = "!@#$%^&*()-_=+[]{};:,.?/|~";
    const char *sets[] = { upper, lower, digits, symbols };
    const uint8_t single[] = {
        PM_CHARSET_UPPER, PM_CHARSET_LOWER, PM_CHARSET_DIGITS, PM_CHARSET_SYMBOLS
    };
    for (size_t s = 0; s < 4; s++) {
        env_reset(&env, 0x2468ACE0u + (uint32_t)s);
        CHECK(pm_generate_password(pw, sizeof(pw), PM_GEN_DEFAULT_LEN,
                                   single[s], fake_random, &env) == PM_OK);
        CHECK(pw[PM_GEN_DEFAULT_LEN] == '\0');
        for (size_t i = 0; i < PM_GEN_DEFAULT_LEN; i++) {
            CHECK(pw[i] != '\0' && strchr(sets[s], pw[i]) != NULL);
        }
        CHECK(password_matches_mask(pw, PM_GEN_DEFAULT_LEN, single[s]));
    }

    /* Zero mask and unknown bits are rejected with the output cleared. */
    char rejected[PM_GEN_MAX_LEN + 4];
    const uint8_t invalid_masks[] = {
        0u,
        (uint8_t)(PM_CHARSET_ALL | 0x10u),
        (uint8_t)0x80u,
        (uint8_t)(PM_CHARSET_UPPER | 0x40u),
    };
    for (size_t i = 0; i < sizeof(invalid_masks) / sizeof(invalid_masks[0]); i++) {
        memset(rejected, 'Z', sizeof(rejected));
        CHECK(pm_generate_password(rejected, sizeof(rejected), PM_GEN_DEFAULT_LEN,
                                   invalid_masks[i], fake_random, &env) ==
              PM_ERR_INVALID_ARG);
        CHECK(rejected[0] == '\0');
        CHECK(rejected[1] == 'Z');
    }

    /* Mask argument combines correctly with existing bounds/null checks. */
    char small[PM_GEN_DEFAULT_LEN];
    memset(small, 'S', sizeof(small));
    CHECK(pm_generate_password(small, sizeof(small), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) ==
          PM_ERR_BUFFER_TOO_SMALL);
    CHECK(small[0] == '\0');
    memset(rejected, 'Z', sizeof(rejected));
    CHECK(pm_generate_password(rejected, sizeof(rejected), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, NULL, &env) == PM_ERR_INVALID_ARG);
    CHECK(rejected[0] == '\0');
    memset(rejected, 'Z', sizeof(rejected));
    CHECK(pm_generate_password(rejected, sizeof(rejected), PM_GEN_MIN_LEN - 1u,
                               PM_CHARSET_ALL, fake_random, &env) ==
          PM_ERR_INVALID_ARG);
    CHECK(rejected[0] == '\0');
    memset(rejected, 'Z', sizeof(rejected));
    CHECK(pm_generate_password(rejected, sizeof(rejected), PM_GEN_MAX_LEN + 1u,
                               PM_CHARSET_ALL, fake_random, &env) ==
          PM_ERR_INVALID_ARG);
    CHECK(rejected[0] == '\0');
    CHECK(pm_generate_password(NULL, sizeof(rejected), PM_GEN_DEFAULT_LEN,
                               PM_CHARSET_ALL, fake_random, &env) ==
          PM_ERR_INVALID_ARG);

    printf("PASS charset mask generation subsets, exclusions and rejection\n");
}

static void test_manual_password_rules(void)
{
    char pw[PM_PASSWORD_MAX_LEN + 2];
    CHECK(pm_validate_password("Abcdef1!", 8) == PM_OK);
    CHECK(pm_validate_password("Manual Pw1!", 11) == PM_ERR_PASSWORD);
    CHECK(pm_validate_password("Short1!", 7) == PM_ERR_PASSWORD);
    fill_chars(pw, PM_PASSWORD_MAX_LEN, 'M');
    CHECK(pm_validate_password(pw, PM_PASSWORD_MAX_LEN) == PM_OK);
    fill_chars(pw, PM_PASSWORD_MAX_LEN + 1, 'M');
    CHECK(pm_validate_password(pw, PM_PASSWORD_MAX_LEN + 1) == PM_ERR_PASSWORD);
    CHECK(pm_validate_local_password("LocalPw1!", 9) == PM_OK);
    CHECK(pm_validate_local_password("Local Pw1!", 10) == PM_ERR_LOCAL_PASSWORD);

    printf("PASS manual and local password rules unchanged\n");
}

static void test_id_allocation(void)
{
    uint8_t presence[PM_ID_MAX + 1];
    uint8_t id = 0;
    memset(presence, 0, sizeof(presence));
    CHECK(pm_find_free_id(presence, sizeof(presence), &id) == PM_OK);
    CHECK(id == 1);
    presence[1] = 1;
    presence[2] = 1;
    CHECK(pm_find_free_id(presence, sizeof(presence), &id) == PM_OK);
    CHECK(id == 3);
    for (uint8_t i = 1; i <= 98; i++) {
        presence[i] = 1;
    }
    CHECK(pm_find_free_id(presence, sizeof(presence), &id) == PM_OK);
    CHECK(id == 99);
    presence[99] = 1;
    CHECK(pm_find_free_id(presence, sizeof(presence), &id) == PM_ERR_FULL);
    CHECK(pm_find_free_id(presence, PM_ID_MAX, &id) == PM_ERR_INVALID_ARG);
    CHECK(pm_find_free_id(NULL, sizeof(presence), &id) == PM_ERR_INVALID_ARG);
    CHECK(pm_find_free_id(presence, sizeof(presence), NULL) == PM_ERR_INVALID_ARG);

    char key[PM_RECORD_KEY_SIZE];
    CHECK(pm_record_key(1, key));
    CHECK(strcmp(key, "r01") == 0);
    CHECK(pm_record_key(42, key));
    CHECK(strcmp(key, "r42") == 0);
    CHECK(pm_record_key(99, key));
    CHECK(strcmp(key, "r99") == 0);
    CHECK(!pm_record_key(0, key));
    CHECK(!pm_record_key(100, key));
    CHECK(!pm_record_key(1, NULL));

    printf("PASS ID allocation and record key formatting\n");
}

/* ------------------------------------------------------------------------- */
/* Format codecs                                                             */
/* ------------------------------------------------------------------------- */

static void test_record_name_metadata_aad(void)
{
    uint8_t aad[PM_RECORD_AAD_MAX_LEN];
    size_t aad_len = 0;
    CHECK(pm_record_make_aad(7, "GitHub", 6, aad, &aad_len) == PM_OK);
    CHECK(aad_len == PM_RECORD_HEADER_LEN(6));
    CHECK(aad[0] == (uint8_t)PM_RECORD_MAGIC_0);
    CHECK(aad[1] == (uint8_t)PM_RECORD_MAGIC_1);
    CHECK(aad[2] == (uint8_t)PM_RECORD_FORMAT_VERSION);
    CHECK(aad[3] == 7);
    CHECK(aad[4] == 6);
    CHECK(memcmp(&aad[PM_RECORD_NAME_OFFSET], "GitHub", 6) == 0);

    CHECK(pm_record_make_aad(0, "GitHub", 6, aad, &aad_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_make_aad(100, "GitHub", 6, aad, &aad_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_make_aad(1, "", 0, aad, &aad_len) == PM_ERR_NAME);
    CHECK(pm_record_make_aad(1, "bad\x7f", 4, aad, &aad_len) == PM_ERR_NAME);
    CHECK(pm_record_make_aad(1, "GitHub", 6, NULL, &aad_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_make_aad(1, "GitHub", 6, aad, NULL) == PM_ERR_INVALID_ARG);

    printf("PASS plaintext name metadata and record AAD header\n");
}

static void test_meta_and_record_blobs(void)
{
    pm_meta_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    fields.iterations = PM_DEFAULT_ITERATIONS;
    for (size_t i = 0; i < PM_SALT_LEN; i++) fields.salt[i] = (uint8_t)(i + 1u);
    for (size_t i = 0; i < PM_NONCE_LEN; i++) fields.nonce[i] = (uint8_t)(i + 20u);
    for (size_t i = 0; i < PM_KEY_LEN; i++) fields.wrapped_key[i] = (uint8_t)(i + 50u);
    for (size_t i = 0; i < PM_TAG_LEN; i++) fields.tag[i] = (uint8_t)(i + 90u);

    uint8_t meta[PM_META_BLOB_LEN];
    pm_meta_build_blob(&fields, meta);
    CHECK(meta[0] == 'P');
    CHECK(meta[1] == 'M');
    CHECK(meta[2] == PM_META_FORMAT_VERSION);
    CHECK(meta[3] == 0);
    CHECK(meta[4] == (uint8_t)(PM_DEFAULT_ITERATIONS & 0xFFu));
    CHECK(meta[5] == (uint8_t)((PM_DEFAULT_ITERATIONS >> 8) & 0xFFu));

    pm_meta_fields_t parsed;
    CHECK(pm_meta_parse_blob(meta, sizeof(meta), &parsed) == PM_OK);
    CHECK(parsed.iterations == fields.iterations);
    CHECK(memcmp(parsed.salt, fields.salt, PM_SALT_LEN) == 0);
    CHECK(memcmp(parsed.nonce, fields.nonce, PM_NONCE_LEN) == 0);
    CHECK(memcmp(parsed.wrapped_key, fields.wrapped_key, PM_KEY_LEN) == 0);
    CHECK(memcmp(parsed.tag, fields.tag, PM_TAG_LEN) == 0);

    uint8_t aad[PM_META_HEADER_LEN];
    pm_meta_make_aad(&fields, aad);
    CHECK(memcmp(aad, meta, PM_META_HEADER_LEN) == 0);

    CHECK(pm_meta_parse_blob(meta, sizeof(meta) - 1u, &parsed) == PM_ERR_CORRUPT);
    uint8_t bad_meta[PM_META_BLOB_LEN];
    memcpy(bad_meta, meta, sizeof(meta));
    bad_meta[0] = 'X';
    CHECK(pm_meta_parse_blob(bad_meta, sizeof(bad_meta), &parsed) == PM_ERR_CORRUPT);
    memcpy(bad_meta, meta, sizeof(meta));
    bad_meta[2] = 9;
    CHECK(pm_meta_parse_blob(bad_meta, sizeof(bad_meta), &parsed) == PM_ERR_CORRUPT);
    memcpy(bad_meta, meta, sizeof(meta));
    bad_meta[3] = 1;
    CHECK(pm_meta_parse_blob(bad_meta, sizeof(bad_meta), &parsed) == PM_ERR_CORRUPT);
    memcpy(bad_meta, meta, sizeof(meta));
    bad_meta[4] = 0;
    bad_meta[5] = 0;
    bad_meta[6] = 0;
    bad_meta[7] = 0;
    CHECK(pm_meta_parse_blob(bad_meta, sizeof(bad_meta), &parsed) == PM_ERR_CORRUPT);
    CHECK(pm_meta_parse_blob(NULL, sizeof(meta), &parsed) == PM_ERR_INVALID_ARG);

    /* Record blob v2: plaintext name metadata in header is GCM AAD. */
    const char *record_name = "GitHub";
    size_t record_name_len = strlen(record_name);
    size_t header_len = PM_RECORD_HEADER_LEN(record_name_len);
    size_t nonce_offset = PM_RECORD_NONCE_OFFSET(record_name_len);
    size_t cipher_offset = PM_RECORD_CIPHER_OFFSET(record_name_len);
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t ciphertext[PM_RECORD_PASSWORD_MAX];
    uint8_t tag[PM_TAG_LEN];
    for (size_t i = 0; i < sizeof(nonce); i++) nonce[i] = (uint8_t)(i + 3u);
    for (size_t i = 0; i < sizeof(ciphertext); i++) ciphertext[i] = (uint8_t)(i * 7u + 1u);
    for (size_t i = 0; i < sizeof(tag); i++) tag[i] = (uint8_t)(i + 17u);

    uint8_t blob[PM_RECORD_BLOB_MAX];
    size_t blob_len = 0;
    CHECK(pm_record_build_blob(7, record_name, record_name_len, nonce,
                               ciphertext, 11, tag,
                               blob, sizeof(blob), &blob_len) == PM_OK);
    CHECK(blob_len == cipher_offset + 11u + PM_TAG_LEN);
    CHECK(blob[0] == (uint8_t)PM_RECORD_MAGIC_0);
    CHECK(blob[1] == (uint8_t)PM_RECORD_MAGIC_1);
    CHECK(blob[2] == (uint8_t)PM_RECORD_FORMAT_VERSION);
    CHECK(blob[3] == 7);
    CHECK(blob[4] == record_name_len);
    CHECK(memcmp(&blob[PM_RECORD_NAME_OFFSET], record_name, record_name_len) == 0);
    CHECK(memcmp(&blob[nonce_offset], nonce, PM_NONCE_LEN) == 0);
    CHECK(memcmp(&blob[cipher_offset], ciphertext, 11) == 0);
    CHECK(memcmp(&blob[cipher_offset + 11u], tag, PM_TAG_LEN) == 0);

    uint8_t record_aad[PM_RECORD_AAD_MAX_LEN];
    size_t aad_len = 0;
    CHECK(pm_record_make_aad(7, record_name, record_name_len, record_aad, &aad_len) == PM_OK);
    CHECK(aad_len == header_len);
    CHECK(memcmp(record_aad, blob, header_len) == 0);

    pm_record_info_t info;
    CHECK(pm_record_parse_blob(blob, blob_len, 7, &info) == PM_OK);
    CHECK(info.id == 7);
    CHECK(info.name_len == record_name_len);
    CHECK(strcmp(info.name, record_name) == 0);
    CHECK(info.header_len == header_len);
    CHECK(info.ciphertext_len == 11);
    CHECK(info.ciphertext_offset == cipher_offset);
    CHECK(memcmp(info.nonce, nonce, PM_NONCE_LEN) == 0);
    CHECK(memcmp(info.tag, tag, PM_TAG_LEN) == 0);

    CHECK(pm_record_parse_blob(blob, blob_len, 8, &info) == PM_ERR_CORRUPT);
    CHECK(pm_record_parse_blob(blob, blob_len - 1u, 7, &info) == PM_OK);
    CHECK(info.ciphertext_len == 10);
    uint8_t bad_blob[PM_RECORD_BLOB_MAX + 1u];
    memcpy(bad_blob, blob, blob_len);
    bad_blob[0] = 'X';
    CHECK(pm_record_parse_blob(bad_blob, blob_len, 7, &info) == PM_ERR_CORRUPT);
    memcpy(bad_blob, blob, blob_len);
    bad_blob[2] = 1;
    CHECK(pm_record_parse_blob(bad_blob, blob_len, 7, &info) == PM_ERR_CORRUPT);
    memcpy(bad_blob, blob, blob_len);
    bad_blob[3] = 0;
    CHECK(pm_record_parse_blob(bad_blob, blob_len, 0, &info) == PM_ERR_CORRUPT);
    memcpy(bad_blob, blob, blob_len);
    bad_blob[4] = 0;
    CHECK(pm_record_parse_blob(bad_blob, blob_len, 7, &info) == PM_ERR_CORRUPT);
    memcpy(bad_blob, blob, blob_len);
    bad_blob[4] = PM_NAME_MAX_LEN + 1u;
    CHECK(pm_record_parse_blob(bad_blob, blob_len, 7, &info) == PM_ERR_CORRUPT);
    memcpy(bad_blob, blob, blob_len);
    bad_blob[PM_RECORD_NAME_OFFSET] = 0x7f;
    CHECK(pm_record_parse_blob(bad_blob, blob_len, 7, &info) == PM_ERR_CORRUPT);
    memcpy(bad_blob, blob, blob_len);
    bad_blob[blob_len] = 0;
    CHECK(pm_record_parse_blob(bad_blob, blob_len + 1u, 7, &info) == PM_OK);
    CHECK(info.ciphertext_len == 12);
    CHECK(pm_record_parse_blob(blob, PM_RECORD_BLOB_MIN - 1u, 7, &info) == PM_ERR_CORRUPT);

    /* Build rejects invalid sizes/IDs/names/capacity. */
    CHECK(pm_record_build_blob(0, record_name, record_name_len, nonce,
                               ciphertext, 11, tag,
                               blob, sizeof(blob), &blob_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_build_blob(100, record_name, record_name_len, nonce,
                               ciphertext, 11, tag,
                               blob, sizeof(blob), &blob_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_build_blob(1, record_name, record_name_len, nonce,
                               ciphertext, PM_RECORD_PASSWORD_MIN - 1u, tag,
                               blob, sizeof(blob), &blob_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_build_blob(1, record_name, record_name_len, nonce,
                               ciphertext, PM_RECORD_PASSWORD_MAX + 1u, tag,
                               blob, sizeof(blob), &blob_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_record_build_blob(1, "", 0, nonce,
                               ciphertext, 11, tag,
                               blob, sizeof(blob), &blob_len) == PM_ERR_NAME);
    CHECK(pm_record_build_blob(1, record_name, record_name_len, nonce,
                               ciphertext, 11, tag,
                               blob, 10, &blob_len) == PM_ERR_BUFFER_TOO_SMALL);

    printf("PASS metadata and record blob codecs\n");
}

/* ------------------------------------------------------------------------- */
/* Lockout policy                                                            */
/* ------------------------------------------------------------------------- */

static void test_lockout_policy(void)
{
    pm_lockout_t state;
    pm_lockout_init(&state);
    CHECK(!state.locked);
    CHECK(pm_lockout_remaining_s(&state, 0) == 0);
    CHECK(pm_lockout_can_attempt(&state, 0));

    uint64_t now = 10000;
    for (uint32_t i = 1; i <= 4; i++) {
        CHECK(pm_lockout_record_failure(&state, now) == 0);
        CHECK(!state.locked);
        CHECK(pm_lockout_can_attempt(&state, now));
    }
    CHECK(pm_lockout_record_failure(&state, now) == 60);
    CHECK(state.locked);
    CHECK(pm_lockout_remaining_s(&state, now) == 60);
    CHECK(pm_lockout_remaining_s(&state, now + 59999u) == 1);
    CHECK(!pm_lockout_can_attempt(&state, now + 59999u));
    CHECK(state.locked);
    CHECK(pm_lockout_can_attempt(&state, now + 60000u));
    CHECK(!state.locked);

    /* Failure after expiry doubles the lock. */
    now += 60000u;
    CHECK(pm_lockout_record_failure(&state, now) == 120);
    CHECK(!pm_lockout_can_attempt(&state, now + 119999u));
    CHECK(pm_lockout_can_attempt(&state, now + 120000u));

    /* Escalation sequence: 240, 480, 960, 1920, 3600, then capped. */
    const uint32_t expected[] = { 240, 480, 960, 1920, 3600, 3600, 3600 };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        uint32_t duration = pm_lockout_record_failure(&state, now);
        CHECK(duration == expected[i]);
        CHECK(pm_lockout_remaining_s(&state, now) == duration);
        CHECK(!pm_lockout_can_attempt(&state, now + (uint64_t)duration * 1000u - 1u));
        now += (uint64_t)duration * 1000u;
        CHECK(pm_lockout_can_attempt(&state, now));
    }

    /* Lockout remains capped while failures keep accruing. */
    CHECK(pm_lockout_record_failure(&state, now) == 3600);
    CHECK(state.locked);

    /* Success resets the failure counter and lock. */
    pm_lockout_record_success(&state);
    CHECK(!state.locked);
    CHECK(state.consecutive_failures == 0);
    CHECK(pm_lockout_remaining_s(&state, now) == 0);
    CHECK(pm_lockout_record_failure(&state, now) == 0);
    CHECK(!state.locked);

    /* A failed attempt during an expired lock window starts from the next count. */
    pm_lockout_init(&state);
    for (uint32_t i = 0; i < 5; i++) {
        CHECK(pm_lockout_record_failure(&state, 0) == (i == 4 ? 60u : 0u));
    }
    CHECK(pm_lockout_can_attempt(&state, 60000));
    CHECK(pm_lockout_record_failure(&state, 60000) == 120);

    printf("PASS lockout threshold, expiry and exponential escalation\n");
}

/* ------------------------------------------------------------------------- */
/* Vault flow                                                                */
/* ------------------------------------------------------------------------- */

static void test_vault_setup_and_auth(void)
{
    test_env_t env;
    env_reset(&env, 0x11112222u);
    pm_vault_ops_t ops = make_ops(&env);
    pm_vault_t vault;
    CHECK(pm_vault_init(&vault, &ops) == PM_OK);

    bool initialized = true;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK);
    CHECK(!initialized);

    env.now_ms = 5000;
    CHECK(pm_vault_unlock(&vault, "MasterPass1!", 12) == PM_ERR_NOT_INITIALIZED);
    CHECK(env.pbkdf2_calls == 0);
    CHECK(!pm_vault_is_unlocked(&vault));

    CHECK(pm_vault_add(&vault, "Site", 4, "Password1!", 10, &(uint8_t){0}) == PM_ERR_NOT_UNLOCKED);
    CHECK(pm_vault_setup(&vault, "short", 5) == PM_ERR_LOCAL_PASSWORD);
    CHECK(pm_vault_setup(&vault, "Has space1", 10) == PM_ERR_LOCAL_PASSWORD);
    CHECK(env.pbkdf2_calls == 0);
    CHECK(kv_get(&env, PM_META_NVS_KEY) == NULL);

    CHECK(pm_vault_setup(&vault, "MasterPass1!", 12) == PM_OK);
    CHECK(pm_vault_is_unlocked(&vault));
    CHECK(env.pbkdf2_calls == 1);
    CHECK(env.encrypt_calls == 1);
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK);
    CHECK(initialized);
    fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    CHECK(meta != NULL);
    CHECK(meta && meta->len == PM_META_BLOB_LEN);
    CHECK(meta && meta->data[0] == 'P' && meta->data[1] == 'M');
    CHECK(!kv_contains_text(&env, "MasterPass1!"));
    CHECK(pm_vault_setup(&vault, "MasterPass1!", 12) == PM_ERR_ALREADY_INITIALIZED);

    pm_vault_lock(&vault);
    CHECK(!pm_vault_is_unlocked(&vault));
    for (size_t i = 0; i < PM_KEY_LEN; i++) {
        CHECK(vault.vault_key[i] == 0);
    }

    int kdf_before = env.pbkdf2_calls;
    CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    CHECK(env.pbkdf2_calls == kdf_before + 1);
    CHECK(vault.lockout.consecutive_failures == 1);
    CHECK(!pm_vault_is_unlocked(&vault));
    for (size_t i = 0; i < PM_KEY_LEN; i++) {
        CHECK(vault.vault_key[i] == 0);
    }

    CHECK(pm_vault_unlock(&vault, "MasterPass1!", 12) == PM_OK);
    CHECK(vault.lockout.consecutive_failures == 0);
    CHECK(pm_vault_is_unlocked(&vault));

    /* Unsupported / malformed local password is rejected without KDF or failure. */
    pm_vault_lock(&vault);
    kdf_before = env.pbkdf2_calls;
    CHECK(pm_vault_unlock(&vault, "short", 5) == PM_ERR_LOCAL_PASSWORD);
    CHECK(env.pbkdf2_calls == kdf_before);
    CHECK(vault.lockout.consecutive_failures == 0);

    printf("PASS vault setup, wrong-password rejection and locking\n");
}

static void test_vault_records(void)
{
    test_env_t env;
    pm_vault_t vault;
    const char *local = "MasterPass1!";
    make_unlocked_vault(&env, &vault, 0x33334444u, local);

    uint8_t id = 0;
    CHECK(pm_vault_add(&vault, "", 0, "Password1!", 10, &id) == PM_ERR_NAME);
    CHECK(pm_vault_add(&vault, "Site", 4, "short", 5, &id) == PM_ERR_PASSWORD);
    CHECK(pm_vault_add(&vault, "Site", 4, "Has space1", 10, &id) == PM_ERR_PASSWORD);
    CHECK(kv_get(&env, "r01") == NULL);

    const char *name1 = "MyBankAccount";
    const char *pw1 = "Zq9!Vx2#Lm7$";
    const size_t name1_len = strlen(name1);
    const size_t pw1_len = strlen(pw1);
    CHECK(pm_vault_add(&vault, name1, name1_len, pw1, pw1_len, &id) == PM_OK);
    CHECK(id == 1);
    fake_kv_entry_t *r01 = kv_get(&env, "r01");
    CHECK(r01 != NULL);
    CHECK(r01 && r01->len == PM_RECORD_CIPHER_OFFSET(name1_len) + pw1_len + PM_TAG_LEN);
    CHECK(r01 && r01->data[0] == 'P' && r01->data[1] == 'R');
    CHECK(r01 && r01->data[2] == PM_RECORD_FORMAT_VERSION && r01->data[3] == 1);
    CHECK(r01 && r01->data[4] == name1_len);
    CHECK(r01 && memcmp(&r01->data[PM_RECORD_NAME_OFFSET], name1, name1_len) == 0);
    uint8_t nonce1[PM_NONCE_LEN];
    if (r01) {
        memcpy(nonce1, &r01->data[PM_RECORD_NONCE_OFFSET(name1_len)], PM_NONCE_LEN);
    }
    /* Names are plaintext metadata in NVS, passwords and local password are not. */
    CHECK(kv_contains_text(&env, name1));
    CHECK(!kv_contains_text(&env, pw1));
    CHECK(!kv_contains_text(&env, local));

    const char *name2 = "Mail";
    const char *pw2 = "Another1!Pass";
    const size_t name2_len = strlen(name2);
    const size_t pw2_len = strlen(pw2);
    CHECK(pm_vault_add(&vault, name2, name2_len, pw2, pw2_len, &id) == PM_OK);
    CHECK(id == 2);
    fake_kv_entry_t *r02 = kv_get(&env, "r02");
    CHECK(r02 != NULL);
    CHECK(r02 && r02->data[4] == name2_len);
    CHECK(r02 && memcmp(&r02->data[PM_RECORD_NAME_OFFSET], name2, name2_len) == 0);
    CHECK(r02 && memcmp(nonce1, &r02->data[PM_RECORD_NONCE_OFFSET(name2_len)],
                        PM_NONCE_LEN) != 0);
    CHECK(kv_contains_text(&env, name2));
    CHECK(!kv_contains_text(&env, pw2));

    bool exists = false;
    CHECK(pm_vault_exists(&vault, 0, &exists) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_exists(&vault, 1, &exists) == PM_OK && exists);
    CHECK(pm_vault_exists(&vault, 3, &exists) == PM_OK && !exists);

    /* Locked vault still lists names/get_name without invoking decryption. */
    pm_vault_lock(&vault);
    int decrypt_before = env.decrypt_calls;
    char name[PM_NAME_MAX_LEN + 1];
    char pw[PM_PASSWORD_MAX_LEN + 1];
    size_t name_len = 0;
    size_t pw_len = 0;
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_UNLOCKED);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    CHECK(pm_vault_delete(&vault, 1) == PM_ERR_NOT_UNLOCKED);
    CHECK(pm_vault_get_name(&vault, 1, name, sizeof(name), &name_len) == PM_OK);
    CHECK(name_len == name1_len);
    CHECK(strcmp(name, name1) == 0);
    CHECK(pm_vault_get_name(&vault, 2, name, sizeof(name), &name_len) == PM_OK);
    CHECK(name_len == name2_len);
    CHECK(strcmp(name, name2) == 0);
    fill_chars(name, 8, 'X');
    CHECK(pm_vault_get_name(&vault, 1, name, 2, &name_len) == PM_ERR_BUFFER_TOO_SMALL);
    CHECK(name[0] == '\0');
    CHECK(name_len == 0);
    CHECK(pm_vault_get_name(&vault, 7, name, sizeof(name), &name_len) == PM_ERR_NOT_FOUND);
    CHECK(name[0] == '\0');
    CHECK(pm_vault_get_name(&vault, 0, name, sizeof(name), &name_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_get_name(&vault, 1, NULL, sizeof(name), &name_len) == PM_ERR_INVALID_ARG);

    pm_entry_t entries[PM_ID_MAX];
    memset(entries, 'N', sizeof(entries));
    size_t count = 99;
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, &count) == PM_OK);
    CHECK(count == 2);
    CHECK(entries[0].id == 1 && strcmp(entries[0].name, name1) == 0);
    CHECK(entries[1].id == 2 && strcmp(entries[1].name, name2) == 0);
    count = 99;
    CHECK(pm_vault_list(&vault, entries, 1, &count) == PM_ERR_BUFFER_TOO_SMALL);
    CHECK(count == 0);
    CHECK(entries[0].name[0] == '\0');
    CHECK(pm_vault_list(&vault, NULL, PM_ID_MAX, &count) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, NULL) == PM_ERR_INVALID_ARG);
    CHECK(env.decrypt_calls == decrypt_before);

    /* Unlocked vault decrypts only passwords. */
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(pw_len == pw1_len);
    CHECK(strcmp(pw, pw1) == 0);
    CHECK(pw[pw_len] == '\0');

    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, pw1_len, &pw_len) == PM_ERR_BUFFER_TOO_SMALL);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);

    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 2, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, pw2) == 0);
    CHECK(pw_len == pw2_len);

    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 7, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_FOUND);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    CHECK(pm_vault_decrypt(&vault, 0, pw, sizeof(pw), &pw_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_decrypt(&vault, 100, pw, sizeof(pw), &pw_len) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_decrypt(&vault, 1, NULL, 0, NULL) == PM_ERR_INVALID_ARG);

    CHECK(pm_vault_delete(&vault, 0) == PM_ERR_INVALID_ARG);
    CHECK(pm_vault_delete(&vault, 3) == PM_ERR_NOT_FOUND);
    CHECK(pm_vault_delete(&vault, 1) == PM_OK);
    CHECK(kv_get(&env, "r01") == NULL);
    CHECK(kv_get(&env, PM_META_NVS_KEY) != NULL);
    CHECK(pm_vault_exists(&vault, 1, &exists) == PM_OK && !exists);
    CHECK(pm_vault_exists(&vault, 2, &exists) == PM_OK && exists);

    count = 99;
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, &count) == PM_OK);
    CHECK(count == 1);
    CHECK(entries[0].id == 2 && strcmp(entries[0].name, name2) == 0);

    /* After delete, lowest free ID is reused; deletion and add require unlock. */
    pm_vault_lock(&vault);
    CHECK(pm_vault_add(&vault, "Locked", 6, "NewPass12!", 10, &id) == PM_ERR_NOT_UNLOCKED);
    count = 99;
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, &count) == PM_OK);
    CHECK(count == 1);
    CHECK(entries[0].id == 2 && strcmp(entries[0].name, name2) == 0);
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    CHECK(pm_vault_add(&vault, "Replacement", 11, "NewPass12!", 10, &id) == PM_OK);
    CHECK(id == 1);
    CHECK(kv_get(&env, "r01") != NULL);
    CHECK(pm_vault_delete(&vault, 2) == PM_OK);
    CHECK(pm_vault_add(&vault, "Replacement2", 12, "NewPass13!", 10, &id) == PM_OK);
    CHECK(id == 2);

    printf("PASS plaintext name list while locked, password decrypt/delete and ID reuse\n");
}

static void test_vault_full(void)
{
    test_env_t env;
    pm_vault_t vault;
    make_unlocked_vault(&env, &vault, 0x55556666u, "MasterPass1!");

    uint8_t id = 0;
    for (uint32_t i = 1; i <= PM_ID_MAX; i++) {
        char name[PM_NAME_MAX_LEN + 1];
        int n = snprintf(name, sizeof(name), "Site %u", (unsigned)i);
        CHECK(n > 0);
        CHECK(pm_vault_add(&vault, name, strlen(name), "Password1!", 10, &id) == PM_OK);
        CHECK(id == (uint8_t)i);
    }
    int writes_before = env.write_calls;
    CHECK(pm_vault_add(&vault, "Overflow", 8, "Password1!", 10, &id) == PM_ERR_FULL);
    CHECK(env.write_calls == writes_before);
    CHECK(kv_get(&env, "r99") != NULL);

    CHECK(pm_vault_delete(&vault, 50) == PM_OK);
    CHECK(pm_vault_add(&vault, "Reused", 6, "Password1!", 10, &id) == PM_OK);
    CHECK(id == 50);

    printf("PASS vault capacity limit and free-ID reuse\n");
}

static void test_vault_auth_lockout_and_reboot(void)
{
    test_env_t env;
    pm_vault_t vault;
    const char *local = "MasterPass1!";
    env_reset(&env, 0x77778888u);
    pm_vault_ops_t ops = make_ops(&env);
    CHECK(pm_vault_init(&vault, &ops) == PM_OK);
    CHECK(pm_vault_setup(&vault, local, strlen(local)) == PM_OK);
    uint8_t id = 0;
    CHECK(pm_vault_add(&vault, "Site", 4, "StoredPass1!", 12, &id) == PM_OK);
    CHECK(id == 1);
    pm_vault_lock(&vault);

    env.now_ms = 20000;
    CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    char pw[PM_PASSWORD_MAX_LEN + 1];
    size_t pw_len = 99;
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_UNLOCKED);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    for (uint32_t i = 1; i < PM_LOCKOUT_THRESHOLD; i++) {
        CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    }
    CHECK(vault.lockout.locked);
    CHECK(pm_vault_lockout_remaining_s(&vault) == 60);
    int kdf_calls = env.pbkdf2_calls;
    int decrypt_calls = env.decrypt_calls;

    /* Attempts while locked never call KDF or GCM, even with the right password. */
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_LOCKED);
    CHECK(env.pbkdf2_calls == kdf_calls);
    CHECK(env.decrypt_calls == decrypt_calls);
    CHECK(!pm_vault_is_unlocked(&vault));

    env.now_ms = 20000u + 59999u;
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_LOCKED);
    CHECK(env.pbkdf2_calls == kdf_calls);

    env.now_ms = 20000u + 60000u;
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    CHECK(env.pbkdf2_calls == kdf_calls + 1);
    CHECK(!vault.lockout.locked);
    CHECK(vault.lockout.consecutive_failures == 0);

    /* Failure after expiry escalates to 120 s. */
    pm_vault_lock(&vault);
    for (uint32_t i = 0; i < PM_LOCKOUT_THRESHOLD; i++) {
        env.now_ms += 1;
        CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    }
    CHECK(pm_vault_lockout_remaining_s(&vault) == 60);
    env.now_ms += 60000;
    CHECK(pm_vault_unlock(&vault, "WrongPass1!", 11) == PM_ERR_AUTH);
    CHECK(pm_vault_lockout_remaining_s(&vault) == 120);
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_LOCKED);

    /* Simulated reboot: lockout state is in RAM only, vault records persist. */
    env.now_ms += 1000;
    pm_vault_t rebooted;
    CHECK(pm_vault_init(&rebooted, &ops) == PM_OK);
    bool initialized = false;
    CHECK(pm_vault_probe(&rebooted, &initialized) == PM_OK && initialized);
    CHECK(pm_vault_lockout_remaining_s(&rebooted) == 0);
    CHECK(pm_vault_unlock(&rebooted, local, strlen(local)) == PM_OK);
    uint8_t new_id = 0;
    CHECK(pm_vault_add(&rebooted, "AfterReboot", 11, "RebootPass1!", 12, &new_id) == PM_OK);
    CHECK(new_id == 2);
    pm_vault_lock(&rebooted);
    char name[PM_NAME_MAX_LEN + 1];
    size_t name_len = 0;
    CHECK(pm_vault_get_name(&rebooted, 2, name, sizeof(name), &name_len) == PM_OK);
    CHECK(strcmp(name, "AfterReboot") == 0);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&rebooted, 2, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_UNLOCKED);
    CHECK(pw[0] == '\0');
    CHECK(pm_vault_unlock(&rebooted, local, strlen(local)) == PM_OK);
    CHECK(pm_vault_decrypt(&rebooted, 2, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, "RebootPass1!") == 0);
    pw_len = 0;
    CHECK(pm_vault_decrypt(&rebooted, 1, pw, sizeof(pw), &pw_len) == PM_OK);
    CHECK(strcmp(pw, "StoredPass1!") == 0);

    printf("PASS lockout enforcement, no crypto while locked, reboot persistence\n");
}

static bool bytes_are_zero(const void *buf, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)buf;
    for (size_t i = 0; i < len; i++) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

static void test_output_job_state(void)
{
    pm_output_job_t job;
    pm_output_job_init(&job);
    CHECK(job.state == PM_OUTPUT_IDLE);
    CHECK(job.result == PM_ERR_OUTPUT);
    CHECK(job.password_len == 0);
    CHECK(bytes_are_zero(job.password, sizeof(job.password)));
    CHECK(!pm_output_job_is_typing(&job));

    const char *pw1 = "S3cr3t!Pass";
    const char *pw2 = "SecondPass1!";
    const char *pw3 = "ThirdPass1!";
    size_t pw1_len = strlen(pw1);
    size_t pw2_len = strlen(pw2);
    size_t pw3_len = strlen(pw3);

    /* Validation, callback availability and target readiness reject before start. */
    CHECK(pm_output_job_try_start(&job, "short", 5, true, true) == PM_ERR_PASSWORD);
    CHECK(pm_output_job_try_start(&job, NULL, 0, true, true) == PM_ERR_INVALID_ARG);
    CHECK(pm_output_job_try_start(NULL, pw1, pw1_len, true, true) == PM_ERR_INVALID_ARG);
    CHECK(pm_output_job_try_start(&job, pw1, pw1_len, false, true) == PM_ERR_OUTPUT);
    CHECK(pm_output_job_try_start(&job, pw1, pw1_len, true, false) == PM_ERR_OUTPUT);
    CHECK(job.state == PM_OUTPUT_IDLE);
    CHECK(job.password_len == 0);
    CHECK(bytes_are_zero(job.password, sizeof(job.password)));

    /* Accepted job owns a copy of the password, and a second request is busy
     * without overwriting the active job. */
    CHECK(pm_output_job_try_start(&job, pw1, pw1_len, true, true) == PM_OK);
    CHECK(job.state == PM_OUTPUT_TYPING);
    CHECK(pm_output_job_is_typing(&job));
    CHECK(job.password_len == pw1_len);
    CHECK(memcmp(job.password, pw1, pw1_len) == 0);
    CHECK(job.password[pw1_len] == '\0');
    CHECK(pm_output_job_try_start(&job, pw2, pw2_len, true, true) == PM_ERR_BUSY);
    CHECK(job.state == PM_OUTPUT_TYPING);
    CHECK(job.password_len == pw1_len);
    CHECK(memcmp(job.password, pw1, pw1_len) == 0);

    /* Worker takes payload into its own buffer; the job-owned copy is wiped. */
    char worker[PM_PASSWORD_MAX_LEN + 1];
    memset(worker, 'Y', sizeof(worker));
    size_t worker_len = 99;
    CHECK(!pm_output_job_take_payload(&job, worker, pw1_len, &worker_len));
    CHECK(worker_len == 0);
    CHECK(job.password_len == pw1_len);
    CHECK(memcmp(job.password, pw1, pw1_len) == 0);
    CHECK(!pm_output_job_take_payload(&job, NULL, sizeof(worker), &worker_len));
    CHECK(!pm_output_job_take_payload(&job, worker, sizeof(worker), NULL));
    CHECK(pm_output_job_take_payload(&job, worker, sizeof(worker), &worker_len));
    CHECK(worker_len == pw1_len);
    CHECK(strcmp(worker, pw1) == 0);
    CHECK(job.password_len == 0);
    CHECK(bytes_are_zero(job.password, sizeof(job.password)));
    CHECK(job.state == PM_OUTPUT_TYPING);
    memset(worker, 'Y', sizeof(worker));
    CHECK(!pm_output_job_take_payload(&job, worker, sizeof(worker), &worker_len));

    /* Callback failure/timeout result propagates and clears job state/buffer. */
    CHECK(pm_output_job_complete(&job, PM_ERR_OUTPUT));
    CHECK(job.state == PM_OUTPUT_FAILED);
    CHECK(job.result == PM_ERR_OUTPUT);
    CHECK(!pm_output_job_is_typing(&job));
    CHECK(job.password_len == 0);
    CHECK(bytes_are_zero(job.password, sizeof(job.password)));
    CHECK(!pm_output_job_complete(&job, PM_OK));
    CHECK(job.state == PM_OUTPUT_FAILED);
    CHECK(job.result == PM_ERR_OUTPUT);

    /* Single-flight releases after failure: retry starts, and a successful
     * completion propagates PM_OK with no stale password copy. */
    CHECK(pm_output_job_try_start(&job, pw2, pw2_len, true, true) == PM_OK);
    CHECK(pm_output_job_is_typing(&job));
    CHECK(strcmp(job.password, pw2) == 0);
    CHECK(pm_output_job_take_payload(&job, worker, sizeof(worker), &worker_len));
    CHECK(worker_len == pw2_len && strcmp(worker, pw2) == 0);
    CHECK(pm_output_job_complete(&job, PM_ERR_OUTPUT));
    CHECK(job.state == PM_OUTPUT_FAILED && job.result == PM_ERR_OUTPUT);

    CHECK(pm_output_job_try_start(&job, pw3, pw3_len, true, true) == PM_OK);
    CHECK(job.state == PM_OUTPUT_TYPING);
    CHECK(pm_output_job_try_start(&job, pw1, pw1_len, true, true) == PM_ERR_BUSY);
    CHECK(pm_output_job_take_payload(&job, worker, sizeof(worker), &worker_len));
    CHECK(worker_len == pw3_len && strcmp(worker, pw3) == 0);
    CHECK(pm_output_job_complete(&job, PM_OK));
    CHECK(job.state == PM_OUTPUT_SUCCESS);
    CHECK(job.result == PM_OK);
    CHECK(!pm_output_job_is_typing(&job));
    CHECK(job.password_len == 0);
    CHECK(bytes_are_zero(job.password, sizeof(job.password)));

    /* A fresh request after success is allowed; init also wipes any stored copy. */
    CHECK(pm_output_job_try_start(&job, pw1, pw1_len, true, true) == PM_OK);
    CHECK(strcmp(job.password, pw1) == 0);
    pm_output_job_init(&job);
    CHECK(job.state == PM_OUTPUT_IDLE);
    CHECK(job.result == PM_ERR_OUTPUT);
    CHECK(job.password_len == 0);
    CHECK(bytes_are_zero(job.password, sizeof(job.password)));
    pm_output_job_init(NULL);
    CHECK(!pm_output_job_is_typing(NULL));
    CHECK(!pm_output_job_take_payload(NULL, worker, sizeof(worker), &worker_len));
    CHECK(!pm_output_job_complete(NULL, PM_OK));

    pm_secure_zero(worker, sizeof(worker));
    printf("PASS async output job single-flight, retry, result and buffer wipe seams\n");
}

/* ------------------------------------------------------------------------- */
/* Corruption / tamper resistance                                            */
/* ------------------------------------------------------------------------- */

static void test_vault_corruption(void)
{
    test_env_t env;
    pm_vault_t vault;
    const char *local = "MasterPass1!";
    make_unlocked_vault(&env, &vault, 0x9999AAAAu, local);
    uint8_t id = 0;
    CHECK(pm_vault_add(&vault, "GitHub", 6, "S3cr3t!Pass", 11, &id) == PM_OK);
    CHECK(id == 1);

    fake_kv_entry_t *record = kv_get(&env, "r01");
    fake_kv_entry_t *meta = kv_get(&env, PM_META_NVS_KEY);
    CHECK(record != NULL);
    CHECK(meta != NULL);
    if (!record || !meta) {
        return;
    }
    uint8_t record_copy[FAKE_KV_DATA_MAX];
    size_t record_len = record->len;
    memcpy(record_copy, record->data, record_len);
    uint8_t meta_copy[FAKE_KV_DATA_MAX];
    size_t meta_len = meta->len;
    memcpy(meta_copy, meta->data, meta_len);
    const size_t rec_name_len = 6;
    const size_t cipher_off = PM_RECORD_CIPHER_OFFSET(rec_name_len);

    char name[PM_NAME_MAX_LEN + 1];
    char pw[PM_PASSWORD_MAX_LEN + 1];
    size_t name_len = 0;
    size_t pw_len = 99;

    /* Tampered tag and ciphertext fail authentication with no plaintext output. */
    record->data[record_len - 1u] ^= 0x01u;
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    CHECK(pm_vault_get_name(&vault, 1, name, sizeof(name), &name_len) == PM_OK);
    CHECK(strcmp(name, "GitHub") == 0);
    memcpy(record->data, record_copy, record_len);

    record->data[cipher_off] ^= 0x80u;
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    memcpy(record->data, record_copy, record_len);

    /* A valid-looking tampered name is visible as plaintext metadata, including
     * in the locked list, but is bound as AAD and fails password decryption. */
    record->data[PM_RECORD_NAME_OFFSET] = 'X';
    CHECK(pm_vault_get_name(&vault, 1, name, sizeof(name), &name_len) == PM_OK);
    CHECK(strcmp(name, "XitHub") == 0);
    pm_vault_lock(&vault);
    pm_entry_t entries[PM_ID_MAX];
    memset(entries, 'N', sizeof(entries));
    size_t count = 99;
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, &count) == PM_OK);
    CHECK(count == 1);
    CHECK(entries[0].id == 1 && strcmp(entries[0].name, "XitHub") == 0);
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_UNLOCKED);
    CHECK(pw[0] == '\0');
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    memcpy(record->data, record_copy, record_len);

    /* Corrupt name bytes/lengths fail parsing, wipe list output and block decrypt. */
    record->data[PM_RECORD_NAME_OFFSET] = 0x7f;
    CHECK(pm_vault_get_name(&vault, 1, name, sizeof(name), &name_len) == PM_ERR_CORRUPT);
    CHECK(name[0] == '\0');
    CHECK(name_len == 0);
    memset(entries, 'N', sizeof(entries));
    count = 99;
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, &count) == PM_ERR_CORRUPT);
    CHECK(count == 0);
    CHECK(entries[0].name[0] == '\0');
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    pm_vault_lock(&vault);
    memset(entries, 'N', sizeof(entries));
    count = 99;
    CHECK(pm_vault_list(&vault, entries, PM_ID_MAX, &count) == PM_ERR_CORRUPT);
    CHECK(count == 0);
    CHECK(entries[0].name[0] == '\0');
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);
    memcpy(record->data, record_copy, record_len);

    record->data[4] = 0;
    CHECK(pm_vault_get_name(&vault, 1, name, sizeof(name), &name_len) == PM_ERR_CORRUPT);
    memcpy(record->data, record_copy, record_len);
    record->data[4] = PM_NAME_MAX_LEN + 1u;
    CHECK(pm_vault_get_name(&vault, 1, name, sizeof(name), &name_len) == PM_ERR_CORRUPT);
    memcpy(record->data, record_copy, record_len);

    /* Tampered header ID/magic, truncation and extension are rejected. */
    record->data[3] = 2;
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    CHECK(pm_vault_decrypt(&vault, 2, pw, sizeof(pw), &pw_len) == PM_ERR_NOT_FOUND);
    CHECK(pw[0] == '\0');
    memcpy(record->data, record_copy, record_len);

    record->data[0] = 'X';
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    memcpy(record->data, record_copy, record_len);

    record->len = record_len - 1u;
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    record->len = record_len + 1u;
    record->data[record_len] = 0;
    CHECK(pm_vault_decrypt(&vault, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    record->len = record_len;
    memcpy(record->data, record_copy, record_len);

    /* Same-vault copy of r01->r02 with the header ID patched to 2 must fail:
     * the record ID is bound into the GCM AAD. */
    uint8_t copied[FAKE_KV_DATA_MAX];
    memcpy(copied, record_copy, record_len);
    copied[3] = 2;
    CHECK(fake_kv_write(&env, "r02", copied, record_len) == 0);
    fill_chars(pw, 16, 'Y');
    CHECK(pm_vault_decrypt(&vault, 2, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
    CHECK(pw[0] == '\0');
    CHECK(pw_len == 0);
    CHECK(pm_vault_get_name(&vault, 2, name, sizeof(name), &name_len) == PM_OK);
    CHECK(strcmp(name, "GitHub") == 0);
    CHECK(fake_kv_erase(&env, "r02") == 0);

    /* Metadata GCM authentication failure (tampered tag/salt) is an auth failure. */
    pm_vault_lock(&vault);
    meta->data[PM_META_TAG_OFFSET] ^= 0x01u;
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_AUTH);
    CHECK(vault.lockout.consecutive_failures == 1);
    CHECK(!pm_vault_is_unlocked(&vault));
    memcpy(meta->data, meta_copy, meta_len);
    pm_lockout_record_success(&vault.lockout);

    meta->data[PM_META_SALT_OFFSET] ^= 0x01u;
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_AUTH);
    CHECK(!pm_vault_is_unlocked(&vault));
    memcpy(meta->data, meta_copy, meta_len);
    pm_lockout_record_success(&vault.lockout);

    /* Structurally invalid metadata is reported as corruption. */
    bool initialized = false;
    meta->len = meta_len - 1u;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_ERR_CORRUPT);
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_ERR_CORRUPT);
    meta->len = meta_len;
    meta->data[0] = 'X';
    CHECK(pm_vault_probe(&vault, &initialized) == PM_ERR_CORRUPT);
    memcpy(meta->data, meta_copy, meta_len);
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && initialized);
    CHECK(pm_vault_unlock(&vault, local, strlen(local)) == PM_OK);

    /* A record copied into a different vault (different local password salt/key)
     * must not decrypt its password; its plaintext name remains metadata only. */
    test_env_t env2;
    pm_vault_t vault2;
    make_unlocked_vault(&env2, &vault2, 0xBBBBCCCCu, local);
    uint8_t id2 = 0;
    CHECK(pm_vault_add(&vault2, "Other", 5, "OtherPass1!", 11, &id2) == PM_OK);
    fake_kv_entry_t *other = kv_get(&env2, "r01");
    CHECK(other != NULL);
    if (other) {
        memcpy(other->data, record_copy, record_len);
        other->len = record_len;
        fill_chars(pw, 16, 'Y');
        CHECK(pm_vault_decrypt(&vault2, 1, pw, sizeof(pw), &pw_len) == PM_ERR_CORRUPT);
        CHECK(pw[0] == '\0');
        CHECK(pw_len == 0);
    }

    printf("PASS corruption, name AAD tamper, ciphertext auth and cross-vault rejection\n");
}

static void test_vault_storage_and_crypto_failures(void)
{
    test_env_t env;
    env_reset(&env, 0xDDDDEEEEu);
    env.fail_write = true;
    pm_vault_ops_t ops = make_ops(&env);
    pm_vault_t vault;
    CHECK(pm_vault_init(&vault, &ops) == PM_OK);
    CHECK(pm_vault_setup(&vault, "MasterPass1!", 12) == PM_ERR_STORAGE);
    CHECK(!pm_vault_is_unlocked(&vault));
    bool initialized = true;
    CHECK(pm_vault_probe(&vault, &initialized) == PM_OK && !initialized);

    env.fail_write = false;
    env.fail_pbkdf2 = true;
    CHECK(pm_vault_setup(&vault, "MasterPass1!", 12) == PM_ERR_CRYPTO);
    CHECK(kv_get(&env, PM_META_NVS_KEY) == NULL);
    env.fail_pbkdf2 = false;

    env.fail_encrypt = true;
    CHECK(pm_vault_setup(&vault, "MasterPass1!", 12) == PM_ERR_CRYPTO);
    CHECK(kv_get(&env, PM_META_NVS_KEY) == NULL);
    env.fail_encrypt = false;

    CHECK(pm_vault_setup(&vault, "MasterPass1!", 12) == PM_OK);
    env.fail_write = true;
    uint8_t id = 0;
    CHECK(pm_vault_add(&vault, "Site", 4, "Password1!", 10, &id) == PM_ERR_STORAGE);
    CHECK(kv_get(&env, "r01") == NULL);
    bool exists = true;
    CHECK(pm_vault_exists(&vault, 1, &exists) == PM_OK);
    CHECK(!exists);
    env.fail_write = false;

    printf("PASS storage and crypto error handling\n");
}

int main(void)
{
    test_validation();
    test_generation();
    test_generation_charset_masks();
    test_manual_password_rules();
    test_id_allocation();
    test_record_name_metadata_aad();
    test_meta_and_record_blobs();
    test_lockout_policy();
    test_vault_setup_and_auth();
    test_vault_records();
    test_vault_full();
    test_vault_auth_lockout_and_reboot();
    test_output_job_state();
    test_vault_corruption();
    test_vault_storage_and_crypto_failures();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All password manager tests passed\n");
    return 0;
}
