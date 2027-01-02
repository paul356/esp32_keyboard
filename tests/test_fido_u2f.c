/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure U2F/CTAP1 engine: OpenSSH appId hash, VERSION,
 * REGISTER/AUTHENTICATE wire layout and signatures, check-only, P1=0x08
 * rejection, presence cancel/timeout/decline, disabled/storage/counter
 * failures, APDU short/extended/malformed/fuzz inputs, counters across
 * reboots and session zeroization.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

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

/* ------------------------------------------------------------------------- */
/* Minimal in-memory NVS for store-backed engine tests.                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool meta;
    bool ctr;
    bool att_key;
    bool att_cert;
    uint8_t meta_buf[128];
    size_t meta_len;
    uint8_t ctr_buf[16];
    size_t ctr_len;
    uint8_t att_key_buf[64];
    size_t att_key_len;
    uint8_t att_cert_buf[FIDO_ATT_CERT_MAX];
    size_t att_cert_len;
} mem_nvs_t;

static mem_nvs_t g_nvs;

static void mem_nvs_reset(void)
{
    memset(&g_nvs, 0, sizeof(g_nvs));
}

static int mem_get_blob(void *ctx, const char *key, uint8_t *buf, size_t cap,
                        size_t *len)
{
    (void)ctx;
    const uint8_t *src = NULL;
    size_t src_len = 0;
    if (strcmp(key, FIDO_NVS_KEY_META) == 0 && g_nvs.meta) {
        src = g_nvs.meta_buf;
        src_len = g_nvs.meta_len;
    } else if (strcmp(key, FIDO_NVS_KEY_CTR) == 0 && g_nvs.ctr) {
        src = g_nvs.ctr_buf;
        src_len = g_nvs.ctr_len;
    } else if (strcmp(key, FIDO_NVS_KEY_ATT_KEY) == 0 && g_nvs.att_key) {
        src = g_nvs.att_key_buf;
        src_len = g_nvs.att_key_len;
    } else if (strcmp(key, FIDO_NVS_KEY_ATT_CERT) == 0 && g_nvs.att_cert) {
        src = g_nvs.att_cert_buf;
        src_len = g_nvs.att_cert_len;
    } else {
        return FIDO_ERR_NOT_FOUND;
    }
    if (src_len > cap) {
        return FIDO_ERR_FULL;
    }
    memcpy(buf, src, src_len);
    *len = src_len;
    return FIDO_OK;
}

static int mem_set_blob(void *ctx, const char *key, const uint8_t *data,
                        size_t len)
{
    (void)ctx;
    if (strcmp(key, FIDO_NVS_KEY_META) == 0) {
        if (len > sizeof(g_nvs.meta_buf)) {
            return FIDO_ERR_FULL;
        }
        memcpy(g_nvs.meta_buf, data, len);
        g_nvs.meta_len = len;
        g_nvs.meta = true;
    } else if (strcmp(key, FIDO_NVS_KEY_CTR) == 0) {
        if (len > sizeof(g_nvs.ctr_buf)) {
            return FIDO_ERR_FULL;
        }
        memcpy(g_nvs.ctr_buf, data, len);
        g_nvs.ctr_len = len;
        g_nvs.ctr = true;
    } else if (strcmp(key, FIDO_NVS_KEY_ATT_KEY) == 0) {
        if (len > sizeof(g_nvs.att_key_buf)) {
            return FIDO_ERR_FULL;
        }
        memcpy(g_nvs.att_key_buf, data, len);
        g_nvs.att_key_len = len;
        g_nvs.att_key = true;
    } else if (strcmp(key, FIDO_NVS_KEY_ATT_CERT) == 0) {
        if (len > sizeof(g_nvs.att_cert_buf)) {
            return FIDO_ERR_FULL;
        }
        memcpy(g_nvs.att_cert_buf, data, len);
        g_nvs.att_cert_len = len;
        g_nvs.att_cert = true;
    } else {
        return FIDO_ERR_STATE;
    }
    return FIDO_OK;
}

static int mem_erase_all(void *ctx)
{
    (void)ctx;
    bool meta = false;
    bool ctr = false;
    bool att_key = false;
    bool att_cert = false;
    (void)meta;
    (void)ctr;
    (void)att_key;
    (void)att_cert;
    memset(&g_nvs, 0, sizeof(g_nvs));
    return FIDO_OK;
}

static int mem_commit(void *ctx)
{
    (void)ctx;
    return FIDO_OK;
}

static const fido_store_ops_t MEM_OPS = {
    .ctx = NULL,
    .get_blob = mem_get_blob,
    .set_blob = mem_set_blob,
    .erase_all = mem_erase_all,
    .commit = mem_commit,
};

/* ------------------------------------------------------------------------- */
/* Fixture                                                                   */
/* ------------------------------------------------------------------------- */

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

