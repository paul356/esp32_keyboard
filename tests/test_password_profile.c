/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Deterministic host profiling harness for the password vault crypto path.
 * Uses real mbedTLS AES-256-GCM/PBKDF2 and an in-memory NVS stand-in with
 * call counters. It measures host software performance only; it is not a
 * device measurement. No plaintext passwords or keys are printed.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

#include "password_crypto.h"
#include "password_policy.h"
#include "password_vault.h"

#define PROF_SAMPLES        25u
#define PROF_WARMUP         2u
#define PROF_ITERATIONS     20000u
#define PROF_BASE_RECORDS   8u
#define PROF_KV_MAX_ENTRIES 128
#define PROF_KV_DATA_MAX    256
#define PROF_KV_KEY_MAX     16

static const char *const PROF_LOCAL_PASS = "MasterPass1!";
static const size_t PROF_LOCAL_PASS_LEN = 12u;
static const char *const PROF_BASE_PASS = "BasePass12!";
static const size_t PROF_BASE_PASS_LEN = 11u;
static const char *const PROF_NEW_PASS = "NewPass123!";
static const size_t PROF_NEW_PASS_LEN = 11u;

static int failures;

#define PROF_CHECK(cond)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

typedef struct {
    char key[PROF_KV_KEY_MAX];
    uint8_t data[PROF_KV_DATA_MAX];
    size_t len;
    bool present;
} prof_kv_entry_t;

typedef struct {
    prof_kv_entry_t entries[PROF_KV_MAX_ENTRIES];
    uint32_t rng_state;
    uint64_t now_ms;
    uint32_t pbkdf2_calls;
    uint32_t kv_read_calls;
    uint32_t kv_write_calls;
    uint32_t kv_erase_calls;
    uint32_t kv_exists_calls;
    uint32_t kv_iterate_calls;
} prof_env_t;

typedef struct {
    uint32_t pbkdf2;
    uint32_t iterate;
    uint32_t read;
    uint32_t write;
    uint32_t erase;
    uint32_t exists;
} prof_counts_t;

typedef struct {
    const char *name;
    double samples[PROF_SAMPLES];
    prof_counts_t counts;
} prof_result_t;

static prof_env_t g_env;

static uint32_t rng_next(prof_env_t *env)
{
    uint32_t x = env->rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    env->rng_state = x;
    return x;
}

static void prof_random(void *ctx, uint8_t *buf, size_t len)
{
    prof_env_t *env = (prof_env_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(rng_next(env) & 0xFFu);
    }
}

static uint64_t prof_now_ms(void *ctx)
{
    return ((prof_env_t *)ctx)->now_ms;
}

static prof_kv_entry_t *kv_find(prof_env_t *env, const char *key, bool create)
{
    prof_kv_entry_t *free_slot = NULL;
    for (size_t i = 0; i < PROF_KV_MAX_ENTRIES; i++) {
        prof_kv_entry_t *entry = &env->entries[i];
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

static int prof_kv_read(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->kv_read_calls++;
    prof_kv_entry_t *entry = kv_find(env, key, false);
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

static int prof_kv_write(void *ctx, const char *key, const uint8_t *data, size_t len)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->kv_write_calls++;
    if (!key || !data || len == 0 || len > PROF_KV_DATA_MAX ||
        strlen(key) >= PROF_KV_KEY_MAX) {
        return -1;
    }
    prof_kv_entry_t *entry = kv_find(env, key, true);
    if (!entry) {
        return -1;
    }
    memcpy(entry->data, data, len);
    entry->len = len;
    entry->present = true;
    return 0;
}

static int prof_kv_erase(void *ctx, const char *key)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->kv_erase_calls++;
    prof_kv_entry_t *entry = kv_find(env, key, false);
    if (!entry || !entry->present) {
        return -1;
    }
    memset(entry->data, 0, sizeof(entry->data));
    entry->len = 0;
    entry->present = false;
    entry->key[0] = '\0';
    return 0;
}

static int prof_kv_exists(void *ctx, const char *key)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->kv_exists_calls++;
    prof_kv_entry_t *entry = kv_find(env, key, false);
    return (entry && entry->present) ? 1 : 0;
}

