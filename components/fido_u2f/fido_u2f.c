/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * FIDO U2F / CTAP1 raw message APDU responder.
 */

#include "fido_u2f.h"

#include <string.h>

#include <mbedtls/ecdsa.h>

#include "fido_attest.h"
#include "fido_crypto.h"
#include "fido_keyhandle.h"

#define SESSION_STATE_IDLE 0u
#define SESSION_STATE_PENDING 1u
#define SESSION_STATE_RESPONSE 2u
#define SESSION_STATE_CANCELLED 3u

_Static_assert(FIDO_U2F_MAX_RESPONSE >= 850u,
               "response buffer must fit maximum REGISTER response");
_Static_assert(FIDO_ATT_CERT_MAX == 640u, "certificate cap is part of response budget");
_Static_assert(FIDO_U2F_INS_VERSION == 0x03u &&
                   FIDO_U2F_INS_REGISTER == 0x01u &&
                   FIDO_U2F_INS_AUTHENTICATE == 0x02u,
               "U2F INS values must match FIDO U2F 1.2");
_Static_assert(FIDO_U2F_P1_CHECK_ONLY == 0x07u &&
                   FIDO_U2F_P1_AUTHENTICATE == 0x03u &&
                   FIDO_U2F_P1_DONT_ENFORCE_UP == 0x08u,
               "U2F AUTHENTICATE P1 values must match FIDO U2F 1.2");

static void set_sw(fido_u2f_session_t *session, uint16_t sw)
{
    session->response[0] = (uint8_t)(sw >> 8);
    session->response[1] = (uint8_t)sw;
    session->response_len = 2u;
    session->state = SESSION_STATE_RESPONSE;
}