typedef struct {
    fido_store_t store;
    test_rng_t rng_state;
    fido_rng_t rng;
    fido_u2f_ctx_t ctx;
    int counter_calls;
    bool fail_counter;
    int fail_code;
    uint32_t last_counter;
} fixture_t;

static int fixture_counter_cb(void *opaque, uint32_t *value)
{
    fixture_t *f = (fixture_t *)opaque;
    f->counter_calls++;
    if (f->fail_counter) {
        return f->fail_code;
    }
    int rc = fido_store_counter_next(&f->store, value);
    if (rc == FIDO_OK) {
        f->last_counter = *value;
    }
    return rc;
}

static void fixture_refresh_ctx(fixture_t *f)
{
    memset(&f->ctx, 0, sizeof(f->ctx));
    f->ctx.master_key = f->store.master_key;
    f->ctx.att_key_blob = f->store.att_key;
    f->ctx.att_cert = f->store.att_cert;
    f->ctx.att_cert_len = f->store.att_cert_len;
    f->ctx.enabled = f->store.enabled;
    f->ctx.storage_ok = f->store.storage_ok;
    f->ctx.rng = f->rng;
    f->ctx.counter_next = fixture_counter_cb;
    f->ctx.counter_ctx = f;
}

static int fixture_init(fixture_t *f, uint32_t seed)
{
    memset(f, 0, sizeof(*f));
    mem_nvs_reset();
    f->rng_state.state = seed;
    f->rng.fn = test_rng_cb;
    f->rng.ctx = &f->rng_state;
    int rc = fido_store_init(&f->store, &MEM_OPS, &f->rng);
    if (rc != FIDO_OK) {
        return rc;
    }
    fixture_refresh_ctx(f);
    return FIDO_OK;
}

static int fixture_reboot(fixture_t *f)
{
    memset(&f->store, 0, sizeof(f->store));
    int rc = fido_store_init(&f->store, &MEM_OPS, &f->rng);
    if (rc == FIDO_OK) {
        fixture_refresh_ctx(f);
    }
    return rc;
}

/* ------------------------------------------------------------------------- */
/* APDU/response helpers                                                     */
/* ------------------------------------------------------------------------- */

static const uint8_t SSH_APP_HASH[FIDO_APP_HASH_SIZE] = {
    0xe3, 0x06, 0x10, 0xe8, 0xa1, 0x62, 0x11, 0x59,
    0x60, 0xfe, 0x1e, 0xc2, 0x23, 0xe6, 0x52, 0x9c,
    0x9f, 0x4b, 0x6e, 0x80, 0x20, 0x0d, 0xcb, 0x5e,
    0x5c, 0x32, 0x1c, 0x8a, 0xf1, 0xe2, 0xb1, 0xbf,
};

static size_t build_short_apdu(uint8_t *out, uint8_t ins, uint8_t p1,
                               uint8_t p2, const uint8_t *data, size_t len,
                               bool with_le)
{
    size_t pos = 0;
    out[pos++] = 0x00u;
    out[pos++] = ins;
    out[pos++] = p1;
    out[pos++] = p2;
    out[pos++] = (uint8_t)len;
    if (len > 0u) {
        memcpy(out + pos, data, len);
        pos += len;
    }
    if (with_le) {
        out[pos++] = 0x00u;
    }
    return pos;
}

static size_t build_ext_apdu(uint8_t *out, uint8_t ins, uint8_t p1, uint8_t p2,
                             const uint8_t *data, size_t len)
{
    size_t pos = 0;
    out[pos++] = 0x00u;
    out[pos++] = ins;
    out[pos++] = p1;
    out[pos++] = p2;
    out[pos++] = 0x00u;
    out[pos++] = (uint8_t)(len >> 8);
    out[pos++] = (uint8_t)len;
    if (len > 0u) {
        memcpy(out + pos, data, len);
        pos += len;
    }
    out[pos++] = 0x00u;
    out[pos++] = 0x00u;
    return pos;
}

static bool response_sw(const uint8_t *resp, uint16_t len, uint16_t sw)
{
    return resp != NULL && len >= 2u && resp[len - 2u] == (uint8_t)(sw >> 8) &&
           resp[len - 1u] == (uint8_t)sw;
}

static void check_sw(fido_u2f_session_t *session, uint16_t sw)
{
    uint16_t len = 0;
    const uint8_t *resp = fido_u2f_session_response(session, &len);
    CHECK(resp != NULL);
    CHECK(response_sw(resp, len, sw));
    if (sw != FIDO_U2F_SW_NO_ERROR) {
        CHECK(len == 2u);
    }
}