static int prof_kv_iterate(void *ctx,
                           int (*cb)(void *cb_ctx, const char *key),
                           void *cb_ctx)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->kv_iterate_calls++;
    for (size_t i = 0; i < PROF_KV_MAX_ENTRIES; i++) {
        if (!env->entries[i].present) {
            continue;
        }
        char key[PROF_KV_KEY_MAX];
        memcpy(key, env->entries[i].key, sizeof(key));
        key[sizeof(key) - 1u] = '\0';
        int r = cb(cb_ctx, key);
        if (r != 0) {
            return (r < 0) ? -1 : 0;
        }
    }
    return 0;
}

static int stock_pbkdf2(void *ctx,
                        const char *password, size_t password_len,
                        const uint8_t *salt, size_t salt_len,
                        uint32_t iterations,
                        uint8_t *out, size_t out_len)
{
    (void)ctx;
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                           (const unsigned char *)password, password_len,
                                           salt, salt_len,
                                           (unsigned int)iterations,
                                           (uint32_t)out_len,
                                           out);
    return rc == 0 ? 0 : -1;
}

static int profile_pbkdf2(void *ctx,
                          const char *password, size_t password_len,
                          const uint8_t *salt, size_t salt_len,
                          uint32_t iterations,
                          uint8_t *out, size_t out_len)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->pbkdf2_calls++;
    return pm_crypto_pbkdf2_sha256(NULL, password, password_len, salt, salt_len,
                                   iterations, out, out_len);
}

static int profile_pbkdf2_stock(void *ctx,
                                const char *password, size_t password_len,
                                const uint8_t *salt, size_t salt_len,
                                uint32_t iterations,
                                uint8_t *out, size_t out_len)
{
    prof_env_t *env = (prof_env_t *)ctx;
    env->pbkdf2_calls++;
    return stock_pbkdf2(NULL, password, password_len, salt, salt_len,
                        iterations, out, out_len);
}

static pm_vault_ops_t profile_ops(bool stock)
{
    pm_vault_ops_t ops = {
        .ctx = &g_env,
        .pbkdf2_sha256 = stock ? profile_pbkdf2_stock : profile_pbkdf2,
        .aes_gcm_encrypt = pm_crypto_aes_gcm_encrypt,
        .aes_gcm_decrypt = pm_crypto_aes_gcm_decrypt,
        .random_bytes = prof_random,
        .now_ms = prof_now_ms,
        .kv_read = prof_kv_read,
        .kv_write = prof_kv_write,
        .kv_erase = prof_kv_erase,
        .kv_exists = prof_kv_exists,
        .kv_iterate = prof_kv_iterate,
    };
    return ops;
}

static void env_init(uint32_t seed)
{
    memset(&g_env, 0, sizeof(g_env));
    g_env.rng_state = seed ? seed : 1u;
    g_env.now_ms = 1000u;
}

static void env_reset_counts(void)
{
    g_env.pbkdf2_calls = 0;
    g_env.kv_read_calls = 0;
    g_env.kv_write_calls = 0;
    g_env.kv_erase_calls = 0;
    g_env.kv_exists_calls = 0;
    g_env.kv_iterate_calls = 0;
}