static void set_sw_success(fido_u2f_session_t *session, uint16_t body_len)
{
    session->response[body_len] = (uint8_t)(FIDO_U2F_SW_NO_ERROR >> 8);
    session->response[body_len + 1u] = (uint8_t)FIDO_U2F_SW_NO_ERROR;
    session->response_len = (uint16_t)(body_len + 2u);
    session->state = SESSION_STATE_RESPONSE;
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/*
 * Parse ISO 7816-4 short or extended Lc/Le forms. The request data is
 * returned without copying. Trailing bytes beyond a valid Le are rejected.
 */
static uint16_t parse_apdu_lengths(const uint8_t *apdu, size_t len,
                                   const uint8_t **data, size_t *data_len)
{
    *data = NULL;
    *data_len = 0u;
    if (len < 4u) {
        return FIDO_U2F_SW_WRONG_LENGTH;
    }
    if (len == 4u) {
        return FIDO_U2F_SW_NO_ERROR;
    }

    uint8_t b4 = apdu[4];
    if (b4 != 0u) {
        /* Short form: CLA INS P1 P2 Lc data [Le]. Lc is 1..255. */
        size_t lc = b4;
        if (len < 5u + lc) {
            return FIDO_U2F_SW_WRONG_LENGTH;
        }
        size_t rem = len - (5u + lc);
        if (rem > 1u) {
            return FIDO_U2F_SW_WRONG_LENGTH;
        }
        *data = apdu + 5u;
        *data_len = lc;
        return FIDO_U2F_SW_NO_ERROR;
    }

    /* b4 == 0. A 5-byte APDU with b4=0x00 is the short form with Le=0. */
    if (len == 5u) {
        return FIDO_U2F_SW_NO_ERROR;
    }
    /* Extended form needs at least 00 LcH LcL (7 bytes total). */
    if (len < 7u) {
        return FIDO_U2F_SW_WRONG_LENGTH;
    }
    size_t lc = ((size_t)apdu[5] << 8) | (size_t)apdu[6];
    if (lc == 0u) {
        /* Extended case 2E: CLA INS P1 P2 00 LeH LeL, no data. */
        if (len != 7u) {
            return FIDO_U2F_SW_WRONG_LENGTH;
        }
        return FIDO_U2F_SW_NO_ERROR;
    }
    if (lc > len - 7u) {
        return FIDO_U2F_SW_WRONG_LENGTH;
    }
    size_t rem = len - 7u - lc;
    if (rem > 2u) {
        return FIDO_U2F_SW_WRONG_LENGTH;
    }
    *data = apdu + 7u;
    *data_len = lc;
    return FIDO_U2F_SW_NO_ERROR;
}

int fido_u2f_openssh_app_hash(uint8_t out[FIDO_APP_HASH_SIZE])
{
    static const uint8_t ssh_application[4] = {'s', 's', 'h', ':'};
    return fido_sha256(ssh_application, sizeof(ssh_application), out);
}

static fido_u2f_start_result_t handle_version(fido_u2f_session_t *session,
                                              uint8_t p1, uint8_t p2,
                                              size_t data_len)
{
    if (p1 != 0u || p2 != 0u) {
        set_sw(session, FIDO_U2F_SW_WRONG_P1P2);
        return FIDO_U2F_START_RESPONSE;
    }
    if (data_len != 0u) {
        set_sw(session, FIDO_U2F_SW_WRONG_LENGTH);
        return FIDO_U2F_START_RESPONSE;
    }
    memcpy(session->response, FIDO_U2F_VERSION_STRING,
           FIDO_U2F_VERSION_STRING_LEN);
    set_sw_success(session, FIDO_U2F_VERSION_STRING_LEN);
    return FIDO_U2F_START_RESPONSE;
}

static bool identity_usable(const fido_u2f_ctx_t *ctx, bool need_cert)
{
    if (ctx == NULL || !ctx->storage_ok || ctx->master_key == NULL ||
        ctx->att_key_blob == NULL || ctx->rng.fn == NULL) {
        return false;
    }
    if (need_cert &&
        (ctx->att_cert == NULL || ctx->att_cert_len == 0u ||
         ctx->att_cert_len > FIDO_ATT_CERT_MAX)) {
        return false;
    }
    return true;
}

static fido_u2f_start_result_t handle_register(fido_u2f_session_t *session,
                                               const fido_u2f_ctx_t *ctx,
                                               uint8_t p1, uint8_t p2,
                                               const uint8_t *data,
                                               size_t data_len)
{
    if (p1 != 0u || p2 != 0u) {
        set_sw(session, FIDO_U2F_SW_WRONG_P1P2);
        return FIDO_U2F_START_RESPONSE;
    }
    if (data_len != FIDO_CHALLENGE_SIZE + FIDO_APP_HASH_SIZE) {
        set_sw(session, FIDO_U2F_SW_WRONG_LENGTH);
        return FIDO_U2F_START_RESPONSE;
    }
    if (!identity_usable(ctx, true)) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        return FIDO_U2F_START_RESPONSE;
    }
    if (!ctx->enabled) {
        set_sw(session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        return FIDO_U2F_START_RESPONSE;
    }

    memcpy(session->challenge, data, FIDO_CHALLENGE_SIZE);
    memcpy(session->app_id_hash, data + FIDO_CHALLENGE_SIZE,
           FIDO_APP_HASH_SIZE);
    session->has_key_handle = false;
    session->action = FIDO_U2F_ACTION_REGISTER;
    session->ctx = ctx;
    session->state = SESSION_STATE_PENDING;
    return FIDO_U2F_START_NEED_PRESENCE;
}

static bool unwrap_key_handle(const fido_u2f_ctx_t *ctx,
                              const uint8_t app_hash[FIDO_APP_HASH_SIZE],
                              const uint8_t handle[FIDO_KEY_HANDLE_SIZE])
{
    uint8_t scalar[FIDO_P256_SCALAR_SIZE];
    int rc = fido_keyhandle_unwrap(ctx->master_key, app_hash, handle, scalar);
    fido_zeroize(scalar, sizeof(scalar));
    return rc == FIDO_OK;
}

static fido_u2f_start_result_t handle_authenticate(
    fido_u2f_session_t *session, const fido_u2f_ctx_t *ctx, uint8_t p1,
    uint8_t p2, const uint8_t *data, size_t data_len)
{
    if (p2 != 0u) {
        set_sw(session, FIDO_U2F_SW_WRONG_P1P2);
        return FIDO_U2F_START_RESPONSE;
    }
    if (p1 == FIDO_U2F_P1_DONT_ENFORCE_UP) {
        /* Never allow the host to bypass physical user presence. */
        set_sw(session, FIDO_U2F_SW_WRONG_P1P2);
        return FIDO_U2F_START_RESPONSE;
    }
    if (p1 != FIDO_U2F_P1_CHECK_ONLY && p1 != FIDO_U2F_P1_AUTHENTICATE) {
        set_sw(session, FIDO_U2F_SW_WRONG_P1P2);
        return FIDO_U2F_START_RESPONSE;
    }
    if (data_len != FIDO_CHALLENGE_SIZE + FIDO_APP_HASH_SIZE + 1u +
                         FIDO_KEY_HANDLE_SIZE) {
        set_sw(session, FIDO_U2F_SW_WRONG_LENGTH);
        return FIDO_U2F_START_RESPONSE;
    }
    if (data[FIDO_CHALLENGE_SIZE + FIDO_APP_HASH_SIZE] !=
        FIDO_KEY_HANDLE_SIZE) {
        set_sw(session, FIDO_U2F_SW_WRONG_DATA);
        return FIDO_U2F_START_RESPONSE;
    }
    const uint8_t *challenge = data;
    const uint8_t *app_hash = data + FIDO_CHALLENGE_SIZE;
    const uint8_t *handle =
        data + FIDO_CHALLENGE_SIZE + FIDO_APP_HASH_SIZE + 1u;

    if (!ctx->storage_ok || ctx->master_key == NULL) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        return FIDO_U2F_START_RESPONSE;
    }

    /* Disabled policy is uniform after structural and storage validation:
     * both normal authenticate and check-only return 0x6985 without prompt,
     * key-handle unwrap, signature or counter. VERSION stays available. */
    if (!ctx->enabled) {
        set_sw(session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        return FIDO_U2F_START_RESPONSE;
    }

    if (p1 == FIDO_U2F_P1_CHECK_ONLY) {
        /* Validate the key handle/AEAD binding without prompt, signature or
         * counter. Valid handles return 0x6985; invalid fail with 0x6A80. */
        if (!unwrap_key_handle(ctx, app_hash, handle)) {
            set_sw(session, FIDO_U2F_SW_WRONG_DATA);
        } else {
            set_sw(session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        }
        return FIDO_U2F_START_RESPONSE;
    }
    /* Validate handle/appId before prompting (fail closed early). */
    if (!unwrap_key_handle(ctx, app_hash, handle)) {
        set_sw(session, FIDO_U2F_SW_WRONG_DATA);
        return FIDO_U2F_START_RESPONSE;
    }

    memcpy(session->challenge, challenge, FIDO_CHALLENGE_SIZE);
    memcpy(session->app_id_hash, app_hash, FIDO_APP_HASH_SIZE);
    memcpy(session->key_handle, handle, FIDO_KEY_HANDLE_SIZE);
    session->has_key_handle = true;
    session->action = FIDO_U2F_ACTION_LOGIN;
    session->ctx = ctx;
    session->state = SESSION_STATE_PENDING;
    return FIDO_U2F_START_NEED_PRESENCE;
}

fido_u2f_start_result_t fido_u2f_start(fido_u2f_session_t *session,
                                       const fido_u2f_ctx_t *ctx,
                                       const uint8_t *apdu, size_t apdu_len)
{
    if (session == NULL) {
        return FIDO_U2F_START_ERROR;
    }
    memset(session, 0, sizeof(*session));
    if (apdu == NULL || ctx == NULL) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        return FIDO_U2F_START_RESPONSE;
    }
    if (apdu_len > FIDO_U2F_MAX_APDU) {
        set_sw(session, FIDO_U2F_SW_WRONG_LENGTH);
        return FIDO_U2F_START_RESPONSE;
    }
    if (apdu_len < 4u) {
        set_sw(session, FIDO_U2F_SW_WRONG_LENGTH);
        return FIDO_U2F_START_RESPONSE;
    }
    if (apdu[0] != FIDO_U2F_CLA) {
        set_sw(session, FIDO_U2F_SW_CLA_NOT_SUPPORTED);
        return FIDO_U2F_START_RESPONSE;
    }

    uint8_t ins = apdu[1];
    uint8_t p1 = apdu[2];
    uint8_t p2 = apdu[3];
    if (ins != FIDO_U2F_INS_VERSION && ins != FIDO_U2F_INS_REGISTER &&
        ins != FIDO_U2F_INS_AUTHENTICATE) {
        set_sw(session, FIDO_U2F_SW_INS_NOT_SUPPORTED);
        return FIDO_U2F_START_RESPONSE;
    }

    const uint8_t *data = NULL;
    size_t data_len = 0u;
    uint16_t sw = parse_apdu_lengths(apdu, apdu_len, &data, &data_len);
    if (sw != FIDO_U2F_SW_NO_ERROR) {
        set_sw(session, sw);
        return FIDO_U2F_START_RESPONSE;
    }

    if (ins == FIDO_U2F_INS_VERSION) {
        return handle_version(session, p1, p2, data_len);
    }
    if (ins == FIDO_U2F_INS_REGISTER) {
        return handle_register(session, ctx, p1, p2, data, data_len);
    }
    return handle_authenticate(session, ctx, p1, p2, data, data_len);
}

static int confirm_register(fido_u2f_session_t *session)
{
    const fido_u2f_ctx_t *ctx = session->ctx;
    if (!identity_usable(ctx, true)) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        return FIDO_OK;
    }
    if (!ctx->enabled) {
        set_sw(session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        return FIDO_OK;
    }

    uint8_t scalar[FIDO_P256_SCALAR_SIZE];
    uint8_t pubkey[FIDO_P256_PUBKEY_SIZE];
    uint8_t key_handle[FIDO_KEY_HANDLE_SIZE];
    uint8_t att_scalar[FIDO_P256_SCALAR_SIZE];
    uint8_t signed_data[1u + FIDO_APP_HASH_SIZE + FIDO_CHALLENGE_SIZE +
                         FIDO_KEY_HANDLE_SIZE + FIDO_P256_PUBKEY_SIZE];
    uint8_t digest[32];
    uint8_t sig[MBEDTLS_ECDSA_MAX_LEN];
    size_t sig_len = 0u;
    memset(scalar, 0, sizeof(scalar));
    memset(pubkey, 0, sizeof(pubkey));
    memset(key_handle, 0, sizeof(key_handle));
    memset(att_scalar, 0, sizeof(att_scalar));
    memset(signed_data, 0, sizeof(signed_data));
    memset(digest, 0, sizeof(digest));
    memset(sig, 0, sizeof(sig));

    int rc = fido_ec_keygen(scalar, pubkey, &ctx->rng);
    if (rc == FIDO_OK) {
        rc = fido_keyhandle_wrap(ctx->master_key, session->app_id_hash, scalar,
                                 &ctx->rng, key_handle);
    }
    if (rc == FIDO_OK) {
        rc = fido_attest_unwrap_key(ctx->master_key, ctx->att_key_blob,
                                    att_scalar);
    }
    if (rc == FIDO_OK) {
        signed_data[0] = 0x00u; /* registration reserved prefix */
        memcpy(signed_data + 1u, session->app_id_hash, FIDO_APP_HASH_SIZE);
        memcpy(signed_data + 1u + FIDO_APP_HASH_SIZE, session->challenge,
               FIDO_CHALLENGE_SIZE);
        memcpy(signed_data + 1u + FIDO_APP_HASH_SIZE + FIDO_CHALLENGE_SIZE,
               key_handle, FIDO_KEY_HANDLE_SIZE);
        memcpy(signed_data + 1u + FIDO_APP_HASH_SIZE + FIDO_CHALLENGE_SIZE +
                   FIDO_KEY_HANDLE_SIZE,
               pubkey, FIDO_P256_PUBKEY_SIZE);
        rc = fido_sha256(signed_data, sizeof(signed_data), digest);
    }
    if (rc == FIDO_OK) {
        rc = fido_ecdsa_sign_digest(att_scalar, digest, sig, sizeof(sig),
                                    &sig_len, &ctx->rng);
    }
    if (rc != FIDO_OK) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        goto cleanup;
    }

    uint16_t off = 0u;
    session->response[off++] = 0x05u; /* registration reserved byte */
    memcpy(session->response + off, pubkey, FIDO_P256_PUBKEY_SIZE);
    off = (uint16_t)(off + FIDO_P256_PUBKEY_SIZE);
    session->response[off++] = FIDO_KEY_HANDLE_SIZE;
    memcpy(session->response + off, key_handle, FIDO_KEY_HANDLE_SIZE);
    off = (uint16_t)(off + FIDO_KEY_HANDLE_SIZE);
    if (ctx->att_cert_len > FIDO_ATT_CERT_MAX ||
        (size_t)off + ctx->att_cert_len + sig_len + 2u >
            FIDO_U2F_MAX_RESPONSE) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        goto cleanup;
    }
    memcpy(session->response + off, ctx->att_cert, ctx->att_cert_len);
    off = (uint16_t)(off + ctx->att_cert_len);
    memcpy(session->response + off, sig, sig_len);
    off = (uint16_t)(off + sig_len);
    set_sw_success(session, off);