static size_t build_register_data(uint8_t data[64], const uint8_t challenge[32],
                                  const uint8_t app_hash[32])
{
    memcpy(data, challenge, 32u);
    memcpy(data + 32u, app_hash, 32u);
    return 64u;
}

static size_t build_auth_data(uint8_t data[129], const uint8_t challenge[32],
                              const uint8_t app_hash[32],
                              const uint8_t handle[64])
{
    memcpy(data, challenge, 32u);
    memcpy(data + 32u, app_hash, 32u);
    data[64] = 64u;
    memcpy(data + 65u, handle, 64u);
    return 129u;
}

static int verify_hash_with_cert(const uint8_t *cert, size_t cert_len,
                                 const uint8_t digest[32], const uint8_t *sig,
                                 size_t sig_len)
{
    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    int rc = mbedtls_x509_crt_parse_der(&crt, cert, cert_len);
    if (rc == 0) {
        rc = mbedtls_pk_verify(&crt.pk, MBEDTLS_MD_SHA256, digest, 32, sig,
                               sig_len);
    }
    mbedtls_x509_crt_free(&crt);
    return rc;
}

typedef struct {
    uint8_t pubkey[65];
    uint8_t handle[64];
    uint8_t cert[FIDO_ATT_CERT_MAX];
    uint16_t cert_len;
    uint16_t response_len;
    uint8_t response[FIDO_U2F_MAX_RESPONSE];
} registered_t;

static void register_key(fixture_t *f, const uint8_t challenge[32],
                         registered_t *out, bool use_short)
{
    uint8_t data[64];
    build_register_data(data, challenge, SSH_APP_HASH);
    uint8_t apdu[200];
    size_t apdu_len = use_short
                          ? build_short_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0,
                                             data, sizeof(data), true)
                          : build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0,
                                           data, sizeof(data));
    fido_u2f_session_t session;
    fido_u2f_start_result_t start =
        fido_u2f_start(&session, &f->ctx, apdu, apdu_len);
    CHECK(start == FIDO_U2F_START_NEED_PRESENCE);
    CHECK(fido_u2f_session_action(&session) == FIDO_U2F_ACTION_REGISTER);
    CHECK(fido_u2f_confirm(&session, FIDO_U2F_UP_CONFIRMED) == FIDO_OK);
    uint16_t len = 0;
    const uint8_t *resp = fido_u2f_session_response(&session, &len);
    CHECK(resp != NULL && response_sw(resp, len, FIDO_U2F_SW_NO_ERROR));
    CHECK(len > 5u + 65u + 1u + 64u + 2u + 50u);
    CHECK(resp[0] == 0x05u);
    CHECK(resp[1] == 0x04u);
    memcpy(out->pubkey, resp + 1u, 65u);
    CHECK(resp[66] == 64u);
    memcpy(out->handle, resp + 67u, 64u);
    const uint8_t *cert = resp + 131u;
    size_t cert_region = (size_t)len - 2u - 131u;
    CHECK(cert_region > 60u);
    /* Find the DER length from the header (0x30 0x82 len_hi len_lo). */
    CHECK(cert[0] == 0x30u && cert[1] == 0x82u);
    size_t der_len = 4u + ((size_t)cert[2] << 8) + cert[3];
    CHECK(der_len == f->store.att_cert_len);
    CHECK(der_len + 4u <= cert_region + 4u);
    CHECK(cert_region >= der_len + 8u);
    size_t sig_len = cert_region - der_len;
    CHECK(sig_len > 0u && sig_len <= 72u);
    CHECK(memcmp(cert, f->store.att_cert, der_len) == 0);
    out->cert_len = (uint16_t)der_len;
    memcpy(out->cert, cert, der_len);
    out->response_len = len;
    memcpy(out->response, resp, len);

    /* Verify the REGISTER signature with the attestation certificate. */
    uint8_t signed_data[1u + 32u + 32u + 64u + 65u];
    signed_data[0] = 0x00u;
    memcpy(signed_data + 1u, SSH_APP_HASH, 32u);
    memcpy(signed_data + 33u, challenge, 32u);
    memcpy(signed_data + 65u, out->handle, 64u);
    memcpy(signed_data + 129u, out->pubkey, 65u);
    uint8_t digest[32];
    const mbedtls_md_info_t *md =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    CHECK(md != NULL && mbedtls_md(md, signed_data, sizeof(signed_data),
                                   digest) == 0);
    CHECK(verify_hash_with_cert(out->cert, out->cert_len, digest,
                                cert + der_len, sig_len) == 0);

    /* The returned key handle wraps the matching credential scalar. */
    uint8_t scalar[32];
    CHECK(fido_keyhandle_unwrap(f->store.master_key, SSH_APP_HASH, out->handle,
                                scalar) == FIDO_OK);
    uint8_t pub[65];
    CHECK(fido_ec_pubkey_from_scalar(scalar, pub, &f->rng) == FIDO_OK);
    CHECK(memcmp(pub, out->pubkey, sizeof(pub)) == 0);
    fido_zeroize(scalar, sizeof(scalar));
    fido_zeroize(pub, sizeof(pub));
    fido_u2f_session_zeroize(&session);
}

