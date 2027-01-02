/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure FIDO store: namespace layout/isolation, first-init
 * ordering/power-loss recovery, fail-closed corruption handling, counter
 * bound policy/reboots/exhaustion and reset.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_attest.h"
#include "fido_common.h"
#include "fido_crypto.h"
#include "fido_keyhandle.h"
#include "fido_store.h"
#include "fido_u2f.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

#define FAKE_MAX_ENTRIES 64
#define FAKE_MAX_DATA 1024
#define FAKE_NS_LEN 16
#define FAKE_KEY_LEN 16
#define FAKE_LOG_MAX 128

typedef struct {
    bool used;
    char ns[16];
    char key[16];
    uint8_t data[1024];
    size_t len;
} fake_entry_t;

static fake_entry_t s_committed[FAKE_MAX_ENTRIES];
static fake_entry_t s_working[FAKE_MAX_ENTRIES];
static int s_set_calls;
static int s_commit_calls;
static int s_fail_set_at;
static int s_fail_commit_at;
static int s_fault_err = FIDO_ERR_IO;
static char s_log[FAKE_LOG_MAX][32];
static int s_log_count;

static void log_op(const char *op, const char *key)
{
    if (s_log_count >= FAKE_LOG_MAX) {
        return;
    }
    if (key != NULL) {
        snprintf(s_log[s_log_count], sizeof(s_log[0]), "%s:%s", op, key);
    } else {
        snprintf(s_log[s_log_count], sizeof(s_log[0]), "%s", op);
    }
    s_log_count++;
}