cleanup:
    fido_zeroize(scalar, sizeof(scalar));
    fido_zeroize(pubkey, sizeof(pubkey));
    fido_zeroize(key_handle, sizeof(key_handle));
    fido_zeroize(att_scalar, sizeof(att_scalar));
    fido_zeroize(signed_data, sizeof(signed_data));
    fido_zeroize(digest, sizeof(digest));
    fido_zeroize(sig, sizeof(sig));
    return FIDO_OK;
}

static int confirm_login(fido_u2f_session_t *session)
{
    const fido_u2f_ctx_t *ctx = session->ctx;
    if (!identity_usable(ctx, false) || ctx->counter_next == NULL) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        return FIDO_OK;
    }
    if (!ctx->enabled) {
        set_sw(session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        return FIDO_OK;
    }

    uint8_t scalar[FIDO_P256_SCALAR_SIZE];
    uint8_t signed_data[FIDO_APP_HASH_SIZE + 1u + 4u + FIDO_CHALLENGE_SIZE];
    uint8_t digest[32];
    uint8_t sig[MBEDTLS_ECDSA_MAX_LEN];
    size_t sig_len = 0u;
    uint32_t counter = 0u;
    memset(scalar, 0, sizeof(scalar));
    memset(signed_data, 0, sizeof(signed_data));
    memset(digest, 0, sizeof(digest));
    memset(sig, 0, sizeof(sig));

    int rc = fido_keyhandle_unwrap(ctx->master_key, session->app_id_hash,
                                   session->key_handle, scalar);
    if (rc != FIDO_OK) {
        set_sw(session, FIDO_U2F_SW_WRONG_DATA);
        goto cleanup;
    }
    rc = ctx->counter_next(ctx->counter_ctx, &counter);
    if (rc != FIDO_OK) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        goto cleanup;
    }

    memcpy(signed_data, session->app_id_hash, FIDO_APP_HASH_SIZE);
    signed_data[FIDO_APP_HASH_SIZE] = 0x01u; /* user presence */
    write_be32(signed_data + FIDO_APP_HASH_SIZE + 1u, counter);
    memcpy(signed_data + FIDO_APP_HASH_SIZE + 1u + 4u, session->challenge,
           FIDO_CHALLENGE_SIZE);
    rc = fido_sha256(signed_data, sizeof(signed_data), digest);
    if (rc == FIDO_OK) {
        rc = fido_ecdsa_sign_digest(scalar, digest, sig, sizeof(sig), &sig_len,
                                    &ctx->rng);
    }
    if (rc != FIDO_OK) {
        set_sw(session, FIDO_U2F_SW_INTERNAL_ERROR);
        goto cleanup;
    }

    session->response[0] = 0x01u; /* user presence */
    write_be32(session->response + 1u, counter);
    memcpy(session->response + 5u, sig, sig_len);
    set_sw_success(session, (uint16_t)(5u + sig_len));