static void authenticate_key(fixture_t *f, const registered_t *reg,
                             const uint8_t challenge[32],
                             fido_u2f_up_result_t up, uint32_t expected_counter,
                             bool expect_success)
{
    uint8_t data[129];
    build_auth_data(data, challenge, SSH_APP_HASH, reg->handle);
    uint8_t apdu[160];
    size_t apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                                     FIDO_U2F_P1_AUTHENTICATE, 0, data,
                                     sizeof(data));
    fido_u2f_session_t session;
    fido_u2f_start_result_t start =
        fido_u2f_start(&session, &f->ctx, apdu, apdu_len);
    CHECK(start == FIDO_U2F_START_NEED_PRESENCE);
    CHECK(fido_u2f_session_action(&session) == FIDO_U2F_ACTION_LOGIN);
    CHECK(fido_u2f_confirm(&session, up) == FIDO_OK);
    uint16_t len = 0;
    const uint8_t *resp = fido_u2f_session_response(&session, &len);
    if (!expect_success) {
        CHECK(resp != NULL && len == 2u);
        CHECK(response_sw(resp, len, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED));
        fido_u2f_session_zeroize(&session);
        return;
    }
    CHECK(resp != NULL && response_sw(resp, len, FIDO_U2F_SW_NO_ERROR));
    CHECK(len > 1u + 4u + 2u + 40u);
    CHECK(resp[0] == 0x01u);
    uint32_t counter = ((uint32_t)resp[1] << 24) | ((uint32_t)resp[2] << 16) |
                       ((uint32_t)resp[3] << 8) | (uint32_t)resp[4];
    CHECK(counter == expected_counter);
    uint8_t signed_data[32u + 1u + 4u + 32u];
    memcpy(signed_data, SSH_APP_HASH, 32u);
    signed_data[32] = 0x01u;
    memcpy(signed_data + 33u, resp + 1u, 4u);
    memcpy(signed_data + 37u, challenge, 32u);
    uint8_t digest[32];
    const mbedtls_md_info_t *md =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    CHECK(md != NULL && mbedtls_md(md, signed_data, sizeof(signed_data),
                                   digest) == 0);
    size_t sig_len = len - 2u - 5u;
    CHECK(sig_len > 0u && sig_len <= 72u);
    CHECK(fido_ecdsa_verify_digest(reg->pubkey, digest, resp + 5u, sig_len) ==
          FIDO_OK);
    fido_u2f_session_zeroize(&session);
}