static int find_entry(fake_entry_t *arr, const char *ns, const char *key)
{
    for (int i = 0; i < FAKE_MAX_ENTRIES; i++) {
        if (arr[i].used && strcmp(arr[i].ns, ns) == 0 &&
            strcmp(arr[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

static bool fake_put_committed(const char *ns, const char *key,
                               const uint8_t *data, size_t len)
{
    int idx = find_entry(s_committed, ns, key);
    if (idx < 0) {
        for (int i = 0; i < FAKE_MAX_ENTRIES; i++) {
            if (!s_committed[i].used) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0 || len > sizeof(s_committed[idx].data)) {
        return false;
    }
    memset(&s_committed[idx], 0, sizeof(s_committed[idx]));
    s_committed[idx].used = true;
    snprintf(s_committed[idx].ns, sizeof(s_committed[idx].ns), "%s", ns);
    snprintf(s_committed[idx].key, sizeof(s_committed[idx].key), "%s", key);
    if (len > 0u) {
        memcpy(s_committed[idx].data, data, len);
    }
    s_committed[idx].len = len;
    memcpy(s_working, s_committed, sizeof(s_committed));
    return true;
}

static bool fake_read_committed(const char *ns, const char *key, uint8_t *buf,
                                size_t cap, size_t *len)
{
    int idx = find_entry(s_committed, ns, key);
    if (idx < 0) {
        return false;
    }
    if (s_committed[idx].len > cap) {
        return false;
    }
    if (buf != NULL && s_committed[idx].len > 0u) {
        memcpy(buf, s_committed[idx].data, s_committed[idx].len);
    }
    if (len != NULL) {
        *len = s_committed[idx].len;
    }
    return true;
}

static void fake_remove_committed(const char *ns, const char *key)
{
    int idx = find_entry(s_committed, ns, key);
    if (idx >= 0) {
        s_committed[idx].used = false;
        memcpy(s_working, s_committed, sizeof(s_committed));
    }
}

static void fake_seed_other_namespaces(void)
{
    static const uint8_t pw[] = {1, 2, 3, 4, 5};
    static const uint8_t km[] = {9, 8, 7};
    static const uint8_t ble[] = {0xAA, 0xBB};
    static const uint8_t wifi[] = {0xCC, 0xDD, 0xEE};
    (void)fake_put_committed("pwvault", "record1", pw, sizeof(pw));
    (void)fake_put_committed("keymap", "layout0", km, sizeof(km));
    (void)fake_put_committed("ble", "bonds", ble, sizeof(ble));
    (void)fake_put_committed("wifi", "cfg", wifi, sizeof(wifi));
}

static void fake_reset(void)
{
    memset(s_committed, 0, sizeof(s_committed));
    memset(s_working, 0, sizeof(s_working));
    memset(s_log, 0, sizeof(s_log));
    s_log_count = 0;
    s_set_calls = 0;
    s_commit_calls = 0;
    s_fail_set_at = 0;
    s_fail_commit_at = 0;
    s_fault_err = FIDO_ERR_IO;
    fake_seed_other_namespaces();
}

static void fake_sync_working(void)
{
    memcpy(s_working, s_committed, sizeof(s_committed));
}

static int fake_get_blob(void *ctx, const char *key, uint8_t *buf, size_t cap,
                         size_t *len)
{
    (void)ctx;
    int idx = find_entry(s_committed, "fido", key);
    if (idx < 0) {
        return FIDO_ERR_NOT_FOUND;
    }
    if (s_committed[idx].len > cap) {
        return FIDO_ERR_FULL;
    }
    if (buf != NULL && s_committed[idx].len > 0u) {
        memcpy(buf, s_committed[idx].data, s_committed[idx].len);
    }
    *len = s_committed[idx].len;
    return FIDO_OK;
}

static int fake_set_blob(void *ctx, const char *key, const uint8_t *data,
                         size_t len)
{
    (void)ctx;
    s_set_calls++;
    log_op("set", key);
    if (s_fail_set_at > 0 && s_set_calls == s_fail_set_at) {
        return s_fault_err;
    }
    int idx = find_entry(s_working, "fido", key);
    if (idx < 0) {
        for (int i = 0; i < FAKE_MAX_ENTRIES; i++) {
            if (!s_working[i].used) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0 || len > sizeof(s_working[idx].data)) {
        return FIDO_ERR_FULL;
    }
    bool was_used = s_working[idx].used;
    char old_ns[FAKE_NS_LEN] = {0};
    char old_key[FAKE_KEY_LEN] = {0};
    if (was_used) {
        memcpy(old_ns, s_working[idx].ns, sizeof(old_ns));
        memcpy(old_key, s_working[idx].key, sizeof(old_key));
    }
    memset(&s_working[idx], 0, sizeof(s_working[idx]));
    s_working[idx].used = true;
    snprintf(s_working[idx].ns, sizeof(s_working[idx].ns), "%s", "fido");
    snprintf(s_working[idx].key, sizeof(s_working[idx].key), "%s", key);
    if (len > 0u && data != NULL) {
        memcpy(s_working[idx].data, data, len);
    }
    s_working[idx].len = len;
    (void)was_used;
    (void)old_ns;
    (void)old_key;
    return FIDO_OK;
}

static int fake_erase_all(void *ctx)
{
    (void)ctx;
    log_op("erase_all", NULL);
    for (int i = 0; i < FAKE_MAX_ENTRIES; i++) {
        if (s_working[i].used && strcmp(s_working[i].ns, "fido") == 0) {
            s_working[i].used = false;
        }
    }
    return FIDO_OK;
}

static int fake_commit(void *ctx)
{
    (void)ctx;
    s_commit_calls++;
    log_op("commit", NULL);
    if (s_fail_commit_at > 0 && s_commit_calls == s_fail_commit_at) {
        /* Failed commit discards staged writes/erases. */
        fake_sync_working();
        return s_fault_err;
    }
    memcpy(s_committed, s_working, sizeof(s_committed));
    return FIDO_OK;
}

static const fido_store_ops_t FAKE_OPS = {
    .ctx = NULL,
    .get_blob = fake_get_blob,
    .set_blob = fake_set_blob,
    .erase_all = fake_erase_all,
    .commit = fake_commit,
};

typedef struct {
    uint32_t state;
} test_rng_t;

static int test_rng_cb(void *ctx, uint8_t *out, size_t len)
{
    test_rng_t *rng = (test_rng_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        rng->state = rng->state * 1664525u + 1013904223u;
        out[i] = (uint8_t)(rng->state >> 24);
    }
    return 0;
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t test_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static void build_meta_blob(uint8_t meta[FIDO_META_SIZE],
                            const uint8_t master[32], uint8_t flags)
{
    memset(meta, 0, FIDO_META_SIZE);
    meta[0] = FIDO_META_MAGIC_0;
    meta[1] = FIDO_META_MAGIC_1;
    meta[2] = FIDO_META_MAGIC_2;
    meta[3] = FIDO_META_MAGIC_3;
    meta[4] = FIDO_META_VERSION;
    meta[5] = flags;
    meta[6] = FIDO_META_HANDLE_VERSION;
    meta[7] = FIDO_META_ATTEST_VERSION;
    memcpy(meta + 8, master, 32u);
    uint32_t crc = test_crc32(meta, 40u);
    meta[40] = (uint8_t)crc;
    meta[41] = (uint8_t)(crc >> 8);
    meta[42] = (uint8_t)(crc >> 16);
    meta[43] = (uint8_t)(crc >> 24);
}

static bool read_fido_blob(const char *key, uint8_t *buf, size_t cap,
                           size_t *len)
{
    return fake_read_committed("fido", key, buf, cap, len);
}

static bool read_ctr_bound(uint32_t *bound)
{
    uint8_t ctr[FIDO_CTR_SIZE];
    size_t len = 0;
    if (!read_fido_blob(FIDO_NVS_KEY_CTR, ctr, sizeof(ctr), &len) ||
        len != FIDO_CTR_SIZE) {
        return false;
    }
    *bound = read_le32(ctr + 8);
    return true;
}

static void write_ctr_bound(uint32_t bound)
{
    uint8_t ctr[FIDO_CTR_SIZE] = {0};
    ctr[0] = FIDO_CTR_MAGIC_0;
    ctr[1] = FIDO_CTR_MAGIC_1;
    ctr[2] = FIDO_CTR_MAGIC_2;
    ctr[3] = FIDO_CTR_MAGIC_3;
    ctr[4] = FIDO_CTR_VERSION;
    ctr[8] = (uint8_t)bound;
    ctr[9] = (uint8_t)(bound >> 8);
    ctr[10] = (uint8_t)(bound >> 16);
    ctr[11] = (uint8_t)(bound >> 24);
    (void)fake_put_committed("fido", FIDO_NVS_KEY_CTR, ctr, sizeof(ctr));
}

static void make_rng(test_rng_t *state, fido_rng_t *rng, uint32_t seed)
{
    state->state = seed;
    rng->fn = test_rng_cb;
    rng->ctx = state;
}

static int init_fresh_store(fido_store_t *store, test_rng_t *rng_state,
                            fido_rng_t *rng, uint32_t seed)
{
    fake_reset();
    make_rng(rng_state, rng, seed);
    memset(store, 0, sizeof(*store));
    return fido_store_init(store, &FAKE_OPS, rng);
}

static void check_other_namespaces_intact(void)
{
    uint8_t buf[16];
    size_t len = 0;
    static const uint8_t pw[] = {1, 2, 3, 4, 5};
    static const uint8_t km[] = {9, 8, 7};
    static const uint8_t ble[] = {0xAA, 0xBB};
    static const uint8_t wifi[] = {0xCC, 0xDD, 0xEE};
    CHECK(fake_read_committed("pwvault", "record1", buf, sizeof(buf), &len));
    CHECK(len == sizeof(pw) && memcmp(buf, pw, sizeof(pw)) == 0);
    CHECK(fake_read_committed("keymap", "layout0", buf, sizeof(buf), &len));
    CHECK(len == sizeof(km) && memcmp(buf, km, sizeof(km)) == 0);
    CHECK(fake_read_committed("ble", "bonds", buf, sizeof(buf), &len));
    CHECK(len == sizeof(ble) && memcmp(buf, ble, sizeof(ble)) == 0);
    CHECK(fake_read_committed("wifi", "cfg", buf, sizeof(buf), &len));
    CHECK(len == sizeof(wifi) && memcmp(buf, wifi, sizeof(wifi)) == 0);
}

static void test_first_init_and_order(void)
{
    fido_store_t store;
    test_rng_t rng_state;
    fido_rng_t rng;
    CHECK(init_fresh_store(&store, &rng_state, &rng, 0x12345678u) == FIDO_OK);
    CHECK(store.storage_ok);
    CHECK(store.initialized);
    CHECK(store.enabled);
    CHECK(store.att_cert_len > 0u &&
          store.att_cert_len <= FIDO_ATT_CERT_MAX);
    CHECK(fido_store_counter_value(&store) == 0u);

    /* Exact first-init ordering: att_key, att_cert, ctr then meta last, each
     * write committed. */
    CHECK(s_log_count == 8);
    CHECK(strcmp(s_log[0], "set:att_key") == 0);
    CHECK(strcmp(s_log[1], "commit") == 0);
    CHECK(strcmp(s_log[2], "set:att_cert") == 0);
    CHECK(strcmp(s_log[3], "commit") == 0);
    CHECK(strcmp(s_log[4], "set:ctr") == 0);
    CHECK(strcmp(s_log[5], "commit") == 0);
    CHECK(strcmp(s_log[6], "set:meta") == 0);
    CHECK(strcmp(s_log[7], "commit") == 0);

    uint32_t bound = 0;
    CHECK(read_ctr_bound(&bound));
    CHECK(bound == 256u);

    uint8_t meta[128];
    size_t meta_len = 0;
    CHECK(read_fido_blob(FIDO_NVS_KEY_META, meta, sizeof(meta), &meta_len));
    CHECK(meta_len == FIDO_META_SIZE);
    CHECK(meta[0] == 'F' && meta[1] == 'I' && meta[2] == 'D' && meta[3] == 'M');
    CHECK(meta[4] == FIDO_META_VERSION);
    CHECK((meta[5] & FIDO_META_FLAG_INITIALIZED) != 0);
    CHECK((meta[5] & FIDO_META_FLAG_ENABLED) != 0);
    CHECK(meta[6] == FIDO_META_HANDLE_VERSION);
    CHECK(meta[7] == FIDO_META_ATTEST_VERSION);

    uint8_t key[FIDO_ATT_KEY_SIZE];
    size_t key_len = 0;
    CHECK(read_fido_blob(FIDO_NVS_KEY_ATT_KEY, key, sizeof(key), &key_len));
    CHECK(key_len == FIDO_ATT_KEY_SIZE);
    uint8_t cert[FIDO_ATT_CERT_MAX];
    size_t cert_len = 0;
    CHECK(read_fido_blob(FIDO_NVS_KEY_ATT_CERT, cert, sizeof(cert), &cert_len));
    CHECK(cert_len == store.att_cert_len);
    check_other_namespaces_intact();
}

static void test_first_init_power_loss(void)
{
    /* Fail each of the 4 set_blob writes and 4 commits, then verify the next
     * init overwrites orphaned blobs cleanly. */
    for (int kind = 0; kind < 2; kind++) {
        for (int nth = 1; nth <= 4; nth++) {
            fake_reset();
            test_rng_t rng_state;
            fido_rng_t rng;
            make_rng(&rng_state, &rng, 0x2000u + (uint32_t)(kind * 10 + nth));
            if (kind == 0) {
                s_fail_set_at = nth;
                s_fault_err = FIDO_ERR_FULL;
            } else {
                s_fail_commit_at = nth;
                s_fault_err = FIDO_ERR_IO;
            }
            fido_store_t store;
            memset(&store, 0, sizeof(store));
            int rc = fido_store_init(&store, &FAKE_OPS, &rng);
            CHECK(rc != FIDO_OK);
            CHECK(!store.storage_ok);
            CHECK(!store.initialized);

            /* Power loss before meta commit must never leave an initialized
             * meta pointing at missing/corrupt blobs. */
            uint8_t probe[FIDO_ATT_CERT_MAX];
            size_t probe_len = 0;
            CHECK(!read_fido_blob(FIDO_NVS_KEY_META, probe, sizeof(probe),
                                  &probe_len));

            s_fail_set_at = 0;
            s_fail_commit_at = 0;
            fake_sync_working();
            memset(&store, 0, sizeof(store));
            rc = fido_store_init(&store, &FAKE_OPS, &rng);
            CHECK(rc == FIDO_OK);
            CHECK(store.storage_ok && store.initialized && store.enabled);
            CHECK(fido_store_counter_value(&store) == 0u);
            check_other_namespaces_intact();
        }
    }

    /* Valid meta with the initialized flag clear (magic/version/flags/CRC
     * all valid) is treated as an incomplete first init: orphaned blobs are
     * overwritten with a fresh identity and the meta is committed initialized. */
    fake_reset();
    {
        uint8_t meta[FIDO_META_SIZE];
        uint8_t old_master[32];
        memset(old_master, 0x5A, sizeof(old_master));
        build_meta_blob(meta, old_master, FIDO_META_FLAG_ENABLED);
        uint8_t orphan_key[FIDO_ATT_KEY_SIZE];
        memset(orphan_key, 0x11, sizeof(orphan_key));
        uint8_t orphan_ctr[FIDO_CTR_SIZE];
        memset(orphan_ctr, 0x22, sizeof(orphan_ctr));
        CHECK(fake_put_committed("fido", FIDO_NVS_KEY_ATT_KEY, orphan_key,
                                 sizeof(orphan_key)));
        CHECK(fake_put_committed("fido", FIDO_NVS_KEY_CTR, orphan_ctr,
                                 sizeof(orphan_ctr)));
        CHECK(fake_put_committed("fido", FIDO_NVS_KEY_META, meta,
                                 sizeof(meta)));

        test_rng_t rng_state;
        fido_rng_t rng;
        make_rng(&rng_state, &rng, 0x5555u);
        fido_store_t store;
        memset(&store, 0, sizeof(store));
        CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
        CHECK(store.storage_ok && store.initialized && store.enabled);
        CHECK(memcmp(store.master_key, old_master, sizeof(old_master)) != 0);
        CHECK(store.att_cert_len > 0u &&
              store.att_cert_len <= FIDO_ATT_CERT_MAX);
        CHECK(fido_store_counter_value(&store) == 0u);
        /* Fresh first-init writes all four blobs in order. */
        CHECK(s_log_count == 8);
        CHECK(strcmp(s_log[0], "set:att_key") == 0 &&
              strcmp(s_log[2], "set:att_cert") == 0 &&
              strcmp(s_log[4], "set:ctr") == 0 &&
              strcmp(s_log[6], "set:meta") == 0);

        uint8_t stored_meta[FIDO_META_SIZE];
        size_t stored_len = 0;
        CHECK(read_fido_blob(FIDO_NVS_KEY_META, stored_meta,
                             sizeof(stored_meta), &stored_len));
        CHECK(stored_len == FIDO_META_SIZE);
        CHECK((stored_meta[5] & FIDO_META_FLAG_INITIALIZED) != 0);
        CHECK((stored_meta[5] & FIDO_META_FLAG_ENABLED) != 0);
        CHECK(memcmp(stored_meta + 8, store.master_key, 32u) == 0);
        CHECK(memcmp(stored_meta + 8, old_master, 32u) != 0);

        uint8_t stored_key[FIDO_ATT_KEY_SIZE];
        CHECK(read_fido_blob(FIDO_NVS_KEY_ATT_KEY, stored_key,
                             sizeof(stored_key), &stored_len));
        CHECK(stored_len == FIDO_ATT_KEY_SIZE);
        CHECK(memcmp(stored_key, store.att_key, sizeof(stored_key)) == 0);
        CHECK(memcmp(stored_key, orphan_key, sizeof(stored_key)) != 0);
        uint32_t bound = 0;
        CHECK(read_ctr_bound(&bound) && bound == FIDO_CTR_WINDOW);
        check_other_namespaces_intact();
    }

    /* Separate corrupt all-zero meta (bad magic/CRC) must fail closed without
     * regenerating or overwriting anything. */
    fake_reset();
    {
        uint8_t meta[FIDO_META_SIZE] = {0};
        CHECK(fake_put_committed("fido", FIDO_NVS_KEY_META, meta,
                                 sizeof(meta)));
        test_rng_t rng_state;
        fido_rng_t rng;
        make_rng(&rng_state, &rng, 0x5556u);
        fido_store_t store;
        memset(&store, 0, sizeof(store));
        CHECK(fido_store_init(&store, &FAKE_OPS, &rng) != FIDO_OK);
        CHECK(!store.storage_ok);
        CHECK(s_set_calls == 0 && s_commit_calls == 0);
    }
}

static void test_corruption_fail_closed(void)
{
    static const char *const keys[] = {
        FIDO_NVS_KEY_META, FIDO_NVS_KEY_CTR, FIDO_NVS_KEY_ATT_KEY,
        FIDO_NVS_KEY_ATT_CERT,
    };
    for (size_t k = 0; k < 4; k++) {
        /* Missing required blob (meta missing = first-init is tested
         * separately and is allowed). */
        if (strcmp(keys[k], FIDO_NVS_KEY_META) != 0) {
            fake_reset();
            test_rng_t rng_state;
            fido_rng_t rng;
            make_rng(&rng_state, &rng, 0x7777u);
            fido_store_t store;
            memset(&store, 0, sizeof(store));
            CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
            fake_remove_committed("fido", keys[k]);
            memset(&store, 0, sizeof(store));
            int rc = fido_store_init(&store, &FAKE_OPS, &rng);
            CHECK(rc == FIDO_ERR_NOT_FOUND);
            CHECK(!store.storage_ok && !store.initialized);
        }

        /* Missing meta with orphaned blobs: treated as incomplete first init
         * and rewritten cleanly. */
        if (strcmp(keys[k], FIDO_NVS_KEY_META) == 0) {
            fake_reset();
            test_rng_t rng_state;
            fido_rng_t rng;
            make_rng(&rng_state, &rng, 0x7777u);
            fido_store_t store;
            memset(&store, 0, sizeof(store));
            CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
            fake_remove_committed("fido", FIDO_NVS_KEY_META);
            memset(&store, 0, sizeof(store));
            CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
            CHECK(store.storage_ok);
        }
    }

    /* Single-byte corruption of each stored blob fails closed without
     * rewriting/regenerating the identity. */
    for (size_t k = 0; k < 4; k++) {
        fake_reset();
        test_rng_t rng_state;
        fido_rng_t rng;
        make_rng(&rng_state, &rng, 0x8888u + (uint32_t)k);
        fido_store_t store;
        memset(&store, 0, sizeof(store));
        CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
        uint8_t blob[1024];
        size_t len = 0;
        CHECK(read_fido_blob(keys[k], blob, sizeof(blob), &len));
        int64_t orig_len = (int64_t)len;
        int set_before = s_set_calls;
        int commit_before = s_commit_calls;

        /* Corrupt one data byte (ctr LSB becomes unaligned; other blobs
         * fail CRC/GCM/DER validation). */
        size_t off = strcmp(keys[k], FIDO_NVS_KEY_CTR) == 0
                         ? 8u
                         : (len > 10u ? 10u : 0u);
        blob[off] ^= 0x01u;
        CHECK(fake_put_committed("fido", keys[k], blob, len));
        memset(&store, 0, sizeof(store));
        int rc = fido_store_init(&store, &FAKE_OPS, &rng);
        CHECK(rc != FIDO_OK);
        CHECK(!store.storage_ok && !store.initialized);
        CHECK(s_set_calls == set_before && s_commit_calls == commit_before);

        /* Restore original content; truncation/short blob fails too. */
        fake_reset();
        make_rng(&rng_state, &rng, 0x8888u + (uint32_t)k);
        memset(&store, 0, sizeof(store));
        CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
        CHECK(read_fido_blob(keys[k], blob, sizeof(blob), &len));
        CHECK(orig_len > 0);
        CHECK(fake_put_committed("fido", keys[k], blob, len - 1u));
        memset(&store, 0, sizeof(store));
        rc = fido_store_init(&store, &FAKE_OPS, &rng);
        CHECK(rc != FIDO_OK);
        CHECK(!store.storage_ok);

        /* Oversized att_cert/ctr/meta blob fails closed. */
        if (k == 3u) {
            uint8_t big[FIDO_ATT_CERT_MAX + 10u];
            memset(big, 0x30, sizeof(big));
            CHECK(fake_put_committed("fido", keys[k], big, sizeof(big)));
            memset(&store, 0, sizeof(store));
            CHECK(fido_store_init(&store, &FAKE_OPS, &rng) != FIDO_OK);
            CHECK(!store.storage_ok);
        }
    }

    /* Invalid ctr boundary values (unaligned, zero, wrap) fail closed. */
    static const uint32_t bad_bounds[] = {0u, 100u, 255u, 257u, 0xFFFFFF01u,
                                          0xFFFFFFFFu};
    for (size_t i = 0; i < sizeof(bad_bounds) / sizeof(bad_bounds[0]); i++) {
        fake_reset();
        test_rng_t rng_state;
        fido_rng_t rng;
        make_rng(&rng_state, &rng, 0x9999u);
        fido_store_t store;
        memset(&store, 0, sizeof(store));
        CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
        write_ctr_bound(bad_bounds[i]);
        memset(&store, 0, sizeof(store));
        CHECK(fido_store_init(&store, &FAKE_OPS, &rng) != FIDO_OK);
        CHECK(!store.storage_ok);
    }
}

static void test_counter_policy(void)
{
    fake_reset();
    test_rng_t rng_state;
    fido_rng_t rng;
    make_rng(&rng_state, &rng, 0xA1B2C3D4u);
    fido_store_t store;
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);

    uint32_t bound = 0;
    CHECK(read_ctr_bound(&bound) && bound == 256u);

    /* First boot issues 0..9 without persisting a new bound (P=256 already
     * persisted by first init). */
    for (uint32_t i = 0; i < 10u; i++) {
        uint32_t v = 0xDEADBEEFu;
        CHECK(fido_store_counter_next(&store, &v) == FIDO_OK);
        CHECK(v == i);
    }
    CHECK(fido_store_counter_value(&store) == 10u);
    CHECK(read_ctr_bound(&bound) && bound == 256u);

    /* Reboot: resumes exactly at persisted P=256 and persists P'=512 before
     * returning 256. */
    static const uint8_t pw_sentinel[] = {1, 2, 3, 4, 5};
    (void)pw_sentinel;
    uint8_t meta_before[FIDO_META_SIZE], cert_before[FIDO_ATT_CERT_MAX];
    size_t meta_len = 0, cert_len = 0;
    CHECK(read_fido_blob(FIDO_NVS_KEY_META, meta_before, sizeof(meta_before),
                         &meta_len));
    CHECK(read_fido_blob(FIDO_NVS_KEY_ATT_CERT, cert_before,
                         sizeof(cert_before), &cert_len));

    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(fido_store_counter_value(&store) == 256u);
    CHECK(read_ctr_bound(&bound) && bound == 256u);

    /* Faulting commit of the new bound returns an error, emits no value and
     * leaves the persisted bound unchanged; storage_ok goes false. */
    s_fail_commit_at = s_commit_calls + 1;
    s_fault_err = FIDO_ERR_FULL;
    uint32_t v = 0xDEADBEEFu;
    CHECK(fido_store_counter_next(&store, &v) != FIDO_OK);
    CHECK(v == 0xDEADBEEFu);
    CHECK(!store.storage_ok);
    CHECK(read_ctr_bound(&bound) && bound == 256u);
    s_fail_commit_at = 0;

    /* Reboot again after the failed reservation: still resumes at 256, then
     * persists 512 first and returns 256. */
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(fido_store_counter_value(&store) == 256u);
    v = 0;
    CHECK(fido_store_counter_next(&store, &v) == FIDO_OK);
    CHECK(v == 256u);
    CHECK(read_ctr_bound(&bound) && bound == 512u);
    for (uint32_t i = 257u; i < 262u; i++) {
        CHECK(fido_store_counter_next(&store, &v) == FIDO_OK);
        CHECK(v == i);
    }
    CHECK(fido_store_counter_value(&store) == 262u);
    CHECK(read_ctr_bound(&bound) && bound == 512u);

    /* Repeated reboot resumes at 512, never reissues below persisted P. */
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(fido_store_counter_value(&store) == 512u);
    v = 0;
    CHECK(fido_store_counter_next(&store, &v) == FIDO_OK);
    CHECK(v == 512u);
    CHECK(read_ctr_bound(&bound) && bound == 768u);

    /* Identity is preserved across reboots. */
    uint8_t meta_after[FIDO_META_SIZE], cert_after[FIDO_ATT_CERT_MAX];
    size_t meta_len2 = 0, cert_len2 = 0;
    CHECK(read_fido_blob(FIDO_NVS_KEY_META, meta_after, sizeof(meta_after),
                         &meta_len2));
    CHECK(meta_len2 == meta_len &&
          memcmp(meta_after, meta_before, meta_len) == 0);
    CHECK(read_fido_blob(FIDO_NVS_KEY_ATT_CERT, cert_after,
                         sizeof(cert_after), &cert_len2));
    CHECK(cert_len2 == cert_len &&
          memcmp(cert_after, cert_before, cert_len) == 0);

    /* Last aligned window [0xFFFFFE00, 0xFFFFFF00): issues through 0xFFFFFEFF,
     * then exhausts fail closed without wrapping or changing persisted P. */
    fake_reset();
    make_rng(&rng_state, &rng, 0xC0FFEE01u);
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    write_ctr_bound(0xFFFFFE00u);
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(fido_store_counter_value(&store) == 0xFFFFFE00u);
    uint32_t expected = 0xFFFFFE00u;
    for (uint32_t i = 0; i < 256u; i++) {
        v = 0;
        CHECK(fido_store_counter_next(&store, &v) == FIDO_OK);
        CHECK(v == expected);
        expected++;
    }
    CHECK(expected == 0xFFFFFF00u);
    CHECK(read_ctr_bound(&bound) && bound == 0xFFFFFF00u);
    int commits_before = s_commit_calls;
    v = 0xDEADBEEFu;
    CHECK(fido_store_counter_next(&store, &v) == FIDO_ERR_EXHAUSTED);
    CHECK(v == 0xDEADBEEFu);
    CHECK(store.storage_ok); /* exhaustion is not a storage write error */
    CHECK(read_ctr_bound(&bound) && bound == 0xFFFFFF00u);
    CHECK(s_commit_calls == commits_before);
    v = 0xDEADBEEFu;
    CHECK(fido_store_counter_next(&store, &v) == FIDO_ERR_EXHAUSTED);
    CHECK(v == 0xDEADBEEFu);
    CHECK(read_ctr_bound(&bound) && bound == 0xFFFFFF00u);

    /* Booting with persisted P=0xFFFFFF00 immediately exhausts, no write. */
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    commits_before = s_commit_calls;
    v = 0xDEADBEEFu;
    CHECK(fido_store_counter_next(&store, &v) == FIDO_ERR_EXHAUSTED);
    CHECK(v == 0xDEADBEEFu);
    CHECK(s_commit_calls == commits_before);
    CHECK(read_ctr_bound(&bound) && bound == 0xFFFFFF00u);

    check_other_namespaces_intact();
}

static void test_set_enabled_and_reset(void)
{
    fake_reset();
    test_rng_t rng_state;
    fido_rng_t rng;
    make_rng(&rng_state, &rng, 0x51515151u);
    fido_store_t store;
    memset(&store, 0, sizeof(store));
    CHECK(fido_store_init(&store, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(store.enabled);

    CHECK(fido_store_set_enabled(&store, false) == FIDO_OK);
    CHECK(!store.enabled);
    fido_store_t reloaded;
    memset(&reloaded, 0, sizeof(reloaded));
    CHECK(fido_store_init(&reloaded, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(reloaded.initialized && !reloaded.enabled);

    CHECK(fido_store_set_enabled(&reloaded, true) == FIDO_OK);
    CHECK(reloaded.enabled);

    /* Commit failure: returns error, persisted policy unchanged, storage_ok
     * false (fail closed). */
    s_fail_commit_at = s_commit_calls + 1;
    s_fault_err = FIDO_ERR_FULL;
    CHECK(fido_store_set_enabled(&reloaded, false) != FIDO_OK);
    CHECK(reloaded.enabled);
    CHECK(!reloaded.storage_ok);
    s_fail_commit_at = 0;
    memset(&reloaded, 0, sizeof(reloaded));
    CHECK(fido_store_init(&reloaded, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(reloaded.enabled);

    /* Prepare a key handle bound to the old master key/app. */
    uint8_t old_master[32];
    memcpy(old_master, reloaded.master_key, sizeof(old_master));
    uint8_t old_blob[FIDO_ATT_KEY_SIZE];
    memcpy(old_blob, reloaded.att_key, sizeof(old_blob));
    uint8_t old_cert[FIDO_ATT_CERT_MAX];
    uint16_t old_cert_len = reloaded.att_cert_len;
    memcpy(old_cert, reloaded.att_cert, old_cert_len);

    uint8_t app_hash[FIDO_APP_HASH_SIZE];
    CHECK(fido_u2f_openssh_app_hash(app_hash) == FIDO_OK);
    uint8_t scalar[FIDO_P256_SCALAR_SIZE];
    uint8_t pub[FIDO_P256_PUBKEY_SIZE];
    CHECK(fido_ec_keygen(scalar, pub, &rng) == FIDO_OK);
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    CHECK(fido_keyhandle_wrap(old_master, app_hash, scalar, &rng, handle) ==
          FIDO_OK);

    /* Reset only erases namespace `fido`, zeroizes RAM and reports success;
     * other namespaces are untouched. */
    CHECK(fido_store_reset(&reloaded) == FIDO_OK);
    CHECK(!reloaded.storage_ok && !reloaded.initialized);
    CHECK(reloaded.master_key[0] == 0 && reloaded.att_key[0] == 0 &&
          reloaded.att_cert[0] == 0);
    uint8_t probe[FIDO_ATT_CERT_MAX];
    size_t probe_len = 0;
    CHECK(!read_fido_blob(FIDO_NVS_KEY_META, probe, sizeof(probe),
                          &probe_len));
    CHECK(!read_fido_blob(FIDO_NVS_KEY_CTR, probe, sizeof(probe),
                          &probe_len));
    check_other_namespaces_intact();

    /* Next init creates a new identity, different master/attestation/cert,
     * restarts the counter at 0 and invalidates old handles. */
    CHECK(fido_store_init(&reloaded, &FAKE_OPS, &rng) == FIDO_OK);
    CHECK(reloaded.storage_ok && reloaded.initialized && reloaded.enabled);
    CHECK(memcmp(reloaded.master_key, old_master, sizeof(old_master)) != 0);
    CHECK(memcmp(reloaded.att_key, old_blob, sizeof(old_blob)) != 0);
    CHECK(reloaded.att_cert_len != old_cert_len ||
          memcmp(reloaded.att_cert, old_cert, old_cert_len) != 0);
    CHECK(fido_store_counter_value(&reloaded) == 0u);
    uint8_t out_scalar[32];
    CHECK(fido_keyhandle_unwrap(reloaded.master_key, app_hash, handle,
                                out_scalar) != FIDO_OK);
    CHECK(fido_attest_validate(old_cert, old_cert_len, reloaded.master_key,
                               reloaded.att_key, &rng) != FIDO_OK);

    /* Reset commit failure: returns error, committed fido data remains (the
     * fake NVS discards the staged erase), RAM is still zeroized. */
    s_fail_commit_at = s_commit_calls + 1;
    s_fault_err = FIDO_ERR_IO;
    CHECK(fido_store_reset(&reloaded) != FIDO_OK);
    CHECK(!reloaded.storage_ok && !reloaded.initialized);
    s_fail_commit_at = 0;
    CHECK(read_fido_blob(FIDO_NVS_KEY_META, probe, sizeof(probe),
                         &probe_len));
    check_other_namespaces_intact();
}

int main(void)
{
    test_first_init_and_order();
    test_first_init_power_loss();
    test_corruption_fail_closed();
    test_counter_policy();
    test_set_enabled_and_reset();
    if (failures > 0) {
        fprintf(stderr, "FIDO store tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS FIDO store/counter/reset tests\n");
    return 0;
}
