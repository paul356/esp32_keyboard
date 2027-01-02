/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure U2F service orchestration core
 * (components/fido_service/fido_service_core.c).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_common.h"
#include "fido_crypto.h"
#include "fido_service_core.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/* ------------------------------------------------------------------------- */
/* Fake NVS with write/erase/commit fault injection and status probes.       */
/* ------------------------------------------------------------------------- */

#define FAKE_KEY_COUNT 4
#define FAKE_BLOB_MAX 704u
#define IDX_META 0
#define IDX_CTR 1
#define IDX_ATT_KEY 2
#define IDX_ATT_CERT 3

static const char *const FAKE_KEYS[FAKE_KEY_COUNT] = {
    FIDO_NVS_KEY_META, FIDO_NVS_KEY_CTR, FIDO_NVS_KEY_ATT_KEY,
    FIDO_NVS_KEY_ATT_CERT,
};

typedef struct {
    bool present[FAKE_KEY_COUNT];
    uint8_t data[FAKE_KEY_COUNT][FAKE_BLOB_MAX];
    size_t len[FAKE_KEY_COUNT];
} fake_image_t;

typedef struct {
    fake_image_t committed;
    fake_image_t working;
    int fail_get_idx;
    int fail_set_idx;
    int fail_err;
    bool fail_commit;
    bool fail_erase;
    bool probe_on_get;
    bool probe_on_erase;
    bool probe_valid;
    int probe_lifecycle;
    bool probe_storage_ok;
    bool probe_enabled;
    bool probe_get_valid;
    int probe_get_lifecycle;
    bool probe_erase_valid;
    int probe_erase_lifecycle;
    int get_calls;
    int set_calls;
    int commit_calls;
    int erase_calls;
} fake_nvs_t;

static fake_nvs_t g_nvs;
static fido_service_core_t g_core;

static int fake_key_idx(const char *key)
{
    if (key == NULL) {
        return -1;
    }
    for (int i = 0; i < FAKE_KEY_COUNT; i++) {
        if (strcmp(key, FAKE_KEYS[i]) == 0) {
            return i;
        }
    }
    return -1;
}

static void fake_nvs_probe(void)
{
    fido_service_status_t status;
    fido_service_core_get_status(&g_core, &status);
    g_nvs.probe_valid = true;
    g_nvs.probe_lifecycle = (int)status.lifecycle;
    g_nvs.probe_storage_ok = status.storage_ok;
    g_nvs.probe_enabled = status.enabled;
}

static int fake_get_blob(void *ctx, const char *key, uint8_t *buf,
                         size_t cap, size_t *len)
{
    fake_nvs_t *n = (fake_nvs_t *)ctx;
    n->get_calls++;
    if (n->probe_on_get) {
        fake_nvs_probe();
        n->probe_get_valid = n->probe_valid;
        n->probe_get_lifecycle = n->probe_lifecycle;
    }
    int idx = fake_key_idx(key);
    if (idx < 0 || len == NULL) {
        return FIDO_ERR_IO;
    }
    if (n->fail_get_idx == idx) {
        return n->fail_err;
    }
    if (!n->committed.present[idx]) {
        return FIDO_ERR_NOT_FOUND;
    }
    if (n->committed.len[idx] > cap || buf == NULL) {
        return FIDO_ERR_FULL;
    }
    memcpy(buf, n->committed.data[idx], n->committed.len[idx]);
    *len = n->committed.len[idx];
    return FIDO_OK;
}

static int fake_set_blob(void *ctx, const char *key, const uint8_t *data,
                         size_t len)
{
    fake_nvs_t *n = (fake_nvs_t *)ctx;
    n->set_calls++;
    int idx = fake_key_idx(key);
    if (idx < 0 || (data == NULL && len > 0u) || len > FAKE_BLOB_MAX) {
        return FIDO_ERR_IO;
    }
    if (n->fail_set_idx == idx) {
        return n->fail_err;
    }
    n->working.present[idx] = true;
    memset(n->working.data[idx], 0, sizeof(n->working.data[idx]));
    if (len > 0u) {
        memcpy(n->working.data[idx], data, len);
    }
    n->working.len[idx] = len;
    return FIDO_OK;
}

static int fake_erase_all(void *ctx)
{
    fake_nvs_t *n = (fake_nvs_t *)ctx;
    n->erase_calls++;
    if (n->probe_on_erase) {
        fake_nvs_probe();
        n->probe_erase_valid = n->probe_valid;
        n->probe_erase_lifecycle = n->probe_lifecycle;
    }
    if (n->fail_erase) {
        return n->fail_err;
    }
    memset(n->working.present, 0, sizeof(n->working.present));
    return FIDO_OK;
}

static int fake_commit(void *ctx)
{
    fake_nvs_t *n = (fake_nvs_t *)ctx;
    n->commit_calls++;
    if (n->fail_commit) {
        n->working = n->committed;
        return n->fail_err;
    }
    n->committed = n->working;
    return FIDO_OK;
}

static const fido_store_ops_t FAKE_OPS = {
    .ctx = &g_nvs,
    .get_blob = fake_get_blob,
    .set_blob = fake_set_blob,
    .erase_all = fake_erase_all,
    .commit = fake_commit,
};

static void fake_nvs_reset(void)
{
    memset(&g_nvs, 0, sizeof(g_nvs));
    g_nvs.fail_get_idx = -1;
    g_nvs.fail_set_idx = -1;
    g_nvs.fail_err = FIDO_ERR_IO;
}

/* ------------------------------------------------------------------------- */
/* Deterministic RNG.                                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t state;
} test_rng_t;

static test_rng_t g_rng_state;

static int test_rng_cb(void *ctx, uint8_t *out, size_t len)
{
    test_rng_t *rng = (test_rng_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        rng->state = rng->state * 1664525u + 1013904223u;
        out[i] = (uint8_t)(rng->state >> 24);
    }
    return 0;
}

static fido_rng_t g_rng = {.fn = test_rng_cb, .ctx = &g_rng_state};

/* ------------------------------------------------------------------------- */
/* Fake platform: time, transport deferred state, prompt, keepalives/jobs.    */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint64_t now_us;
    bool deferred_cancelled;
    bool respond_result;
    bool keepalive_result;
    int prompt_request_rc;
    int prompt_cancel_calls;
    bool prompt_active;
    fido_service_prompt_done_fn prompt_done;
    void *prompt_done_ctx;
    uint32_t prompt_token;
    fido_service_action_t prompt_action;
    bool prompt_cancel_emits_done;
    bool prompt_cancel_done_sent;
    int deferred_respond_calls;
    uint32_t resp_cid;
    int resp_rc;
    uint8_t resp[2048];
    uint16_t resp_len;
    bool check_ssh_hash;
    uint8_t last_app_hash[FIDO_APP_HASH_SIZE];
    int keepalive_calls;
    uint32_t keepalive_cid[64];
    uint8_t keepalive_status[64];
    uint64_t keepalive_time[64];
    int report_calls;
    bool report_last_success;
    int usb_reset_calls;
    int wake_calls;
    int job_done_calls;
    int wait_calls;
    void (*on_wait)(void);
} fake_plat_t;

static fake_plat_t g_p;

static void fake_deliver_prompt(fido_service_prompt_result_t result)
{
    if (g_p.prompt_done != NULL) {
        fido_service_prompt_done_fn done = g_p.prompt_done;
        void *ctx = g_p.prompt_done_ctx;
        uint32_t token = g_p.prompt_token;
        g_p.prompt_done = NULL; /* default single delivery */
        done(ctx, token, result);
    }
}

static uint64_t fake_now_us(void *ctx)
{
    (void)ctx;
    return g_p.now_us;
}

static bool fake_deferred_cancelled(void *ctx)
{
    (void)ctx;
    return g_p.deferred_cancelled;
}

static bool fake_deferred_respond(void *ctx, uint32_t cid, int rc,
                                  const uint8_t *resp, uint16_t len)
{
    (void)ctx;
    g_p.deferred_respond_calls++;
    g_p.resp_cid = cid;
    g_p.resp_rc = rc;
    g_p.resp_len = len;
    memset(g_p.resp, 0, sizeof(g_p.resp));
    if (resp != NULL && len <= sizeof(g_p.resp)) {
        memcpy(g_p.resp, resp, len);
    }
    return g_p.respond_result;
}

static bool fake_send_keepalive(void *ctx, uint32_t cid, uint8_t status)
{
    (void)ctx;
    if (g_p.keepalive_calls < 64) {
        g_p.keepalive_cid[g_p.keepalive_calls] = cid;
        g_p.keepalive_status[g_p.keepalive_calls] = status;
        g_p.keepalive_time[g_p.keepalive_calls] = g_p.now_us;
    }
    g_p.keepalive_calls++;
    return g_p.keepalive_result;
}

static void fake_usb_reset(void *ctx)
{
    (void)ctx;
    g_p.usb_reset_calls++;
    g_p.deferred_cancelled = true;
}

static void fake_wake_worker(void *ctx)
{
    (void)ctx;
    g_p.wake_calls++;
}