static void fill_challenge(uint8_t challenge[32], uint8_t seed)
{
    for (size_t i = 0; i < 32; i++) {
        challenge[i] = (uint8_t)(seed + i);
    }
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_app_hash_and_version(void)
{
    fixture_t f;
    CHECK(fixture_init(&f, 0x1001u) == FIDO_OK);

    uint8_t app_hash[32];
    CHECK(fido_u2f_openssh_app_hash(app_hash) == FIDO_OK);
    CHECK(memcmp(app_hash, SSH_APP_HASH, sizeof(SSH_APP_HASH)) == 0);
    static const uint8_t expected[] = {
        0xe3, 0x06, 0x10, 0xe8, 0xa1, 0x62, 0x11, 0x59,
    };
    CHECK(memcmp(app_hash, expected, sizeof(expected)) == 0);
    /* Prompt identity string: "App " + first 8 bytes lowercase hex. */
    char app_line[32];
    snprintf(app_line, sizeof(app_line), "App %02x%02x%02x%02x%02x%02x%02x%02x",
             app_hash[0], app_hash[1], app_hash[2], app_hash[3], app_hash[4],
             app_hash[5], app_hash[6], app_hash[7]);
    CHECK(strcmp(app_line, "App e30610e8a1621159") == 0);

    fido_u2f_session_t session;
    /* Short Le=0 VERSION. */
    const uint8_t version_short[] = {0x00, 0x03, 0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, version_short,
                         sizeof(version_short)) == FIDO_U2F_START_RESPONSE);
    uint16_t len = 0;
    const uint8_t *resp = fido_u2f_session_response(&session, &len);
    CHECK(resp != NULL && len == 8u);
    CHECK(memcmp(resp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(resp, len, FIDO_U2F_SW_NO_ERROR));

    /* Case 1 (no Lc/Le) and extended case 2E forms. */
    const uint8_t version_nole[] = {0x00, 0x03, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, version_nole,
                         sizeof(version_nole)) == FIDO_U2F_START_RESPONSE);
    resp = fido_u2f_session_response(&session, &len);
    CHECK(resp != NULL && len == 8u && memcmp(resp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(resp, len, FIDO_U2F_SW_NO_ERROR));

    const uint8_t version_ext[] = {0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, version_ext,
                         sizeof(version_ext)) == FIDO_U2F_START_RESPONSE);
    resp = fido_u2f_session_response(&session, &len);
    CHECK(resp != NULL && len == 8u && memcmp(resp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(resp, len, FIDO_U2F_SW_NO_ERROR));

    /* VERSION remains available while disabled / storage-failed (documented
     * capability probe: no prompt, no user presence, no counter, no secret). */
    f.ctx.enabled = false;
    f.ctx.storage_ok = false;
    CHECK(fido_u2f_start(&session, &f.ctx, version_short,
                         sizeof(version_short)) == FIDO_U2F_START_RESPONSE);
    resp = fido_u2f_session_response(&session, &len);
    CHECK(resp != NULL && len == 8u && memcmp(resp, "U2F_V2", 6u) == 0);
    f.ctx.enabled = true;
    f.ctx.storage_ok = true;

    /* Invalid P1/P2 and request data for VERSION. */
    const uint8_t bad_p1[] = {0x00, 0x03, 0x01, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, bad_p1, sizeof(bad_p1)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);
    const uint8_t bad_p2[] = {0x00, 0x03, 0x00, 0x01, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, bad_p2, sizeof(bad_p2)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);
    const uint8_t version_data[] = {0x00, 0x03, 0x00, 0x00, 0x01, 0x42};
    CHECK(fido_u2f_start(&session, &f.ctx, version_data,
                         sizeof(version_data)) == FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Malformed length forms. */
    const uint8_t len3[] = {0x00, 0x03, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, len3, sizeof(len3)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);
    const uint8_t len6[] = {0x00, 0x03, 0x00, 0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, len6, sizeof(len6)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);
    const uint8_t ext_trailing[] = {0x00, 0x03, 0x00, 0x00, 0x00,
                                    0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, ext_trailing,
                         sizeof(ext_trailing)) == FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    CHECK(f.counter_calls == 0);
}

static void test_register_and_authenticate(void)
{
    fixture_t f;
    CHECK(fixture_init(&f, 0x22220001u) == FIDO_OK);

    uint8_t challenge1[32];
    fill_challenge(challenge1, 0x10);
    registered_t reg;
    register_key(&f, challenge1, &reg, false);
    CHECK(f.counter_calls == 0);
    CHECK(fido_store_counter_value(&f.store) == 0u);

    /* Repeated REGISTER returns the same stored certificate but a fresh key
     * handle/public key. */
    uint8_t challenge2[32];
    fill_challenge(challenge2, 0x40);
    registered_t reg2;
    register_key(&f, challenge2, &reg2, true);
    CHECK(reg2.cert_len == reg.cert_len);
    CHECK(memcmp(reg2.cert, reg.cert, reg.cert_len) == 0);
    CHECK(memcmp(reg2.handle, reg.handle, 64u) != 0);
    CHECK(memcmp(reg2.pubkey, reg.pubkey, 65u) != 0);

    /* AUTHENTICATE P1=0x03 requires presence and signs appIdHash || 0x01 ||
     * counter || challenge; counter starts at 0. */
    uint8_t auth_challenge[32];
    fill_challenge(auth_challenge, 0x70);
    authenticate_key(&f, &reg, auth_challenge, FIDO_U2F_UP_CONFIRMED, 0u,
                     true);
    CHECK(f.counter_calls == 1);
    CHECK(fido_store_counter_value(&f.store) == 1u);

    /* Check-only (P1=0x07): valid handle -> 0x6985 no prompt/counter/sig. */
    uint8_t data[129];
    build_auth_data(data, auth_challenge, SSH_APP_HASH, reg.handle);
    uint8_t apdu[200];
    size_t apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                                     FIDO_U2F_P1_CHECK_ONLY, 0, data,
                                     sizeof(data));
    fido_u2f_session_t session;
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    CHECK(f.counter_calls == 1);
    CHECK(fido_store_counter_value(&f.store) == 1u);

    /* Check-only invalid handle / wrong appId / tamper -> 0x6A80. */
    uint8_t bad_data[129];
    memcpy(bad_data, data, sizeof(bad_data));
    bad_data[100] ^= 0x01u;
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data,
                              sizeof(bad_data));
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_DATA);

    uint8_t wrong_app[32];
    memcpy(wrong_app, SSH_APP_HASH, sizeof(wrong_app));
    wrong_app[0] ^= 0x01u;
    build_auth_data(bad_data, auth_challenge, wrong_app, reg.handle);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data,
                              sizeof(bad_data));
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_DATA);

    /* keyHandleLen != 64 and data length mismatches. */
    build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
    bad_data[64] = 63u;
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data,
                              sizeof(bad_data));
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_DATA);

    build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data, 128u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* P1=0x08 (dont-enforce-UP) is rejected with 0x6B00: host can never
     * bypass physical user presence. */
    build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_DONT_ENFORCE_UP, 0, bad_data,
                              sizeof(bad_data));
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);
    CHECK(f.counter_calls == 1);

    /* Other invalid P1 / P2. */
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE, 0x04u, 0,
                              bad_data, sizeof(bad_data));
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_AUTHENTICATE, 0x01u, bad_data,
                              sizeof(bad_data));
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);

    /* Presence cancel/timeout/decline/error on both REGISTER and
     * AUTHENTICATE: 0x6985 only, no counter advance, no signature. */
    const fido_u2f_up_result_t non_confirm[] = {
        FIDO_U2F_UP_CANCELLED, FIDO_U2F_UP_TIMED_OUT, FIDO_U2F_UP_DECLINED,
        FIDO_U2F_UP_ERROR,
    };
    for (size_t i = 0; i < 4; i++) {
        uint8_t reg_data[64];
        fill_challenge(challenge1, (uint8_t)(0x90 + i));
        build_register_data(reg_data, challenge1, SSH_APP_HASH);
        apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0,
                                  reg_data, sizeof(reg_data));
        CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
              FIDO_U2F_START_NEED_PRESENCE);
        CHECK(fido_u2f_confirm(&session, non_confirm[i]) == FIDO_OK);
        check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);

        build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
        apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                                  FIDO_U2F_P1_AUTHENTICATE, 0, bad_data,
                                  sizeof(bad_data));
        CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
              FIDO_U2F_START_NEED_PRESENCE);
        uint32_t before = fido_store_counter_value(&f.store);
        int calls_before = f.counter_calls;
        CHECK(fido_u2f_confirm(&session, non_confirm[i]) == FIDO_OK);
        check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        CHECK(f.counter_calls == calls_before);
        CHECK(fido_store_counter_value(&f.store) == before);
        fido_u2f_session_zeroize(&session);
    }

    /* Disabled and storage-failure policy: no prompt, standard SW. */
    int calls_before_disabled = f.counter_calls;
    f.ctx.enabled = false;
    build_register_data(data, challenge1, SSH_APP_HASH);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0, data, 64u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_AUTHENTICATE, 0, bad_data, 129u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    CHECK(f.counter_calls == calls_before_disabled);
    /* Disabled check-only is uniform 0x6985 for valid and invalid handles
     * (no prompt, no AEAD unwrap, no counter, no signature). */
    build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data, 129u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    bad_data[100] ^= 0x01u;
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data, 129u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
    CHECK(f.counter_calls == calls_before_disabled);
    /* VERSION remains available while disabled. */
    const uint8_t disabled_version[] = {0x00, 0x03, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, disabled_version,
                         sizeof(disabled_version)) == FIDO_U2F_START_RESPONSE);
    uint16_t vlen = 0u;
    const uint8_t *vresp = fido_u2f_session_response(&session, &vlen);
    CHECK(vresp != NULL && vlen == 8u &&
          memcmp(vresp, "U2F_V2", 6u) == 0);
    CHECK(response_sw(vresp, vlen, FIDO_U2F_SW_NO_ERROR));
    f.ctx.enabled = true;

    f.ctx.storage_ok = false;
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0, data, 64u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_INTERNAL_ERROR);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_AUTHENTICATE, 0, bad_data, 129u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_INTERNAL_ERROR);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                              FIDO_U2F_P1_CHECK_ONLY, 0, bad_data, 129u);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_INTERNAL_ERROR);
    f.ctx.storage_ok = true;

    /* Counter storage/exhaustion error: no signature, 0x6F00, counter value
     * unchanged. */
    const int fail_codes[] = {FIDO_ERR_FULL, FIDO_ERR_IO, FIDO_ERR_EXHAUSTED};
    for (size_t i = 0; i < 3; i++) {
        f.fail_counter = true;
        f.fail_code = fail_codes[i];
        uint32_t before = fido_store_counter_value(&f.store);
        int calls_before_fail = f.counter_calls;
        build_auth_data(bad_data, auth_challenge, SSH_APP_HASH, reg.handle);
        apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_AUTHENTICATE,
                                  FIDO_U2F_P1_AUTHENTICATE, 0, bad_data,
                                  129u);
        CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
              FIDO_U2F_START_NEED_PRESENCE);
        CHECK(fido_u2f_confirm(&session, FIDO_U2F_UP_CONFIRMED) == FIDO_OK);
        check_sw(&session, FIDO_U2F_SW_INTERNAL_ERROR);
        CHECK(f.counter_calls == calls_before_fail + 1);
        CHECK(fido_store_counter_value(&f.store) == before);
        f.fail_counter = false;
        fido_u2f_session_zeroize(&session);
    }

    /* Counter sequence across 10 authentications then reboot: next value is
     * 256 (resumes at persisted P and persists 512 first). */
    for (uint32_t i = 1; i < 10u; i++) {
        uint8_t ch[32];
        fill_challenge(ch, (uint8_t)(0x20 + i));
        authenticate_key(&f, &reg, ch, FIDO_U2F_UP_CONFIRMED, i, true);
    }
    CHECK(fido_store_counter_value(&f.store) == 10u);

    CHECK(fixture_reboot(&f) == FIDO_OK);
    uint8_t ch_reboot[32];
    fill_challenge(ch_reboot, 0x55);
    authenticate_key(&f, &reg, ch_reboot, FIDO_U2F_UP_CONFIRMED, 256u, true);
    CHECK(fido_store_counter_value(&f.store) == 257u);
    uint32_t bound = 0;
    CHECK(g_nvs.ctr && g_nvs.ctr_len == 12u);
    bound = (uint32_t)g_nvs.ctr_buf[8] | ((uint32_t)g_nvs.ctr_buf[9] << 8) |
            ((uint32_t)g_nvs.ctr_buf[10] << 16) |
            ((uint32_t)g_nvs.ctr_buf[11] << 24);
    CHECK(bound == 512u);

    /* Same stored attestation certificate after reboot. */
    registered_t reg_reboot;
    uint8_t ch_reg[32];
    fill_challenge(ch_reg, 0x77);
    register_key(&f, ch_reg, &reg_reboot, false);
    CHECK(reg_reboot.cert_len == reg.cert_len);
    CHECK(memcmp(reg_reboot.cert, reg.cert, reg.cert_len) == 0);
}