static prof_counts_t env_counts(void)
{
    prof_counts_t c = {
        .pbkdf2 = g_env.pbkdf2_calls,
        .iterate = g_env.kv_iterate_calls,
        .read = g_env.kv_read_calls,
        .write = g_env.kv_write_calls,
        .erase = g_env.kv_erase_calls,
        .exists = g_env.kv_exists_calls,
    };
    return c;
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static void sort_samples(double *samples, size_t count)
{
    for (size_t i = 1; i < count; i++) {
        double key = samples[i];
        size_t j = i;
        while (j > 0 && samples[j - 1] > key) {
            samples[j] = samples[j - 1];
            j--;
        }
        samples[j] = key;
    }
}

static void result_init(prof_result_t *r, const char *name)
{
    memset(r, 0, sizeof(*r));
    r->name = name;
}

static pm_status_t init_vault(pm_vault_t *vault, bool stock, uint32_t seed)
{
    env_init(seed);
    pm_vault_ops_t ops = profile_ops(stock);
    return pm_vault_init(vault, &ops);
}

static void prepare_populated_vault(pm_vault_t *vault, bool stock, uint32_t seed)
{
    PROF_CHECK(init_vault(vault, stock, seed) == PM_OK);
    PROF_CHECK(pm_vault_setup(vault, PROF_LOCAL_PASS, PROF_LOCAL_PASS_LEN) == PM_OK);
    for (unsigned i = 0; i < PROF_BASE_RECORDS; i++) {
        char name[16];
        snprintf(name, sizeof(name), "base%02u", i);
        PROF_CHECK(pm_vault_add(vault, name, strlen(name),
                                PROF_BASE_PASS, PROF_BASE_PASS_LEN) == PM_OK);
    }
}

static void measure_pbkdf2(bool stock, prof_result_t *r)
{
    uint8_t salt[PM_SALT_LEN];
    uint8_t out[PM_KEY_LEN];
    for (size_t i = 0; i < sizeof(salt); i++) {
        salt[i] = (uint8_t)(0xA5u + i * 3u);
    }
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        memset(out, 0, sizeof(out));
        double t0 = now_ms();
        int rc = stock
                     ? stock_pbkdf2(NULL, PROF_LOCAL_PASS, PROF_LOCAL_PASS_LEN,
                                    salt, sizeof(salt), PROF_ITERATIONS,
                                    out, sizeof(out))
                     : pm_crypto_pbkdf2_sha256(NULL, PROF_LOCAL_PASS,
                                               PROF_LOCAL_PASS_LEN,
                                               salt, sizeof(salt),
                                               PROF_ITERATIONS, out, sizeof(out));
        double dt = now_ms() - t0;
        PROF_CHECK(rc == 0);
        if (i >= 0) {
            r->samples[i] = dt;
        }
        pm_secure_zero(out, sizeof(out));
    }
}

static void measure_setup(bool stock, prof_result_t *r)
{
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        pm_vault_t vault;
        PROF_CHECK(init_vault(&vault, stock, 0x1000u + (uint32_t)(i + 4)) == PM_OK);
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_setup(&vault, PROF_LOCAL_PASS, PROF_LOCAL_PASS_LEN);
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        pm_vault_lock(&vault);
    }
}

static void measure_unlock(bool stock, prof_result_t *r)
{
    pm_vault_t vault;
    PROF_CHECK(init_vault(&vault, stock, 0x2000u) == PM_OK);
    PROF_CHECK(pm_vault_setup(&vault, PROF_LOCAL_PASS, PROF_LOCAL_PASS_LEN) == PM_OK);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        pm_vault_lock(&vault);
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_unlock(&vault, PROF_LOCAL_PASS, PROF_LOCAL_PASS_LEN);
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
    }
    pm_vault_lock(&vault);
}

static void measure_add_record(prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3000u);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        char name[16];
        snprintf(name, sizeof(name), "rec%03d", i + 100);
        size_t name_len = strlen(name);
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_add(&vault, name, name_len,
                                      PROF_NEW_PASS, PROF_NEW_PASS_LEN);
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        PROF_CHECK(pm_vault_delete(&vault, name, name_len) == PM_OK);
    }
    pm_vault_lock(&vault);
}

static void measure_gui_add_flow(bool double_precheck, prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3100u);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        char name[16];
        snprintf(name, sizeof(name), "gui%03d", i + 100);
        size_t name_len = strlen(name);
        env_reset_counts();
        double t0 = now_ms();
        bool exists = false;
        pm_status_t st = pm_vault_exists(&vault, name, name_len, &exists);
        if (st == PM_OK && double_precheck) {
            st = pm_vault_exists(&vault, name, name_len, &exists);
        }
        if (st == PM_OK && !exists) {
            st = pm_vault_add(&vault, name, name_len,
                              PROF_NEW_PASS, PROF_NEW_PASS_LEN);
        }
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        PROF_CHECK(pm_vault_delete(&vault, name, name_len) == PM_OK);
    }
    pm_vault_lock(&vault);
}