static void fake_wait_for_event(void *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    g_p.wait_calls++;
    g_p.now_us += (uint64_t)timeout_ms * 1000u;
    if (g_p.on_wait != NULL) {
        g_p.on_wait();
    }
}

static int fake_prompt_request(void *ctx, uint32_t token,
                               fido_service_action_t action,
                               const uint8_t app_hash[FIDO_APP_HASH_SIZE],
                               fido_service_prompt_done_fn done, void *done_ctx)
{
    (void)ctx;
    (void)app_hash;
    static const uint8_t expected_ssh_hash[FIDO_APP_HASH_SIZE] = {
        0xe3, 0x06, 0x10, 0xe8, 0xa1, 0x62, 0x11, 0x59,
        0x60, 0xfe, 0x1e, 0xc2, 0x23, 0xe6, 0x52, 0x9c,
        0x9f, 0x4b, 0x6e, 0x80, 0x20, 0x0d, 0xcb, 0x5e,
        0x5c, 0x32, 0x1c, 0x8a, 0xf1, 0xe2, 0xb1, 0xbf,
    };
    memcpy(g_p.last_app_hash, app_hash, FIDO_APP_HASH_SIZE);
    if (g_p.check_ssh_hash) {
        CHECK(memcmp(app_hash, expected_ssh_hash, FIDO_APP_HASH_SIZE) == 0);
    }
    g_p.prompt_token = token;
    g_p.prompt_action = action;
    g_p.prompt_done = done;
    g_p.prompt_done_ctx = done_ctx;
    g_p.prompt_active = true;
    g_p.prompt_cancel_done_sent = false;
    if (g_p.prompt_request_rc != 0) {
        g_p.prompt_active = false;
        g_p.prompt_done = NULL;
        return g_p.prompt_request_rc;
    }
    return 0;
}

static void fake_prompt_cancel(void *ctx)
{
    (void)ctx;
    g_p.prompt_cancel_calls++;
    if (g_p.prompt_cancel_emits_done && !g_p.prompt_cancel_done_sent) {
        g_p.prompt_cancel_done_sent = true;
        fake_deliver_prompt(FIDO_SERVICE_PROMPT_CANCELLED);
        g_p.prompt_active = false;
    }
}

static void fake_report_outcome(void *ctx, bool success)
{
    (void)ctx;
    g_p.report_calls++;
    g_p.report_last_success = success;
}

static void fake_job_done(void *ctx)
{
    (void)ctx;
    g_p.job_done_calls++;
}

static const fido_service_core_platform_t FAKE_PLATFORM = {
    .ctx = &g_p,
    .now_us = fake_now_us,
    .deferred_cancelled = fake_deferred_cancelled,
    .deferred_respond = fake_deferred_respond,
    .send_keepalive = fake_send_keepalive,
    .usb_reset = fake_usb_reset,
    .wake_worker = fake_wake_worker,
    .prompt_request = fake_prompt_request,
    .prompt_cancel = fake_prompt_cancel,
    .report_outcome = fake_report_outcome,
    .wait_for_event = fake_wait_for_event,
    .job_done = fake_job_done,
};

/* Scripted wait hook (runs after each worker wait slice). */
enum {
    SCRIPT_NONE = 0,
    SCRIPT_PROMPT_RESULT = 1,
    SCRIPT_RESET = 2,
    SCRIPT_TRANSPORT_CANCEL = 3,
};

static struct {
    int kind;
    int trigger_wait;
    fido_service_prompt_result_t result;
    bool duplicate_done;
    bool fired;
} g_script;

static void script_reset(void)
{
    memset(&g_script, 0, sizeof(g_script));
}

static void script_hook(void)
{
    if (g_script.kind == SCRIPT_NONE || g_script.fired ||
        g_p.wait_calls < g_script.trigger_wait) {
        return;
    }
    g_script.fired = true;
    switch (g_script.kind) {
    case SCRIPT_PROMPT_RESULT: {
        if (g_p.prompt_done == NULL) {
            return;
        }
        fido_service_prompt_done_fn done = g_p.prompt_done;
        void *ctx = g_p.prompt_done_ctx;
        uint32_t token = g_p.prompt_token;
        g_p.prompt_done = NULL;
        if (g_script.duplicate_done) {
            /* Same token delivered twice: core must accept only the first. */
            fido_service_prompt_done_fn second = done;
            done(ctx, token, g_script.result);
            second(ctx, token, FIDO_SERVICE_PROMPT_CANCELLED);
        } else {
            done(ctx, token, g_script.result);
        }
        g_p.prompt_active = false;
        break;
    }
    case SCRIPT_RESET: {
        (void)fido_service_core_request_reset(&g_core);
        break;
    }
    case SCRIPT_TRANSPORT_CANCEL: {
        g_p.deferred_cancelled = true;
        break;
    }
    default:
        break;
    }
}

static void setup_core(void)
{
    fake_nvs_reset();
    memset(&g_p, 0, sizeof(g_p));
    g_p.respond_result = true;
    g_p.keepalive_result = true;
    g_p.prompt_request_rc = 0;
    g_p.check_ssh_hash = true;
    g_rng_state.state = 0x12345678u;
    script_reset();
    g_p.on_wait = script_hook;
    fido_service_core_configure(&g_core, &FAKE_OPS, &g_rng, &FAKE_PLATFORM);
}

/* ------------------------------------------------------------------------- */
/* APDU/build helpers.                                                        */
/* ------------------------------------------------------------------------- */

static const uint8_t SSH_APP[FIDO_APP_HASH_SIZE] = {
    0xe3, 0x06, 0x10, 0xe8, 0xa1, 0x62, 0x11, 0x59,
    0x60, 0xfe, 0x1e, 0xc2, 0x23, 0xe6, 0x52, 0x9c,
    0x9f, 0x4b, 0x6e, 0x80, 0x20, 0x0d, 0xcb, 0x5e,
    0x5c, 0x32, 0x1c, 0x8a, 0xf1, 0xe2, 0xb1, 0xbf,
};

static size_t build_ext_apdu(uint8_t *out, uint8_t ins, uint8_t p1,
                             uint8_t p2, const uint8_t *data, size_t len)
{
    out[0] = 0x00u;
    out[1] = ins;
    out[2] = p1;
    out[3] = p2;
    out[4] = 0x00u;
    out[5] = (uint8_t)(len >> 8);
    out[6] = (uint8_t)len;
    if (len > 0u) {
        memcpy(out + 7u, data, len);
    }
    return 7u + len;
}

static void fill_bytes(uint8_t *out, size_t len, uint8_t seed)
{
    for (size_t i = 0; i < len; i++) {
        out[i] = (uint8_t)(seed + i);
    }
}

static size_t build_register_apdu(uint8_t *out, const uint8_t *challenge)
{
    uint8_t data[64];
    memcpy(data, challenge, 32u);
    memcpy(data + 32u, SSH_APP, 32u);
    return build_ext_apdu(out, FIDO_U2F_INS_REGISTER, 0u, 0u, data,
                          sizeof(data));
}

static size_t build_auth_apdu(uint8_t *out, uint8_t p1,
                              const uint8_t *challenge,
                              const uint8_t handle[FIDO_KEY_HANDLE_SIZE])
{
    uint8_t data[129];
    memcpy(data, challenge, 32u);
    memcpy(data + 32u, SSH_APP, 32u);
    data[64] = FIDO_KEY_HANDLE_SIZE;
    memcpy(data + 65u, handle, FIDO_KEY_HANDLE_SIZE);
    return build_ext_apdu(out, FIDO_U2F_INS_AUTHENTICATE, p1, 0u, data,
                          sizeof(data));
}

static size_t build_version_apdu(uint8_t *out)
{
    out[0] = 0x00u;
    out[1] = FIDO_U2F_INS_VERSION;
    out[2] = 0x00u;
    out[3] = 0x00u;
    return 4u;
}

typedef struct {
    uint8_t b[1024];
    size_t n;
    int err;
} ct2buf_t;

static void ct2_raw(ct2buf_t *c, const uint8_t *data, size_t len)
{
    if (len > sizeof(c->b) - c->n) {
        c->err = 1;
        return;
    }
    memcpy(c->b + c->n, data, len);
    c->n += len;
}

static void ct2_head(ct2buf_t *c, uint8_t major, uint64_t v)
{
    uint8_t t[9];
    size_t n = 0u;
    if (v < 24u) {
        t[0] = (uint8_t)((major << 5) | v);
        n = 1u;
    } else if (v <= 0xFFu) {
        t[0] = (uint8_t)((major << 5) | 24u);
        t[1] = (uint8_t)v;
        n = 2u;
    } else if (v <= 0xFFFFu) {
        t[0] = (uint8_t)((major << 5) | 25u);
        t[1] = (uint8_t)(v >> 8);
        t[2] = (uint8_t)v;
        n = 3u;
    } else {
        t[0] = (uint8_t)((major << 5) | 26u);
        t[1] = (uint8_t)(v >> 24);
        t[2] = (uint8_t)(v >> 16);
        t[3] = (uint8_t)(v >> 8);
        t[4] = (uint8_t)v;
        n = 5u;
    }
    ct2_raw(c, t, n);
}