cleanup:
    fido_zeroize(scalar, sizeof(scalar));
    fido_zeroize(signed_data, sizeof(signed_data));
    fido_zeroize(digest, sizeof(digest));
    fido_zeroize(sig, sizeof(sig));
    return FIDO_OK;
}

int fido_u2f_confirm(fido_u2f_session_t *session, fido_u2f_up_result_t up)
{
    if (session == NULL || session->state != SESSION_STATE_PENDING ||
        session->ctx == NULL) {
        return FIDO_ERR_STATE;
    }
    if (up != FIDO_U2F_UP_CONFIRMED) {
        /* Cancel, timeout, decline or prompt failure: conditions not
         * satisfied, no signature and no counter advance. */
        set_sw(session, FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED);
        fido_zeroize(session->challenge, sizeof(session->challenge));
        fido_zeroize(session->app_id_hash, sizeof(session->app_id_hash));
        fido_zeroize(session->key_handle, sizeof(session->key_handle));
        session->has_key_handle = false;
        return FIDO_OK;
    }

    int rc;
    if (session->action == FIDO_U2F_ACTION_REGISTER) {
        rc = confirm_register(session);
    } else if (session->action == FIDO_U2F_ACTION_LOGIN) {
        rc = confirm_login(session);
    } else {
        return FIDO_ERR_STATE;
    }

    /* Pending request bytes are no longer needed once a response exists. */
    fido_zeroize(session->challenge, sizeof(session->challenge));
    fido_zeroize(session->app_id_hash, sizeof(session->app_id_hash));
    fido_zeroize(session->key_handle, sizeof(session->key_handle));
    session->has_key_handle = false;
    return rc;
}