static void test_zero_challenge_application_permitted(void)
{
    fixture_t f;
    CHECK(fixture_init(&f, 0x33330001u) == FIDO_OK);
    uint8_t zeros[64];
    memset(zeros, 0, sizeof(zeros));
    uint8_t apdu[100];
    size_t apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0,
                                     zeros, sizeof(zeros));
    fido_u2f_session_t session;
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_NEED_PRESENCE);
    CHECK(fido_u2f_confirm(&session, FIDO_U2F_UP_CONFIRMED) == FIDO_OK);
    uint16_t len = 0;
    const uint8_t *resp = fido_u2f_session_response(&session, &len);
    CHECK(resp != NULL && response_sw(resp, len, FIDO_U2F_SW_NO_ERROR));
    fido_u2f_session_zeroize(&session);
}

static void test_malformed_apdu_and_fuzz(void)
{
    fixture_t f;
    CHECK(fixture_init(&f, 0x44440001u) == FIDO_OK);
    fido_u2f_session_t session;

    /* Unsupported CLA / INS. */
    const uint8_t bad_cla[] = {0x80, 0x03, 0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, bad_cla, sizeof(bad_cla)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_CLA_NOT_SUPPORTED);
    const uint8_t bad_ins[] = {0x00, 0x04, 0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, bad_ins, sizeof(bad_ins)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_INS_NOT_SUPPORTED);

    uint8_t data[160];
    fill_challenge(data, 0x01);
    memcpy(data + 32, SSH_APP_HASH, 32);
    data[64] = 64;
    memset(data + 65, 0x5A, 64);

    /* Short Lc=0 when data expected -> wrong length. */
    const uint8_t reg_lc0[] = {0x00, 0x01, 0x00, 0x00, 0x00};
    CHECK(fido_u2f_start(&session, &f.ctx, reg_lc0, sizeof(reg_lc0)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Truncated short APDU (Lc=64, only 10 data bytes present). */
    uint8_t apdu[200];
    size_t apdu_len = build_short_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0,
                                       data, 64, true);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len - 20) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Trailing extra bytes beyond Le in short and extended forms. */
    apdu[apdu_len] = 0xAA;
    apdu[apdu_len + 1] = 0xBB;
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len + 2u) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0, data, 64);
    apdu[apdu_len] = 0xAA;
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len + 1u) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Overflowing extended Lc (0xFFFF) and Lc=0 extended with trailing. */
    uint8_t overflow[16] = {0x00, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF};
    CHECK(fido_u2f_start(&session, &f.ctx, overflow, 10u) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Invalid P1/P2 for REGISTER. */
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0x01, 0, data, 64);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0x01, data, 64);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_P1P2);
    apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0, data, 63);
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Oversized APDU buffer (FIDO_U2F_MAX_APDU + 1) rejected without parse. */
    static uint8_t huge[FIDO_U2F_MAX_APDU + 1u];
    memset(huge, 0, sizeof(huge));
    huge[0] = 0x00;
    huge[1] = 0x01;
    CHECK(fido_u2f_start(&session, &f.ctx, huge, sizeof(huge)) ==
          FIDO_U2F_START_RESPONSE);
    check_sw(&session, FIDO_U2F_SW_WRONG_LENGTH);

    /* Fuzz-ish arbitrary CTAPHID MSG payloads up to the 7609-byte maximum:
     * never crash/OOB, never sign, never touch counter for malformed input. */
    static uint8_t fuzz[7609];
    const size_t sizes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 64, 70, 73, 80, 129,
                            135, 255, 256, 512, 1024, 1025, 4096, 7609};
    uint32_t prng = 0x9E3779B9u;
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        size_t n = sizes[s];
        for (size_t i = 0; i < n; i++) {
            prng ^= prng << 13;
            prng ^= prng >> 17;
            prng ^= prng << 5;
            fuzz[i] = (uint8_t)prng;
        }
        fido_u2f_start_result_t start =
            fido_u2f_start(&session, &f.ctx, fuzz, n);
        CHECK(start == FIDO_U2F_START_RESPONSE ||
              start == FIDO_U2F_START_NEED_PRESENCE);
        if (start == FIDO_U2F_START_RESPONSE) {
            uint16_t len = 0;
            const uint8_t *resp = fido_u2f_session_response(&session, &len);
            CHECK(resp != NULL && len >= 2u &&
                  len <= FIDO_U2F_MAX_RESPONSE);
        } else {
            /* Random bytes happened to be a valid pending request; cancel it
             * so no signature/counter side effect occurs. */
            CHECK(fido_u2f_confirm(&session, FIDO_U2F_UP_CANCELLED) ==
                  FIDO_OK);
        }
        fido_u2f_session_zeroize(&session);
    }
    CHECK(f.counter_calls == 0);
    CHECK(fido_store_counter_value(&f.store) == 0u);
}