static void ct2_uint(ct2buf_t *c, uint64_t v)
{
    ct2_head(c, 0u, v);
}

static void ct2_int(ct2buf_t *c, int64_t v)
{
    if (v >= 0) {
        ct2_head(c, 0u, (uint64_t)v);
    } else {
        ct2_head(c, 1u, (uint64_t)(-(v + 1)));
    }
}

static void ct2_bytes(ct2buf_t *c, const uint8_t *data, size_t len)
{
    ct2_head(c, 2u, len);
    ct2_raw(c, data, len);
}

static void ct2_text(ct2buf_t *c, const char *text)
{
    size_t len = strlen(text);
    ct2_head(c, 3u, len);
    ct2_raw(c, (const uint8_t *)text, len);
}

static void ct2_bool(ct2buf_t *c, int value)
{
    uint8_t t = value ? 0xF5u : 0xF4u;
    ct2_raw(c, &t, 1u);
}

static void ct2_arr(ct2buf_t *c, size_t count)
{
    ct2_head(c, 4u, count);
}

static void ct2_map(ct2buf_t *c, size_t count)
{
    ct2_head(c, 5u, count);
}

static void ct2_descriptor(ct2buf_t *c, const uint8_t *id, size_t id_len)
{
    ct2_map(c, 2u);
    ct2_text(c, "id");
    ct2_bytes(c, id, id_len);
    ct2_text(c, "type");
    ct2_text(c, "public-key");
}

static const uint8_t CT2_CDH[32] = {
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
};

static void ct2_build_mc(ct2buf_t *c, const char *rp, int hmac)
{
    static const uint8_t user_id[16] = {0, 1, 2, 3, 4, 5, 6, 7,
                                        8, 9, 10, 11, 12, 13, 14, 15};
    memset(c, 0, sizeof(*c));
    ct2_uint(c, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
    ct2_map(c, hmac ? 5u : 4u);
    ct2_uint(c, 1u);
    ct2_bytes(c, CT2_CDH, sizeof(CT2_CDH));
    ct2_uint(c, 2u);
    ct2_map(c, 1u);
    ct2_text(c, "id");
    ct2_text(c, rp);
    ct2_uint(c, 3u);
    ct2_map(c, 1u);
    ct2_text(c, "id");
    ct2_bytes(c, user_id, sizeof(user_id));
    ct2_uint(c, 4u);
    ct2_arr(c, 1u);
    ct2_map(c, 2u);
    ct2_text(c, "alg");
    ct2_int(c, FIDO_CTAP2_ALG_EDDSA);
    ct2_text(c, "type");
    ct2_text(c, "public-key");
    if (hmac) {
        ct2_uint(c, 6u);
        ct2_map(c, 1u);
        ct2_text(c, "hmac-secret");
        ct2_bool(c, 1);
    }
}

static void ct2_build_ga(ct2buf_t *c, const char *rp, const uint8_t *handle,
                         size_t handle_len)
{
    memset(c, 0, sizeof(*c));
    ct2_uint(c, FIDO_CTAP2_CMD_GET_ASSERTION);
    ct2_map(c, 3u);
    ct2_uint(c, 1u);
    ct2_text(c, rp);
    ct2_uint(c, 2u);
    ct2_bytes(c, CT2_CDH, sizeof(CT2_CDH));
    ct2_uint(c, 3u);
    ct2_arr(c, 1u);
    ct2_descriptor(c, handle, handle_len);
}

static void ct2_build_ga_hmac_bad_auth(ct2buf_t *c, const char *rp,
                                       const uint8_t *handle, size_t handle_len,
                                       const uint8_t plat_pub[65])
{
    static const uint8_t salt_enc[32] = {0x11};
    static const uint8_t salt_auth[16] = {0x22};
    memset(c, 0, sizeof(*c));
    ct2_uint(c, FIDO_CTAP2_CMD_GET_ASSERTION);
    ct2_map(c, 4u);
    ct2_uint(c, 1u);
    ct2_text(c, rp);
    ct2_uint(c, 2u);
    ct2_bytes(c, CT2_CDH, sizeof(CT2_CDH));
    ct2_uint(c, 3u);
    ct2_arr(c, 1u);
    ct2_descriptor(c, handle, handle_len);
    ct2_uint(c, 4u);
    ct2_map(c, 1u);
    ct2_text(c, "hmac-secret");
    ct2_map(c, 3u);
    ct2_uint(c, 1u);
    ct2_map(c, 5u);
    ct2_uint(c, 1u);
    ct2_uint(c, 2u);
    ct2_uint(c, 3u);
    ct2_int(c, -25);
    ct2_int(c, -1);
    ct2_uint(c, 1u);
    ct2_int(c, -2);
    ct2_bytes(c, plat_pub + 1u, 32u);
    ct2_int(c, -3);
    ct2_bytes(c, plat_pub + 33u, 32u);
    ct2_uint(c, 2u);
    ct2_bytes(c, salt_enc, sizeof(salt_enc));
    ct2_uint(c, 3u);
    ct2_bytes(c, salt_auth, sizeof(salt_auth));
}

static int ct2_response_authdata(const uint8_t *resp, uint16_t resp_len,
                                 const uint8_t **ad, size_t *ad_len)
{
    if (resp_len < 2u || resp[0] != FIDO_CTAP2_OK ||
        fido_cbor_validate(resp + 1u, resp_len - 1u) != FIDO_CBOR_OK) {
        return -1;
    }
    fido_cbor_reader_t r;
    fido_cbor_reader_init(&r, resp + 1u, resp_len - 1u);
    size_t count = 0u;
    if (fido_cbor_read_map_len(&r, &count) != FIDO_CBOR_OK) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        if (fido_cbor_read_text(&r, &key, &key_len) != FIDO_CBOR_OK) {
            return -1;
        }
        if (key_len == 8u && memcmp(key, "authData", 8u) == 0) {
            if (fido_cbor_read_bytes(&r, ad, ad_len) != FIDO_CBOR_OK) {
                return -1;
            }
            return 0;
        }
        if (fido_cbor_skip_item(&r, 1u) != FIDO_CBOR_OK) {
            return -1;
        }
    }
    return -1;
}

static int ct2_extract_handle(const uint8_t *resp, uint16_t resp_len,
                              uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE])
{
    const uint8_t *ad = NULL;
    size_t ad_len = 0u;
    if (ct2_response_authdata(resp, resp_len, &ad, &ad_len) != 0 ||
        ad_len < 55u) {
        return -1;
    }
    size_t id_len = ((size_t)ad[53] << 8) | ad[54];
    if (id_len != FIDO_CTAP2_CRED_ID_SIZE || ad_len < 55u + id_len) {
        return -1;
    }
    memcpy(handle, ad + 55u, id_len);
    return 0;
}

static int call_handler_deferred(uint32_t cid, const uint8_t *req,
                                 uint16_t req_len, uint32_t *wake_before)
{
    g_p.deferred_cancelled = false; /* transport arms a new deferred dispatch */
    g_p.deferred_respond_calls = 0;
    g_p.resp_len = 0;
    g_p.resp_rc = 0;
    g_p.resp_cid = 0;
    if (wake_before != NULL) {
        *wake_before = (uint32_t)g_p.wake_calls;
    }
    uint8_t resp[2048];
    uint16_t resp_len = 0;
    int rc = fido_service_core_handle_ctaphid(
        &g_core, cid, FIDO_CTAPHID_CMD_MSG, req, req_len, resp,
        sizeof(resp), &resp_len);
    CHECK(resp_len == 0u);
    return rc;
}

static int call_handler_cbor_deferred(uint32_t cid, const uint8_t *req,
                                      uint16_t req_len)
{
    g_p.deferred_cancelled = false;
    g_p.deferred_respond_calls = 0;
    g_p.resp_len = 0;
    g_p.resp_rc = 0;
    g_p.resp_cid = 0;
    uint8_t resp[2048];
    uint16_t resp_len = 0;
    int rc = fido_service_core_handle_ctaphid(
        &g_core, cid, FIDO_CTAPHID_CMD_CBOR, req, req_len, resp,
        sizeof(resp), &resp_len);
    CHECK(resp_len == 0u);
    return rc;
}

static uint16_t response_sw(const uint8_t *resp, uint16_t len)
{
    if (resp == NULL || len < 2u) {
        return 0u;
    }
    return (uint16_t)(((uint16_t)resp[len - 2u] << 8) | resp[len - 1u]);
}

static void run_worker(void)
{
    (void)fido_service_core_worker_run_pending(&g_core);
}

static void init_ready_core(void)
{
    setup_core();
    CHECK(fido_service_core_worker_store_init(&g_core) == FIDO_OK);
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY);
    CHECK(st.storage_ok && st.enabled && st.signature_counter == 0u);
}