bool fido_u2f_session_needs_presence(const fido_u2f_session_t *session)
{
    return session != NULL && session->state == SESSION_STATE_PENDING;
}

bool fido_u2f_session_response_ready(const fido_u2f_session_t *session)
{
    return session != NULL && session->state == SESSION_STATE_RESPONSE;
}

fido_u2f_action_t fido_u2f_session_action(const fido_u2f_session_t *session)
{
    if (session == NULL || session->state != SESSION_STATE_PENDING) {
        return FIDO_U2F_ACTION_NONE;
    }
    return session->action;
}

const uint8_t *fido_u2f_session_app_hash(const fido_u2f_session_t *session)
{
    if (session == NULL || session->state != SESSION_STATE_PENDING) {
        return NULL;
    }
    return session->app_id_hash;
}

const uint8_t *fido_u2f_session_response(const fido_u2f_session_t *session,
                                         uint16_t *len)
{
    if (session == NULL || session->state != SESSION_STATE_RESPONSE ||
        len == NULL) {
        if (len != NULL) {
            *len = 0u;
        }
        return NULL;
    }
    *len = session->response_len;
    return session->response;
}

void fido_u2f_session_zeroize(fido_u2f_session_t *session)
{
    if (session != NULL) {
        fido_zeroize(session, sizeof(*session));
        session->state = SESSION_STATE_IDLE;
    }
}