static void measure_update_replace(prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3200u);
    pm_vault_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    PROF_CHECK(pm_vault_manage_lookup(&vault, "base00", 6, &ref) == PM_OK);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                                NULL, 0,
                                                PROF_NEW_PASS, PROF_NEW_PASS_LEN);
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
    }
    pm_vault_lock(&vault);
}

static void measure_update_rename(prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3300u);
    PROF_CHECK(pm_vault_add(&vault, "rn0", 3,
                            PROF_BASE_PASS, PROF_BASE_PASS_LEN) == PM_OK);
    bool at_zero = true;
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        const char *cur = at_zero ? "rn0" : "rn1";
        const char *nxt = at_zero ? "rn1" : "rn0";
        pm_vault_ref_t ref;
        memset(&ref, 0, sizeof(ref));
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_manage_lookup(&vault, cur, strlen(cur), &ref);
        if (st == PM_OK) {
            st = pm_vault_manage_update(&vault, vault.vault_key, &ref,
                                        nxt, strlen(nxt), NULL, 0);
        }
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        at_zero = !at_zero;
    }
    pm_vault_lock(&vault);
}

static void measure_delete_record(prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3400u);
    PROF_CHECK(pm_vault_add(&vault, "del0", 4,
                            PROF_BASE_PASS, PROF_BASE_PASS_LEN) == PM_OK);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_delete(&vault, "del0", 4);
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        PROF_CHECK(pm_vault_add(&vault, "del0", 4,
                                PROF_BASE_PASS, PROF_BASE_PASS_LEN) == PM_OK);
    }
    pm_vault_lock(&vault);
}

static void measure_record_decrypt(prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3500u);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        char out[PM_PASSWORD_MAX_LEN + 1];
        size_t out_len = 0;
        memset(out, 0, sizeof(out));
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_decrypt(&vault, "base00", 6, out, sizeof(out), &out_len);
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK && out_len == PROF_BASE_PASS_LEN);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        pm_secure_zero(out, sizeof(out));
    }
    pm_vault_lock(&vault);
}

static void measure_output_queue(prof_result_t *r)
{
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        pm_output_job_t job;
        pm_output_job_init(&job);
        env_reset_counts();
        double t0 = now_ms();
        bool ok = pm_output_job_try_start(&job, PROF_NEW_PASS, PROF_NEW_PASS_LEN,
                                          true, true) == PM_OK;
        double dt = now_ms() - t0;
        PROF_CHECK(ok && pm_output_job_is_typing(&job));
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        pm_output_job_init(&job);
    }
}

static void measure_input_workflow(prof_result_t *r)
{
    pm_vault_t vault;
    prepare_populated_vault(&vault, false, 0x3600u);
    for (int i = -(int)PROF_WARMUP; i < (int)PROF_SAMPLES; i++) {
        pm_vault_lock(&vault);
        char out[PM_PASSWORD_MAX_LEN + 1];
        size_t out_len = 0;
        memset(out, 0, sizeof(out));
        pm_output_job_t job;
        pm_output_job_init(&job);
        env_reset_counts();
        double t0 = now_ms();
        pm_status_t st = pm_vault_unlock(&vault, PROF_LOCAL_PASS, PROF_LOCAL_PASS_LEN);
        if (st == PM_OK) {
            st = pm_vault_decrypt(&vault, "base00", 6, out, sizeof(out), &out_len);
        }
        bool queued = (st == PM_OK) &&
                      pm_output_job_try_start(&job, out, out_len, true, true) == PM_OK;
        double dt = now_ms() - t0;
        PROF_CHECK(st == PM_OK && queued);
        if (i >= 0) {
            r->samples[i] = dt;
            if (i == 0) {
                r->counts = env_counts();
            }
        }
        pm_secure_zero(out, sizeof(out));
        pm_output_job_init(&job);
    }
    pm_vault_lock(&vault);
}