static void expect_sw_response(uint16_t want_sw)
{
    CHECK(g_p.deferred_respond_calls == 1);
    CHECK(g_p.resp_rc == 0);
    uint16_t got = response_sw(g_p.resp, g_p.resp_len);
    if (got != want_sw) {
        fprintf(stderr, "SW got=0x%04x want=0x%04x len=%u\n",
                (unsigned)got, (unsigned)want_sw, (unsigned)g_p.resp_len);
        failures++;
    }
}

static void do_register(const uint8_t *challenge,
                        fido_service_prompt_result_t prompt_result,
                        uint16_t want_sw, uint8_t handle_out[FIDO_KEY_HANDLE_SIZE])
{
    uint8_t apdu[256];
    size_t apdu_len = build_register_apdu(apdu, challenge);
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_p.report_calls = 0;
    g_script.kind = SCRIPT_PROMPT_RESULT;
    g_script.trigger_wait = 1;
    g_script.result = prompt_result;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    g_p.prompt_request_rc = 0;
    CHECK(call_handler_deferred(0x1111u, apdu, (uint16_t)apdu_len, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    if (want_sw != 0u) {
        expect_sw_response(want_sw);
    }
    if (handle_out != NULL && g_p.deferred_respond_calls == 1 &&
        g_p.resp_len >= 131u &&
        response_sw(g_p.resp, g_p.resp_len) == FIDO_U2F_SW_NO_ERROR) {
        memcpy(handle_out, g_p.resp + 67u, FIDO_KEY_HANDLE_SIZE);
    }
}

static void do_auth(const uint8_t *challenge, uint8_t p1,
                    const uint8_t handle[FIDO_KEY_HANDLE_SIZE],
                    fido_service_prompt_result_t prompt_result,
                    uint16_t want_sw)
{
    uint8_t apdu[256];
    size_t apdu_len = build_auth_apdu(apdu, p1, challenge, handle);
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_p.report_calls = 0;
    g_script.kind = SCRIPT_PROMPT_RESULT;
    g_script.trigger_wait = 1;
    g_script.result = prompt_result;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    g_p.prompt_request_rc = 0;
    CHECK(call_handler_deferred(0x2222u, apdu, (uint16_t)apdu_len, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    if (want_sw != 0u) {
        expect_sw_response(want_sw);
    }
}

/* ------------------------------------------------------------------------- */
/* Tests.                                                                     */
/* ------------------------------------------------------------------------- */

static void test_init_states_and_storage_error_policy(void)
{
    setup_core();
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_UNINITIALIZED);
    CHECK(!st.storage_ok && !st.enabled && st.signature_counter == 0u);

    /* Status observed while the worker executes initial store load is
     * fail-closed/initializing, never exposing a partial identity. */
    g_nvs.probe_on_get = true;
    g_nvs.probe_valid = false;
    CHECK(fido_service_core_worker_store_init(&g_core) == FIDO_OK);
    CHECK(g_nvs.probe_valid);
    CHECK(g_nvs.probe_lifecycle == FIDO_SERVICE_INITIALIZING);
    CHECK(!g_nvs.probe_storage_ok && !g_nvs.probe_enabled);
    g_nvs.probe_on_get = false;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY);
    CHECK(st.storage_ok && st.enabled && st.signature_counter == 0u);

    /* Initialization failure: fail closed, but VERSION and reset recovery
     * remain available; identity requests return 0x6F00 without prompts. */
    setup_core();
    g_nvs.fail_get_idx = IDX_META;
    g_nvs.fail_err = FIDO_ERR_IO;
    CHECK(fido_service_core_worker_store_init(&g_core) != FIDO_OK);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR);
    CHECK(!st.storage_ok && !st.enabled && st.signature_counter == 0u);
    g_nvs.fail_get_idx = -1;

    uint8_t version[8];
    size_t version_len = build_version_apdu(version);
    g_p.prompt_request_rc = 0;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    CHECK(call_handler_deferred(0x3333u, version, (uint16_t)version_len,
                                NULL) == FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 &&
          g_p.resp_len == 8u &&
          memcmp(g_p.resp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(g_p.resp, g_p.resp_len) == FIDO_U2F_SW_NO_ERROR);
    CHECK(g_p.prompt_cancel_calls == 0 && g_p.report_calls == 0);

    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x10u);
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_INTERNAL_ERROR, NULL);
    CHECK(g_p.wait_calls == 0);        /* rejected before presence prompt */
    CHECK(g_p.prompt_cancel_calls == 0 && g_p.report_calls == 0);

    /* Corrupt stored data fails closed with no regeneration writes. */
    setup_core();
    g_nvs.committed.present[IDX_META] = true;
    g_nvs.committed.len[IDX_META] = 4u;
    g_nvs.committed.data[IDX_META][0] = 0xFFu;
    int set_before = g_nvs.set_calls;
    CHECK(fido_service_core_worker_store_init(&g_core) != FIDO_OK);
    CHECK(g_nvs.set_calls == set_before);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR && !st.storage_ok);
}

static void test_register_login_and_success_outcome(void)
{
    init_ready_core();
    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x20u);
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle);
    CHECK(g_p.resp[0] == 0x05u);
    CHECK(g_p.resp[66] == 0x40u);
    CHECK(g_p.resp_len > 131u);
    CHECK(g_p.report_calls == 1 && g_p.report_last_success);
    CHECK(g_p.keepalive_calls == 1 &&
          g_p.keepalive_status[0] == FIDO_CTAPHID_STATUS_UP_NEEDED &&
          g_p.keepalive_time[0] == 0u);
    CHECK(g_p.prompt_action == FIDO_SERVICE_ACTION_REGISTER);
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_cid == 0x1111u);

    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 0u); /* REGISTER does not increment */

    fill_bytes(challenge, sizeof(challenge), 0x40u);
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, FIDO_U2F_SW_NO_ERROR);
    CHECK(g_p.prompt_action == FIDO_SERVICE_ACTION_LOGIN);
    CHECK(g_p.report_calls == 1 && g_p.report_last_success);
    CHECK(g_p.resp[0] == 0x01u);
    /* counter is big-endian 0 for the first authentication */
    CHECK(g_p.resp[1] == 0u && g_p.resp[2] == 0u && g_p.resp[3] == 0u &&
          g_p.resp[4] == 0u);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 1u);

    /* Next auth reports counter 1. */
    fill_bytes(challenge, sizeof(challenge), 0x41u);
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, FIDO_U2F_SW_NO_ERROR);
    CHECK(g_p.resp[1] == 0u && g_p.resp[2] == 0u && g_p.resp[3] == 0u &&
          g_p.resp[4] == 1u);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 2u);

    /* Reboot (new core, same NVS) reloads identity and persisted counter. */
    memset(&g_p, 0, sizeof(g_p));
    g_p.respond_result = true;
    g_p.keepalive_result = true;
    g_p.on_wait = script_hook;
    fido_service_core_configure(&g_core, &FAKE_OPS, &g_rng, &FAKE_PLATFORM);
    CHECK(fido_service_core_worker_store_init(&g_core) == FIDO_OK);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY && st.storage_ok && st.enabled);
    CHECK(st.signature_counter == 256u);
    /* Persisted counter bound is 256; next login resumes at 256. */
    script_reset();
    g_p.wait_calls = 0;
    g_script.kind = SCRIPT_PROMPT_RESULT;
    g_script.trigger_wait = 1;
    g_script.result = FIDO_SERVICE_PROMPT_CONFIRMED;
    uint8_t apdu[256];
    size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                      challenge, handle);
    CHECK(call_handler_deferred(0x2223u, apdu, (uint16_t)apdu_len, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    expect_sw_response(FIDO_U2F_SW_NO_ERROR);
    CHECK(g_p.resp[1] == 0u && g_p.resp[2] == 0u && g_p.resp[3] == 1u &&
          g_p.resp[4] == 0u); /* 256 = 0x00000100 */
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 257u);
}