static void test_session_zeroization(void)
{
    fixture_t f;
    CHECK(fixture_init(&f, 0x55550001u) == FIDO_OK);
    uint8_t challenge[32];
    fill_challenge(challenge, 0x11);
    uint8_t data[64];
    build_register_data(data, challenge, SSH_APP_HASH);
    uint8_t apdu[100];
    size_t apdu_len = build_ext_apdu(apdu, FIDO_U2F_INS_REGISTER, 0, 0, data,
                                     sizeof(data));
    fido_u2f_session_t session;
    CHECK(fido_u2f_start(&session, &f.ctx, apdu, apdu_len) ==
          FIDO_U2F_START_NEED_PRESENCE);
    CHECK(fido_u2f_session_needs_presence(&session));
    CHECK(memcmp(fido_u2f_session_app_hash(&session), SSH_APP_HASH, 32) == 0);
    fido_u2f_session_zeroize(&session);
    CHECK(!fido_u2f_session_needs_presence(&session));
    CHECK(!fido_u2f_session_response_ready(&session));
    CHECK(fido_u2f_session_action(&session) == FIDO_U2F_ACTION_NONE);
    CHECK(session.challenge[0] == 0 && session.app_id_hash[0] == 0 &&
          session.key_handle[0] == 0 && session.response[0] == 0 &&
          session.response_len == 0);

    /* Confirm after zeroize is an error, not a signature. */
    CHECK(fido_u2f_confirm(&session, FIDO_U2F_UP_CONFIRMED) != FIDO_OK);
    CHECK(f.counter_calls == 0);
}

int main(void)
{
    test_app_hash_and_version();
    test_register_and_authenticate();
    test_zero_challenge_application_permitted();
    test_malformed_apdu_and_fuzz();
    test_session_zeroization();
    if (failures > 0) {
        fprintf(stderr, "FIDO U2F engine tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS FIDO U2F engine tests\n");
    return 0;
}