static void report_results(const prof_result_t *results, size_t count)
{
    printf("timings (host, N=%u, warmup=%u discarded):\n", PROF_SAMPLES, PROF_WARMUP);
    printf("%-26s %8s %12s %12s\n", "operation", "N", "median_ms", "p95_ms");
    for (size_t i = 0; i < count; i++) {
        double sorted[PROF_SAMPLES];
        memcpy(sorted, results[i].samples, sizeof(sorted));
        sort_samples(sorted, PROF_SAMPLES);
        double median = sorted[PROF_SAMPLES / 2u];
        if ((PROF_SAMPLES % 2u) == 0u) {
            median = (sorted[PROF_SAMPLES / 2u - 1u] + sorted[PROF_SAMPLES / 2u]) / 2.0;
        }
        size_t rank = (PROF_SAMPLES * 95u + 99u) / 100u;
        if (rank == 0u) {
            rank = 1u;
        }
        if (rank > PROF_SAMPLES) {
            rank = PROF_SAMPLES;
        }
        double p95 = sorted[rank - 1u];
        printf("%-26s %8u %12.3f %12.3f\n",
               results[i].name, PROF_SAMPLES, median, p95);
    }

    printf("\ncall and NVS counts per operation (first measured sample):\n");
    printf("%-26s %6s %7s %5s %5s %5s %6s\n",
           "operation", "pbkdf2", "iterate", "read", "write", "erase", "exists");
    for (size_t i = 0; i < count; i++) {
        const prof_counts_t *c = &results[i].counts;
        printf("%-26s %6u %7u %5u %5u %5u %6u\n",
               results[i].name, c->pbkdf2, c->iterate, c->read,
               c->write, c->erase, c->exists);
    }
}

int main(void)
{
    prof_result_t results[16];
    size_t count = 0;

    printf("password profile: host mbedTLS software SHA-256, iterations=%u "
           "salt_len=%u key_len=%u base_records=%u\n",
           PROF_ITERATIONS, PM_SALT_LEN, PM_KEY_LEN, PROF_BASE_RECORDS);
    printf("host-only measurements (no device hardware); secrets are never printed\n\n");

    result_init(&results[count], "pbkdf2_stock_20k");
    measure_pbkdf2(true, &results[count++]);
    result_init(&results[count], "pbkdf2_optimized_20k");
    measure_pbkdf2(false, &results[count++]);
    result_init(&results[count], "setup_local_stock");
    measure_setup(true, &results[count++]);
    result_init(&results[count], "setup_local_optimized");
    measure_setup(false, &results[count++]);
    result_init(&results[count], "unlock_stock");
    measure_unlock(true, &results[count++]);
    result_init(&results[count], "unlock_optimized");
    measure_unlock(false, &results[count++]);
    result_init(&results[count], "add_record");
    measure_add_record(&results[count++]);
    result_init(&results[count], "gui_add_double_precheck");
    measure_gui_add_flow(true, &results[count++]);
    result_init(&results[count], "gui_add_single_precheck");
    measure_gui_add_flow(false, &results[count++]);
    result_init(&results[count], "update_record_replace");
    measure_update_replace(&results[count++]);
    result_init(&results[count], "admin_update_rename");
    measure_update_rename(&results[count++]);
    result_init(&results[count], "delete_record");
    measure_delete_record(&results[count++]);
    result_init(&results[count], "record_decrypt");
    measure_record_decrypt(&results[count++]);
    result_init(&results[count], "output_queue");
    measure_output_queue(&results[count++]);
    result_init(&results[count], "input_password_workflow");
    measure_input_workflow(&results[count++]);

    report_results(results, count);

    if (failures != 0) {
        fprintf(stderr, "%d profiling check(s) failed\n", failures);
        return 1;
    }
    printf("\nAll password profile checks passed\n");
    return 0;
}