static void test_presence_results_and_keepalive(void)
{
    init_ready_core();
    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x30u);
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle);
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    uint32_t counter_before = st.signature_counter;

    const fido_service_prompt_result_t non_confirm[] = {
        FIDO_SERVICE_PROMPT_CANCELLED,
        FIDO_SERVICE_PROMPT_TIMED_OUT,
        FIDO_SERVICE_PROMPT_BUSY,
        FIDO_SERVICE_PROMPT_ERROR,
    };
    for (size_t i = 0; i < sizeof(non_confirm) / sizeof(non_confirm[0]); i++) {
        fill_bytes(challenge, sizeof(challenge), (uint8_t)(0x50u + i));
        do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle, non_confirm[i],
                FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        CHECK(g_p.report_calls == 0);
        fido_service_core_get_status(&g_core, &st);
        CHECK(st.signature_counter == counter_before);
    }

    /* Prompt request failure (busy/unavailable before request accepted):
     * immediate reject with 0x6985, no keepalive and no outcome report. */
    {
        uint8_t apdu[256];
        size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                          challenge, handle);
        script_reset();
        g_p.wait_calls = 0;
        g_p.keepalive_calls = 0;
        g_p.prompt_cancel_calls = 0;
        g_p.report_calls = 0;
        g_p.prompt_request_rc = -1;
        g_p.prompt_active = false;
        g_p.prompt_done = NULL;
        CHECK(call_handler_deferred(0x4444u, apdu, (uint16_t)apdu_len, NULL) ==
              FIDO_CTAPHID_HANDLER_DEFER);
        run_worker();
        expect_sw_response(FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        CHECK(g_p.wait_calls == 0 && g_p.keepalive_calls == 0);
        CHECK(g_p.report_calls == 0 && g_p.prompt_cancel_calls == 0);
        g_p.prompt_request_rc = 0;
    }

    /* Duplicate terminal callbacks are ignored: first CONFIRMED wins, exactly
     * one signature/counter advance and one outcome report. */
    {
        uint8_t apdu[256];
        size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                          challenge, handle);
        script_reset();
        g_p.wait_calls = 0;
        g_p.prompt_cancel_calls = 0;
        g_p.report_calls = 0;
        g_script.kind = SCRIPT_PROMPT_RESULT;
        g_script.trigger_wait = 1;
        g_script.result = FIDO_SERVICE_PROMPT_CONFIRMED;
        g_script.duplicate_done = true;
        g_p.prompt_active = false;
        g_p.prompt_done = NULL;
        CHECK(call_handler_deferred(0x4445u, apdu, (uint16_t)apdu_len, NULL) ==
              FIDO_CTAPHID_HANDLER_DEFER);
        run_worker();
        expect_sw_response(FIDO_U2F_SW_NO_ERROR);
        CHECK(g_p.report_calls == 1 && g_p.report_last_success);
        fido_service_core_get_status(&g_core, &st);
        CHECK(st.signature_counter == counter_before + 1u);
    }

    /* Keepalive: immediate UP_NEEDED at t=0 then ~100 ms cadence while
     * pending, and no keepalive after completion. */
    {
        uint8_t apdu[256];
        size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                          challenge, handle);
        script_reset();
        g_p.wait_calls = 0;
        g_p.keepalive_calls = 0;
        g_p.now_us = 0u;
        g_p.report_calls = 0;
        g_script.kind = SCRIPT_PROMPT_RESULT;
        g_script.trigger_wait = 25; /* at t=250 ms */
        g_script.result = FIDO_SERVICE_PROMPT_CONFIRMED;
        g_p.prompt_active = false;
        g_p.prompt_done = NULL;
        CHECK(call_handler_deferred(0x5555u, apdu, (uint16_t)apdu_len, NULL) ==
              FIDO_CTAPHID_HANDLER_DEFER);
        run_worker();
        expect_sw_response(FIDO_U2F_SW_NO_ERROR);
        CHECK(g_p.keepalive_calls == 3);
        CHECK(g_p.keepalive_time[0] == 0u);
        CHECK(g_p.keepalive_time[1] == 100000u);
        CHECK(g_p.keepalive_time[2] == 200000u);
        for (int i = 0; i < 3; i++) {
            CHECK(g_p.keepalive_cid[i] == 0x5555u);
            CHECK(g_p.keepalive_status[i] == FIDO_CTAPHID_STATUS_UP_NEEDED);
        }
        CHECK(g_p.wait_calls >= 25 && g_p.wait_calls <= 27);
    }

    /* Keepalive queue rejection must not flood: attempts stay ~100 ms apart
     * (not every 10 ms poll slice). */
    {
        uint8_t apdu[256];
        size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                          challenge, handle);
        script_reset();
        g_p.wait_calls = 0;
        g_p.keepalive_calls = 0;
        g_p.now_us = 0u;
        g_p.keepalive_result = false;
        g_script.kind = SCRIPT_PROMPT_RESULT;
        g_script.trigger_wait = 25;
        g_script.result = FIDO_SERVICE_PROMPT_CONFIRMED;
        g_p.prompt_active = false;
        g_p.prompt_done = NULL;
        CHECK(call_handler_deferred(0x5556u, apdu, (uint16_t)apdu_len, NULL) ==
              FIDO_CTAPHID_HANDLER_DEFER);
        run_worker();
        expect_sw_response(FIDO_U2F_SW_NO_ERROR);
        CHECK(g_p.keepalive_calls == 3);
        CHECK(g_p.keepalive_time[1] == 100000u);
        CHECK(g_p.keepalive_time[2] == 200000u);
        g_p.keepalive_result = true;
    }
}

static void test_transport_cancel_and_bounded_wait(void)
{
    init_ready_core();
    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x60u);
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle);
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    uint32_t counter_before = st.signature_counter;

    /* Transport CANCEL/INIT-resync/USB reset (epoch unchanged) marks the
     * deferred dispatch cancelled; worker cancels prompt, waits for the
     * single terminal callback, never signs and sends no deferred response. */
    uint8_t apdu[256];
    size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                      challenge, handle);
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_p.report_calls = 0;
    g_p.prompt_cancel_emits_done = true;
    g_script.kind = SCRIPT_TRANSPORT_CANCEL;
    g_script.trigger_wait = 5;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    CHECK(call_handler_deferred(0x6666u, apdu, (uint16_t)apdu_len, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 0);
    CHECK(g_p.prompt_cancel_calls == 1);
    CHECK(g_p.report_calls == 0);
    CHECK(g_p.prompt_active == false);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == counter_before);
    CHECK(st.storage_ok && st.lifecycle == FIDO_SERVICE_READY);
    /* Duplicate/late callback after cancel must not change state or sign. */
    g_p.prompt_cancel_emits_done = false;

    /* Even if the GUI never delivers the terminal callback, cancellation is
     * bounded to FIDO_SERVICE_CANCEL_WAIT_SLICES waits and the worker becomes
     * idle so a new request can be accepted. */
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_p.report_calls = 0;
    g_p.prompt_cancel_emits_done = false;
    g_script.kind = SCRIPT_TRANSPORT_CANCEL;
    g_script.trigger_wait = 5;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    CHECK(call_handler_deferred(0x6667u, apdu, (uint16_t)apdu_len, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 0);
    CHECK(g_p.prompt_cancel_calls == 1);
    CHECK(g_p.report_calls == 0);
    CHECK(g_p.wait_calls >=
          (int)(5u + FIDO_SERVICE_CANCEL_WAIT_SLICES));
    CHECK(g_p.wait_calls <=
          (int)(5u + FIDO_SERVICE_CANCEL_WAIT_SLICES + 2u));
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == counter_before);

    /* New request after cancellation works normally. */
    fill_bytes(challenge, sizeof(challenge), 0x61u);
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, FIDO_U2F_SW_NO_ERROR);
    CHECK(g_p.report_calls == 1 && g_p.report_last_success);
}

static void test_post_confirm_feedback_failures(void)
{
    init_ready_core();
    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x70u);
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle);

    /* Counter persist failure after a confirmed LOGIN: host gets SW 0x6F00
     * (no signature), storage fails closed and the UI outcome is Failed. */
    g_core.store.counter.next_value = g_core.store.counter.persisted_bound;
    g_nvs.fail_set_idx = IDX_CTR;
    g_nvs.fail_err = FIDO_ERR_FULL;
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, FIDO_U2F_SW_INTERNAL_ERROR);
    CHECK(g_p.report_calls == 1 && !g_p.report_last_success);
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR);
    CHECK(!st.storage_ok);
    g_nvs.fail_set_idx = -1;

    /* Confirmed success whose deferred transport response is rejected must
     * also report Failed (no success feedback without a delivered SW 9000). */
    init_ready_core();
    fill_bytes(challenge, sizeof(challenge), 0x71u);
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle);
    g_p.respond_result = false;
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, 0u);
    CHECK(g_p.deferred_respond_calls == 1); /* attempted once, rejected */
    CHECK(g_p.report_calls == 1 && !g_p.report_last_success);
    g_p.respond_result = true;
}

static void test_enable_disable_jobs_and_disabled_policy(void)
{
    init_ready_core();
    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x80u);
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle);

    int wake_before = g_p.wake_calls;
    int job_before = g_p.job_done_calls;
    uint32_t seq = fido_service_core_request_enable(&g_core, false);
    CHECK(seq != 0u);
    CHECK(g_p.wake_calls == wake_before + 1);
    CHECK(g_p.job_done_calls == job_before);
    /* Non-blocking request API did not wait for worker/prompt. */
    int wait_before = g_p.wait_calls;
    CHECK(fido_service_core_worker_run_pending(&g_core) &
          FIDO_SERVICE_WORK_ENABLE);
    CHECK(g_p.wait_calls == wait_before);
    CHECK(g_p.job_done_calls == job_before + 1);
    int enable_rc = 1;
    CHECK(fido_service_core_enable_completed(&g_core, seq, &enable_rc));
    CHECK(enable_rc == FIDO_OK);
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.enabled == false && st.storage_ok &&
          st.lifecycle == FIDO_SERVICE_READY);

    /* Disabled: VERSION still works; REGISTER/AUTHENTICATE (including
     * check-only) return 0x6985 with no prompt/counter/outcome report. */
    uint8_t version[8];
    size_t version_len = build_version_apdu(version);
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    CHECK(call_handler_deferred(0x7777u, version, (uint16_t)version_len,
                                NULL) == FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.resp_len == 8u && memcmp(g_p.resp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(g_p.resp, g_p.resp_len) == FIDO_U2F_SW_NO_ERROR);

    int prompt_before = g_p.prompt_active;
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED, NULL);
    CHECK(g_p.wait_calls == 0);
    CHECK(g_p.report_calls == 0);
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED,
            FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    CHECK(g_p.wait_calls == 0 && g_p.report_calls == 0);
    do_auth(challenge, FIDO_U2F_P1_CHECK_ONLY, handle,
            FIDO_SERVICE_PROMPT_CONFIRMED,
            FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    CHECK(g_p.wait_calls == 0 && g_p.report_calls == 0);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 0u);
    (void)prompt_before;

    /* Re-enable persisted; register works again. */
    seq = fido_service_core_request_enable(&g_core, true);
    run_worker();
    CHECK(fido_service_core_enable_completed(&g_core, seq, &enable_rc));
    CHECK(enable_rc == FIDO_OK);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.enabled && st.storage_ok);
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, NULL);

    /* Enable persistence failure fails closed and returns an error. */
    g_nvs.fail_commit = true;
    g_nvs.fail_err = FIDO_ERR_FULL;
    seq = fido_service_core_request_enable(&g_core, false);
    run_worker();
    CHECK(fido_service_core_enable_completed(&g_core, seq, &enable_rc));
    CHECK(enable_rc == FIDO_ERR_FULL);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR && !st.storage_ok);
    CHECK(st.enabled == true); /* policy unchanged on failed commit */
    g_nvs.fail_commit = false;
}

static void test_reset_during_prompt_and_idle(void)
{
    init_ready_core();
    uint8_t challenge[32];
    fill_bytes(challenge, sizeof(challenge), 0x90u);
    uint8_t old_handle[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, old_handle);
    uint8_t old_master[32];
    memcpy(old_master, g_core.store.master_key, sizeof(old_master));

    /* Reset requested while the worker is waiting on a modal prompt: epoch
     * bumps, usb reset/prompt cancel fire first, the pending request signs/
     * responds nothing, then the worker resets/re-inits the store. */
    uint8_t apdu[256];
    size_t apdu_len = build_auth_apdu(apdu, FIDO_U2F_P1_AUTHENTICATE,
                                      challenge, old_handle);
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_p.report_calls = 0;
    g_p.usb_reset_calls = 0;
    g_p.job_done_calls = 0;
    g_p.prompt_cancel_emits_done = false;
    g_script.kind = SCRIPT_RESET;
    g_script.trigger_wait = 5;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    uint32_t epoch_before = fido_service_core_epoch(&g_core);
    CHECK(call_handler_deferred(0x8888u, apdu, (uint16_t)apdu_len, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 0);
    CHECK(g_p.report_calls == 0); /* prompt never reached terminal result */
    CHECK(g_p.prompt_cancel_calls >= 2);
    CHECK(g_p.usb_reset_calls == 1);
    CHECK(g_p.job_done_calls == 1);
    /* Reset path must not wait out the bounded UI-cancel window for the old
     * prompt callback (it is tied to the old epoch). */
    CHECK(g_p.wait_calls == 5);
    /* A late/duplicate callback from the pre-reset prompt is ignored: no
     * response, no signature, no outcome report. */
    if (g_p.prompt_done != NULL) {
        g_p.prompt_done(g_p.prompt_done_ctx, g_p.prompt_token,
                        FIDO_SERVICE_PROMPT_CONFIRMED);
        g_p.prompt_done = NULL;
    }
    CHECK(g_p.deferred_respond_calls == 0);
    CHECK(g_p.report_calls == 0);
    CHECK(fido_service_core_epoch(&g_core) == epoch_before + 1u);
    fido_service_status_t st;
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY && st.storage_ok &&
          st.enabled && st.signature_counter == 0u);
    CHECK(memcmp(g_core.store.master_key, old_master, sizeof(old_master)) !=
          0);
    uint32_t reset_seq = 0u;
    /* reset completed query needs the sequence returned by request_reset;
     * the request was issued inside the script, so verify via job_done and
     * a fresh explicit reset job below. */
    (void)reset_seq;

    /* Pending old request left no busy/deferred state: old handle fails with
     * 0x6A80 after reset (valid APDU, no prompt) and new REGISTER works. */
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, old_handle,
            FIDO_SERVICE_PROMPT_CONFIRMED,
            FIDO_U2F_SW_WRONG_DATA);
    CHECK(g_p.deferred_respond_calls == 1);
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, NULL);

    /* Idle reset: request -> status RESETTING/epoch bump -> handler busy ->
     * worker completes -> fresh identity/counter. */
    uint8_t handle2[FIDO_KEY_HANDLE_SIZE];
    do_register(challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, handle2);
    uint8_t master_before_idle[32];
    memcpy(master_before_idle, g_core.store.master_key, sizeof(master_before_idle));
    epoch_before = fido_service_core_epoch(&g_core);
    int job_before = g_p.job_done_calls;
    uint32_t seq = fido_service_core_request_reset(&g_core);
    CHECK(seq != 0u);
    CHECK(fido_service_core_epoch(&g_core) == epoch_before + 1u);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_RESETTING && !st.storage_ok &&
          !st.enabled && st.signature_counter == 0u);
    CHECK(g_p.job_done_calls == job_before);
    uint8_t version[8];
    size_t version_len = build_version_apdu(version);
    uint8_t resp[1024];
    uint16_t resp_len = 0;
    CHECK(fido_service_core_handle_ctaphid(&g_core, 0x1u,
                                           FIDO_CTAPHID_CMD_MSG, version,
                                           (uint16_t)version_len, resp,
                                           sizeof(resp), &resp_len) ==
          FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    /* Probes during reset observe RESETTING/INITIALIZING and fail closed. */
    g_nvs.probe_on_get = true;
    g_nvs.probe_on_erase = true;
    g_nvs.probe_valid = false;
    CHECK(fido_service_core_worker_run_pending(&g_core) &
          FIDO_SERVICE_WORK_RESET);
    g_nvs.probe_on_get = false;
    g_nvs.probe_on_erase = false;
    CHECK(g_nvs.probe_erase_valid && g_nvs.probe_get_valid);
    CHECK(g_nvs.probe_erase_lifecycle == FIDO_SERVICE_RESETTING);
    CHECK(g_nvs.probe_get_lifecycle == FIDO_SERVICE_INITIALIZING);
    int reset_rc = 1;
    CHECK(fido_service_core_reset_completed(&g_core, seq, &reset_rc));
    CHECK(reset_rc == FIDO_OK);
    CHECK(g_p.job_done_calls == job_before + 1);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY && st.storage_ok &&
          st.enabled && st.signature_counter == 0u);
    CHECK(memcmp(g_core.store.master_key, master_before_idle,
                 sizeof(master_before_idle)) != 0);
    do_auth(challenge, FIDO_U2F_P1_AUTHENTICATE, handle2,
            FIDO_SERVICE_PROMPT_CONFIRMED,
            FIDO_U2F_SW_WRONG_DATA);
    CHECK(g_p.deferred_respond_calls == 1);

    /* Reset failure cases: erase failure and re-init failure both report an
     * error result, fail closed and leave a retry possible. */
    g_nvs.fail_erase = true;
    g_nvs.fail_err = FIDO_ERR_IO;
    seq = fido_service_core_request_reset(&g_core);
    run_worker();
    CHECK(fido_service_core_reset_completed(&g_core, seq, &reset_rc));
    CHECK(reset_rc != FIDO_OK);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR && !st.storage_ok);
    g_nvs.fail_erase = false;
    /* Retry succeeds and re-creates identity. */
    seq = fido_service_core_request_reset(&g_core);
    run_worker();
    CHECK(fido_service_core_reset_completed(&g_core, seq, &reset_rc));
    CHECK(reset_rc == FIDO_OK);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY && st.storage_ok);

    g_nvs.fail_set_idx = IDX_ATT_KEY;
    g_nvs.fail_err = FIDO_ERR_FULL;
    seq = fido_service_core_request_reset(&g_core);
    run_worker();
    CHECK(fido_service_core_reset_completed(&g_core, seq, &reset_rc));
    CHECK(reset_rc == FIDO_ERR_FULL);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR && !st.storage_ok);
    g_nvs.fail_set_idx = -1;
    seq = fido_service_core_request_reset(&g_core);
    run_worker();
    CHECK(fido_service_core_reset_completed(&g_core, seq, &reset_rc));
    CHECK(reset_rc == FIDO_OK);
}

static void test_handler_contracts_and_immediate_paths(void)
{
    init_ready_core();
    uint8_t resp[1024];
    uint16_t resp_len = 123u;
    uint8_t req[8] = {0, 1, 2, 3, 4, 5, 6, 7};

    CHECK(fido_service_core_handle_ctaphid(&g_core, 1u,
                                           FIDO_CTAPHID_CMD_CBOR, req,
                                           sizeof(req), resp, sizeof(resp),
                                           NULL) == FIDO_CTAPHID_ERR_OTHER);
    CHECK(fido_service_core_handle_ctaphid(&g_core, 1u, 0x81u, req,
                                           sizeof(req), resp, sizeof(resp),
                                           &resp_len) ==
          FIDO_CTAPHID_ERR_INVALID_COMMAND);
    CHECK(resp_len == 0u);
    resp_len = 99u;
    CHECK(fido_service_core_handle_ctaphid(&g_core, 1u,
                                           FIDO_CTAPHID_CMD_MSG, NULL, 5u,
                                           resp, sizeof(resp), &resp_len) ==
          FIDO_CTAPHID_ERR_INVALID_LENGTH);
    CHECK(resp_len == 0u);

    /* Oversized MSG returns immediate SW 0x6700 without touching worker */
    int wait_before = g_p.wait_calls;
    int wake_before = g_p.wake_calls;
    resp_len = 0u;
    CHECK(fido_service_core_handle_ctaphid(
              &g_core, 1u, FIDO_CTAPHID_CMD_MSG, req, 1025u, resp,
              sizeof(resp), &resp_len) == 0);
    CHECK(resp_len == 2u && response_sw(resp, resp_len) ==
                                FIDO_U2F_SW_WRONG_LENGTH);
    CHECK(g_p.wait_calls == wait_before && g_p.wake_calls == wake_before);
    /* Too-small output buffer maps to error rather than overflow. */
    resp_len = 0u;
    CHECK(fido_service_core_handle_ctaphid(
              &g_core, 1u, FIDO_CTAPHID_CMD_MSG, req, 1025u, resp, 1u,
              &resp_len) == FIDO_CTAPHID_ERR_OTHER);

    /* Non-MSG and oversize paths did not mark the worker busy. */
    uint8_t version[8];
    size_t version_len = build_version_apdu(version);
    CHECK(call_handler_deferred(0x9999u, version, (uint16_t)version_len,
                                NULL) == FIDO_CTAPHID_HANDLER_DEFER);
    /* Second request while deferred is pending returns CHANNEL_BUSY. */
    resp_len = 0u;
    CHECK(fido_service_core_handle_ctaphid(&g_core, 0x999Au,
                                           FIDO_CTAPHID_CMD_MSG, version,
                                           (uint16_t)version_len, resp,
                                           sizeof(resp), &resp_len) ==
          FIDO_CTAPHID_ERR_CHANNEL_BUSY);
    /* Handler itself never blocks on prompt/worker wait. */
    CHECK(g_p.wait_calls == wait_before);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1);
    CHECK(g_p.resp_len == 8u && memcmp(g_p.resp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(g_p.resp, g_p.resp_len) == FIDO_U2F_SW_NO_ERROR);

    /* Empty MSG reaches engine and returns SW 0x6700 via deferred path. */
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    CHECK(call_handler_deferred(0x999Bu, req, 0u, NULL) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    expect_sw_response(FIDO_U2F_SW_WRONG_LENGTH);
    CHECK(g_p.wait_calls == 0);

    /* CBOR getInfo is dispatched asynchronously and needs no presence. */
    resp_len = 0u;
    static const uint8_t getinfo_req[2] = {0x04, 0xA0};
    CHECK(call_handler_cbor_deferred(0x4444u, getinfo_req,
                                     sizeof(getinfo_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    CHECK(g_p.wait_calls == 0);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len > 20u && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(fido_cbor_validate(g_p.resp + 1u, g_p.resp_len - 1u) ==
          FIDO_CBOR_OK);
    CHECK(g_p.wait_calls == 0 && g_p.prompt_active == false);

    /* Malformed CBOR reaches the engine and yields a CTAP2 error payload. */
    static const uint8_t bad_cbor_req[3] = {0x04, 0x18, 0x17};
    CHECK(call_handler_cbor_deferred(0x4445u, bad_cbor_req,
                                     sizeof(bad_cbor_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len == 1u && g_p.resp[0] ==
                                    FIDO_CTAP2_ERR_INVALID_CBOR);
    /* Unsupported command byte -> INVALID_COMMAND. */
    CHECK(call_handler_cbor_deferred(0x4446u, req, sizeof(req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_len == 1u &&
          g_p.resp[0] == FIDO_CTAP2_ERR_INVALID_COMMAND);

    /* Oversized CBOR request is rejected on the main task before copying. */
    resp_len = 0u;
    CHECK(fido_service_core_handle_ctaphid(
              &g_core, 1u, FIDO_CTAPHID_CMD_CBOR, req, 7610u, resp,
              sizeof(resp), &resp_len) == 0);
    CHECK(resp_len == 1u &&
          resp[0] == FIDO_CTAP2_ERR_REQUEST_TOO_LARGE);
    CHECK(g_p.wait_calls == 0);
}

static void ct2_prepare_prompt(fido_service_prompt_result_t result)
{
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_p.report_calls = 0;
    g_p.keepalive_calls = 0;
    g_script.kind = SCRIPT_PROMPT_RESULT;
    g_script.trigger_wait = 1;
    g_script.result = result;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    g_p.prompt_request_rc = 0;
}

static void test_ctap2_service_flows(void)
{
    init_ready_core();
    g_p.check_ssh_hash = false;
    uint8_t rp_hash[FIDO_APP_HASH_SIZE];
    CHECK(fido_sha256((const uint8_t *)"example.com", 11u, rp_hash) ==
          FIDO_OK);
    fido_service_status_t st;
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    uint8_t u2f_handle[FIDO_KEY_HANDLE_SIZE];
    ct2buf_t req;

    /* CTAP2 getInfo over CBOR needs no presence prompt. */
    static const uint8_t getinfo_req[2] = {0x04, 0xA0};
    CHECK(call_handler_cbor_deferred(0x6001u, getinfo_req,
                                     sizeof(getinfo_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len > 100u && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(fido_cbor_validate(g_p.resp + 1u, g_p.resp_len - 1u) ==
          FIDO_CBOR_OK);
    CHECK(g_p.wait_calls == 0 && !g_p.prompt_active);

    /* clientPIN getKeyAgreement runs without UP, persists no PIN state and
     * returns a stable key-agreement key until reset. */
    static const uint8_t getka_req[] = {0x06, 0xA2, 0x01, 0x01,
                                        0x02, 0x02};
    static const uint8_t getka_req_default[] = {0x06, 0xA1, 0x02, 0x02};
    uint8_t ka_resp[128];
    uint16_t ka_len = 0u;
    CHECK(call_handler_cbor_deferred(0x6010u, getka_req,
                                     sizeof(getka_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len > 20u && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(fido_cbor_validate(g_p.resp + 1u, g_p.resp_len - 1u) ==
          FIDO_CBOR_OK);
    CHECK(g_p.wait_calls == 0 && !g_p.prompt_active);
    CHECK(g_core.ctap2_key_agreement.ready);
    ka_len = g_p.resp_len;
    CHECK(ka_len <= sizeof(ka_resp));
    memcpy(ka_resp, g_p.resp, ka_len);
    CHECK(call_handler_cbor_deferred(0x6011u, getka_req_default,
                                     sizeof(getka_req_default)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len == ka_len &&
          memcmp(g_p.resp, ka_resp, ka_len) == 0);
    CHECK(g_p.wait_calls == 0 && !g_p.prompt_active);

    /* makeCredential waits for UP, prompts with RP hash, and persists no
     * resident credential. */
    ct2_build_mc(&req, "example.com", 1);
    CHECK(!req.err && fido_cbor_validate(req.b + 1u, req.n - 1u) ==
                         FIDO_CBOR_OK);
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x6002u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len > 200u && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(g_p.prompt_action == FIDO_SERVICE_ACTION_CTAP2_REGISTER);
    CHECK(memcmp(g_p.last_app_hash, rp_hash, sizeof(rp_hash)) == 0);
    CHECK(g_p.keepalive_calls == 1 &&
          g_p.keepalive_status[0] == FIDO_CTAPHID_STATUS_UP_NEEDED);
    CHECK(g_p.report_calls == 1 && g_p.report_last_success);
    CHECK(!g_core.busy);
    CHECK(ct2_extract_handle(g_p.resp, g_p.resp_len, handle) == 0);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 0u); /* makeCredential never increments */

    /* getAssertion waits for UP, increments the shared global counter and
     * returns status 0 + CBOR with authData/signature/credential. */
    ct2_build_ga(&req, "example.com", handle, sizeof(handle));
    CHECK(!req.err);
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x6003u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len > 100u && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(g_p.prompt_action == FIDO_SERVICE_ACTION_CTAP2_LOGIN);
    CHECK(memcmp(g_p.last_app_hash, rp_hash, sizeof(rp_hash)) == 0);
    CHECK(g_p.keepalive_calls == 1 && g_p.report_calls == 1 &&
          g_p.report_last_success);
    const uint8_t *ad = NULL;
    size_t ad_len = 0u;
    CHECK(ct2_response_authdata(g_p.resp, g_p.resp_len, &ad, &ad_len) ==
          0);
    CHECK(ad_len == 37u && ad[32] == 0x01u);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 1u);

    /* CTAP1/U2F remains functional alongside CTAP2 credentials. */
    uint8_t u2f_challenge[32];
    fill_bytes(u2f_challenge, sizeof(u2f_challenge), 0x40u);
    do_register(u2f_challenge, FIDO_SERVICE_PROMPT_CONFIRMED,
                FIDO_U2F_SW_NO_ERROR, u2f_handle);
    do_auth(u2f_challenge, FIDO_U2F_P1_AUTHENTICATE, u2f_handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, FIDO_U2F_SW_NO_ERROR);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == 2u);

    /* Cancelled/timeout prompts map to CTAP2 statuses and never advance the
     * counter. */
    uint32_t counter_before = st.signature_counter;
    ct2_build_ga(&req, "example.com", handle, sizeof(handle));
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CANCELLED);
    CHECK(call_handler_cbor_deferred(0x6004u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len == 1u &&
          g_p.resp[0] == FIDO_CTAP2_ERR_OPERATION_DENIED);
    CHECK(g_p.report_calls == 0);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.signature_counter == counter_before);

    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_TIMED_OUT);
    CHECK(call_handler_cbor_deferred(0x6005u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1);
    CHECK(g_p.resp_len == 1u &&
          g_p.resp[0] == FIDO_CTAP2_ERR_USER_ACTION_TIMEOUT);
    CHECK(g_p.report_calls == 0);

    /* Host CANCEL while waiting for UP suppresses any response. */
    script_reset();
    g_p.wait_calls = 0;
    g_p.prompt_cancel_calls = 0;
    g_script.kind = SCRIPT_TRANSPORT_CANCEL;
    g_script.trigger_wait = 1;
    g_p.prompt_active = false;
    g_p.prompt_done = NULL;
    CHECK(call_handler_cbor_deferred(0x6006u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 0);
    CHECK(g_p.prompt_cancel_calls > 0);
    CHECK(!g_core.busy);

    /* hmac-secret with a bad saltAuth fails before prompting. */
    uint8_t scalar_one[32];
    memset(scalar_one, 0, sizeof(scalar_one));
    scalar_one[31] = 1u;
    uint8_t plat_pub[65];
    CHECK(fido_ec_pubkey_from_scalar(scalar_one, plat_pub, &g_rng) == FIDO_OK);
    ct2_build_ga_hmac_bad_auth(&req, "example.com", handle, sizeof(handle),
                               plat_pub);
    CHECK(!req.err);
    g_p.wait_calls = 0;
    g_p.report_calls = 0;
    g_p.prompt_active = false;
    CHECK(call_handler_cbor_deferred(0x6007u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.wait_calls == 0);
    CHECK(g_p.resp_len == 1u &&
          g_p.resp[0] == FIDO_CTAP2_ERR_PIN_AUTH_INVALID);
    CHECK(!g_p.prompt_active && g_p.report_calls == 0);

    /* authenticatorReset requires UP, erases only the fido namespace,
     * creates a fresh identity, and invalidates both CTAP1 and CTAP2
     * handles. */
    int erase_before = g_nvs.erase_calls;
    static const uint8_t reset_req[2] = {0x07, 0xA0};
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x6008u, reset_req,
                                     sizeof(reset_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len == 2u && g_p.resp[0] == FIDO_CTAP2_OK &&
          g_p.resp[1] == 0xA0u);
    CHECK(g_p.prompt_action == FIDO_SERVICE_ACTION_CTAP2_RESET);
    static const uint8_t zero_hash[32] = {0};
    CHECK(memcmp(g_p.last_app_hash, zero_hash, 32u) == 0);
    CHECK(g_nvs.erase_calls == erase_before + 1);
    CHECK(g_p.report_calls == 1 && g_p.report_last_success);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY && st.storage_ok &&
          st.enabled && st.signature_counter == 0u);
    fido_ctap2_key_agreement_t zero_ka;
    memset(&zero_ka, 0, sizeof(zero_ka));
    CHECK(memcmp(&g_core.ctap2_key_agreement, &zero_ka, sizeof(zero_ka)) ==
          0);
    g_p.wait_calls = 0;
    g_p.prompt_active = false;
    CHECK(call_handler_cbor_deferred(0x6012u, getka_req,
                                     sizeof(getka_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len > 20u && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(g_p.resp_len != ka_len ||
          memcmp(g_p.resp, ka_resp, ka_len) != 0);
    CHECK(g_core.ctap2_key_agreement.ready);
    CHECK(g_p.wait_calls == 0 && !g_p.prompt_active);

    /* Old CTAP2 handle fails with NO_CREDENTIALS; old CTAP1 handle is
     * rejected as WRONG_DATA after the fresh identity replaces K_master. */
    ct2_build_ga(&req, "example.com", handle, sizeof(handle));
    g_p.wait_calls = 0;
    CHECK(call_handler_cbor_deferred(0x6009u, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.wait_calls == 0);
    CHECK(g_p.resp_len == 1u &&
          g_p.resp[0] == FIDO_CTAP2_ERR_NO_CREDENTIALS);
    do_auth(u2f_challenge, FIDO_U2F_P1_AUTHENTICATE, u2f_handle,
            FIDO_SERVICE_PROMPT_CONFIRMED, FIDO_U2F_SW_WRONG_DATA);

    /* Create a new CTAP2 credential on the fresh identity, then force the
     * next counter persistence commit to fail: no signature is returned and
     * storage fails closed. */
    ct2_build_mc(&req, "example.com", 0);
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x600Au, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp[0] == FIDO_CTAP2_OK);
    CHECK(ct2_extract_handle(g_p.resp, g_p.resp_len, handle) == 0);
    g_core.store.counter.next_value = g_core.store.counter.persisted_bound;
    g_nvs.fail_set_idx = IDX_CTR;
    g_nvs.fail_err = FIDO_ERR_IO;
    ct2_build_ga(&req, "example.com", handle, sizeof(handle));
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x600Bu, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_rc == 0);
    CHECK(g_p.resp_len == 1u && g_p.resp[0] == FIDO_CTAP2_ERR_OTHER);
    CHECK(g_p.report_calls == 1 && !g_p.report_last_success);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR && !st.storage_ok);
    g_nvs.fail_set_idx = -1;

    /* Reset erase failure reports CTAP2_ERR_OTHER and leaves storage in
     * error; a retry succeeds. */
    g_nvs.fail_erase = true;
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x600Cu, reset_req,
                                     sizeof(reset_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1);
    CHECK(g_p.resp_len == 1u && g_p.resp[0] == FIDO_CTAP2_ERR_OTHER);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_STORAGE_ERROR && !st.storage_ok);
    g_nvs.fail_erase = false;
    ct2_prepare_prompt(FIDO_SERVICE_PROMPT_CONFIRMED);
    CHECK(call_handler_cbor_deferred(0x600Du, reset_req,
                                     sizeof(reset_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.resp_len == 2u &&
          g_p.resp[0] == FIDO_CTAP2_OK && g_p.resp[1] == 0xA0u);
    fido_service_core_get_status(&g_core, &st);
    CHECK(st.lifecycle == FIDO_SERVICE_READY && st.storage_ok);

    /* Disabled policy returns OPERATION_DENIED before prompting while
     * getInfo remains available. */
    uint32_t seq = fido_service_core_request_enable(&g_core, false);
    run_worker();
    int enable_rc = FIDO_OK;
    CHECK(fido_service_core_enable_completed(&g_core, seq, &enable_rc) &&
          enable_rc == FIDO_OK);
    ct2_build_mc(&req, "example.com", 0);
    g_p.wait_calls = 0;
    CHECK(call_handler_cbor_deferred(0x600Eu, req.b, (uint16_t)req.n) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 && g_p.wait_calls == 0);
    CHECK(g_p.resp_len == 1u &&
          g_p.resp[0] == FIDO_CTAP2_ERR_OPERATION_DENIED);
    CHECK(!g_p.prompt_active);
    CHECK(call_handler_cbor_deferred(0x600Fu, getinfo_req,
                                     sizeof(getinfo_req)) ==
          FIDO_CTAPHID_HANDLER_DEFER);
    run_worker();
    CHECK(g_p.deferred_respond_calls == 1 &&
          g_p.resp[0] == FIDO_CTAP2_OK);
    seq = fido_service_core_request_enable(&g_core, true);
    run_worker();
    CHECK(fido_service_core_enable_completed(&g_core, seq, &enable_rc) &&
          enable_rc == FIDO_OK);
}

int main(void)
{
    test_init_states_and_storage_error_policy();
    test_register_login_and_success_outcome();
    test_presence_results_and_keepalive();
    test_transport_cancel_and_bounded_wait();
    test_post_confirm_feedback_failures();
    test_enable_disable_jobs_and_disabled_policy();
    test_reset_during_prompt_and_idle();
    test_handler_contracts_and_immediate_paths();
    test_ctap2_service_flows();
    if (failures > 0) {
        fprintf(stderr, "FIDO service core tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS FIDO service core orchestration tests\n");
    return 0;
}
