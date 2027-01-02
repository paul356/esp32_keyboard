/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal CTAP2 authenticator engine.
 */

#include "fido_ctap2.h"

#include <string.h>

#include "fido_crypto.h"
#include "fido_ctap2_crypto.h"
#include "fido_ed25519.h"

#define CTAP2_SESSION_IDLE 0u
#define CTAP2_SESSION_PENDING 1u
#define CTAP2_SESSION_RESPONSE 2u

#define CTAP2_MAX_SIG_LEN 80u
#define CTAP2_MAX_AUTHDATA 384u
#define CTAP2_MAX_TBS (CTAP2_MAX_AUTHDATA + 32u)

static const uint8_t AAGUID[16] = {FIDO_CTAP2_AAGUID_BYTES};

static int map_cbor_rc(int rc)
{
    if (rc == FIDO_CBOR_OK) {
        return FIDO_CTAP2_OK;
    }
    if (rc == FIDO_CBOR_ERR_TYPE) {
        return FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    }
    return FIDO_CTAP2_ERR_INVALID_CBOR;
}

static bool text_equals(const char *text, size_t len, const char *want)
{
    size_t wlen = strlen(want);
    return len == wlen && memcmp(text, want, wlen) == 0;
}

static void set_status(fido_ctap2_session_t *s, uint8_t status)
{
    s->response[0] = status;
    s->response_len = 1u;
    s->state = CTAP2_SESSION_RESPONSE;
}

static fido_cbor_writer_t response_writer(fido_ctap2_session_t *s)
{
    fido_cbor_writer_t w;
    fido_cbor_writer_init(&w, s->response + 1u, sizeof(s->response) - 1u);
    s->response[0] = FIDO_CTAP2_OK;
    s->response_len = 1u;
    return w;
}

static int commit_writer(fido_ctap2_session_t *s, fido_cbor_writer_t *w)
{
    size_t len = 0u;
    if (fido_cbor_writer_finish(w, &len) != FIDO_CBOR_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_CRYPTO;
    }
    s->response_len = (uint16_t)(1u + len);
    s->state = CTAP2_SESSION_RESPONSE;
    return FIDO_OK;
}

static int write_bytes_at(uint8_t *out, size_t cap, size_t *off,
                          const uint8_t *data, size_t len)
{
    if (len > cap - *off) {
        return FIDO_ERR_FULL;
    }
    memcpy(out + *off, data, len);
    *off += len;
    return FIDO_OK;
}

static int append_cose_ed25519(uint8_t *out, size_t cap, const uint8_t pub[32],
                               size_t *written)
{
    fido_cbor_writer_t w;
    fido_cbor_writer_init(&w, out, cap);
    if (fido_cbor_write_map(&w, 4u) != FIDO_CBOR_OK ||
        fido_cbor_write_uint(&w, 1u) != FIDO_CBOR_OK ||
        fido_cbor_write_uint(&w, 1u) != FIDO_CBOR_OK ||
        fido_cbor_write_uint(&w, 3u) != FIDO_CBOR_OK ||
        fido_cbor_write_int64(&w, FIDO_CTAP2_ALG_EDDSA) != FIDO_CBOR_OK ||
        fido_cbor_write_nint(&w, 0u) != FIDO_CBOR_OK ||
        fido_cbor_write_uint(&w, 6u) != FIDO_CBOR_OK ||
        fido_cbor_write_nint(&w, 1u) != FIDO_CBOR_OK ||
        fido_cbor_write_bytes(&w, pub, 32u) != FIDO_CBOR_OK ||
        fido_cbor_end_map(&w) != FIDO_CBOR_OK) {
        return FIDO_ERR_CRYPTO;
    }
    size_t len = 0u;
    if (fido_cbor_writer_finish(&w, &len) != FIDO_CBOR_OK) {
        return FIDO_ERR_CRYPTO;
    }
    *written = len;
    return FIDO_OK;
}

static int write_cose_p256(fido_cbor_writer_t *w, const uint8_t pub[65],
                           int64_t alg)
{
    if (pub == NULL || pub[0] != 0x04u) {
        return FIDO_ERR_CRYPTO;
    }
    int rc = fido_cbor_write_map(w, 5u);
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(w, 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(w, 3u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_int64(w, alg);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_nint(w, 0u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_nint(w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(w, pub + 1u, 32u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_nint(w, 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(w, pub + 33u, 32u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(w);
    }
    return rc == FIDO_CBOR_OK ? FIDO_OK : FIDO_ERR_CRYPTO;
}

static int append_cose_p256(uint8_t *out, size_t cap, const uint8_t pub[65],
                            int64_t alg, size_t *written)
{
    fido_cbor_writer_t w;
    fido_cbor_writer_init(&w, out, cap);
    if (write_cose_p256(&w, pub, alg) != FIDO_OK) {
        return FIDO_ERR_CRYPTO;
    }
    size_t len = 0u;
    if (fido_cbor_writer_finish(&w, &len) != FIDO_CBOR_OK) {
        return FIDO_ERR_CRYPTO;
    }
    *written = len;
    return FIDO_OK;
}

static int parse_rp(fido_cbor_reader_t *r, uint8_t rp_hash[32])
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    const char *id = NULL;
    size_t id_len = 0u;
    bool have_id = false;
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        rc = fido_cbor_read_text(r, &key, &key_len);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (text_equals(key, key_len, "id")) {
            const char *val = NULL;
            size_t val_len = 0u;
            rc = fido_cbor_read_text(r, &val, &val_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (val_len == 0u || val_len > FIDO_CTAP2_MAX_RP_ID_LENGTH ||
                memchr(val, 0, val_len) != NULL) {
                return FIDO_CTAP2_ERR_INVALID_LENGTH;
            }
            id = val;
            id_len = val_len;
            have_id = true;
        } else if (text_equals(key, key_len, "name") ||
                   text_equals(key, key_len, "icon")) {
            const char *val = NULL;
            size_t val_len = 0u;
            rc = fido_cbor_read_text(r, &val, &val_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            (void)val;
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    if (!have_id) {
        return FIDO_CTAP2_ERR_MISSING_PARAMETER;
    }
    if (fido_sha256((const uint8_t *)id, id_len, rp_hash) != FIDO_OK) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    return FIDO_CTAP2_OK;
}

static int parse_user(fido_cbor_reader_t *r)
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool have_id = false;
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        rc = fido_cbor_read_text(r, &key, &key_len);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (text_equals(key, key_len, "id")) {
            const uint8_t *id = NULL;
            size_t id_len = 0u;
            rc = fido_cbor_read_bytes(r, &id, &id_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (id_len == 0u || id_len > FIDO_CTAP2_MAX_USER_ID_LENGTH) {
                return FIDO_CTAP2_ERR_INVALID_LENGTH;
            }
            have_id = true;
        } else if (text_equals(key, key_len, "name") ||
                   text_equals(key, key_len, "displayName") ||
                   text_equals(key, key_len, "icon")) {
            const char *val = NULL;
            size_t val_len = 0u;
            rc = fido_cbor_read_text(r, &val, &val_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    return have_id ? FIDO_CTAP2_OK : FIDO_CTAP2_ERR_MISSING_PARAMETER;
}

static int parse_pubkey_params(fido_cbor_reader_t *r, int64_t *chosen_alg)
{
    size_t count = 0u;
    int rc = fido_cbor_read_array_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    if (count > FIDO_CBOR_MAX_ITEMS) {
        return FIDO_CTAP2_ERR_INVALID_CBOR;
    }
    bool have_alg = false;
    int64_t chosen = 0;
    for (size_t i = 0; i < count; i++) {
        size_t entries = 0u;
        rc = fido_cbor_read_map_len(r, &entries);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        const char *type = NULL;
        size_t type_len = 0u;
        int64_t alg = 0;
        bool have_type = false;
        bool have_param_alg = false;
        for (size_t j = 0; j < entries; j++) {
            const char *key = NULL;
            size_t key_len = 0u;
            rc = fido_cbor_read_text(r, &key, &key_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (text_equals(key, key_len, "type")) {
                rc = fido_cbor_read_text(r, &type, &type_len);
                if (rc != FIDO_CBOR_OK) {
                    return map_cbor_rc(rc);
                }
                have_type = true;
            } else if (text_equals(key, key_len, "alg")) {
                rc = fido_cbor_read_int64(r, &alg);
                if (rc != FIDO_CBOR_OK) {
                    return map_cbor_rc(rc);
                }
                have_param_alg = true;
            } else {
                rc = fido_cbor_skip_item(r, 1u);
                if (rc != FIDO_CBOR_OK) {
                    return map_cbor_rc(rc);
                }
            }
        }
        if (!have_type || !have_param_alg) {
            return FIDO_CTAP2_ERR_MISSING_PARAMETER;
        }
        if (!have_alg && text_equals(type, type_len, "public-key") &&
            (alg == FIDO_CTAP2_ALG_ES256 || alg == FIDO_CTAP2_ALG_EDDSA)) {
            chosen = alg;
            have_alg = true;
        }
    }
    if (!have_alg) {
        return FIDO_CTAP2_ERR_UNSUPPORTED_ALGORITHM;
    }
    *chosen_alg = chosen;
    return FIDO_CTAP2_OK;
}

static int parse_descriptor(fido_cbor_reader_t *r, const uint8_t **id,
                            size_t *id_len, bool *is_public_key)
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool have_id = false;
    bool have_type = false;
    *is_public_key = false;
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        rc = fido_cbor_read_text(r, &key, &key_len);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (text_equals(key, key_len, "id")) {
            rc = fido_cbor_read_bytes(r, id, id_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            have_id = true;
        } else if (text_equals(key, key_len, "type")) {
            const char *type = NULL;
            size_t type_len = 0u;
            rc = fido_cbor_read_text(r, &type, &type_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            *is_public_key = text_equals(type, type_len, "public-key");
            have_type = true;
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    if (!have_id || !have_type) {
        return FIDO_CTAP2_ERR_MISSING_PARAMETER;
    }
    return FIDO_CTAP2_OK;
}

static int parse_exclude_list(const fido_ctap2_ctx_t *ctx,
                              const uint8_t rp_id_hash[32],
                              fido_cbor_reader_t *r, bool *excluded)
{
    size_t count = 0u;
    int rc = fido_cbor_read_array_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    if (count > FIDO_CTAP2_MAX_CREDENTIAL_COUNT) {
        return FIDO_CTAP2_ERR_LIMIT_EXCEEDED;
    }
    for (size_t i = 0; i < count; i++) {
        const uint8_t *id = NULL;
        size_t id_len = 0u;
        bool public_key = false;
        rc = parse_descriptor(r, &id, &id_len, &public_key);
        if (rc != FIDO_CTAP2_OK) {
            return rc;
        }
        if (public_key && id_len == FIDO_CTAP2_CRED_ID_SIZE &&
            ctx != NULL && ctx->master_key != NULL) {
            fido_ctap2_cred_t cred;
            if (fido_ctap2_cred_unwrap(ctx->master_key, rp_id_hash, id, id_len,
                                       &cred) == FIDO_OK) {
                *excluded = true;
            }
            fido_ctap2_cred_zeroize(&cred);
        }
    }
    return FIDO_CTAP2_OK;
}

static int parse_allow_list(const fido_ctap2_ctx_t *ctx,
                            const uint8_t rp_id_hash[32],
                            fido_cbor_reader_t *r, fido_ctap2_session_t *s,
                            bool *found)
{
    size_t count = 0u;
    int rc = fido_cbor_read_array_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    if (count > FIDO_CTAP2_MAX_CREDENTIAL_COUNT) {
        return FIDO_CTAP2_ERR_LIMIT_EXCEEDED;
    }
    for (size_t i = 0; i < count; i++) {
        const uint8_t *id = NULL;
        size_t id_len = 0u;
        bool public_key = false;
        rc = parse_descriptor(r, &id, &id_len, &public_key);
        if (rc != FIDO_CTAP2_OK) {
            return rc;
        }
        if (public_key && id_len == FIDO_CTAP2_CRED_ID_SIZE &&
            ctx != NULL && ctx->master_key != NULL) {
            fido_ctap2_cred_t cred;
            if (fido_ctap2_cred_unwrap(ctx->master_key, rp_id_hash, id, id_len,
                                       &cred) == FIDO_OK) {
                if (!*found) {
                    s->cred = cred;
                    memcpy(s->cred_id, id, id_len);
                    s->has_cred = true;
                    *found = true;
                }
                fido_ctap2_cred_zeroize(&cred);
            } else {
                fido_ctap2_cred_zeroize(&cred);
            }
        }
    }
    return FIDO_CTAP2_OK;
}

static int parse_options(fido_cbor_reader_t *r, bool make_credential)
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        rc = fido_cbor_read_text(r, &key, &key_len);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        bool known = text_equals(key, key_len, "rk") ||
                     text_equals(key, key_len, "uv") ||
                     text_equals(key, key_len, "up");
        if (!known) {
            /* Unknown option keys are treated as absent (forward-compat). */
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            continue;
        }
        bool value = false;
        rc = fido_cbor_read_bool(r, &value);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (text_equals(key, key_len, "rk")) {
            /* No resident/discoverable credential support. GetAssertion
             * rejects the rk option whenever present (CTAP2 6.2). */
            if (!make_credential || value) {
                return FIDO_CTAP2_ERR_UNSUPPORTED_OPTION;
            }
        } else if (text_equals(key, key_len, "uv")) {
            /* No built-in user verification method is implemented. */
            if (value) {
                return FIDO_CTAP2_ERR_INVALID_OPTION;
            }
        } else if (text_equals(key, key_len, "up")) {
            /* MakeCredential forbids up=false (INVALID_OPTION). GetAssertion
             * allows up=false for pre-flight/no-UP assertions, which this
             * authenticator intentionally does not implement, so it is a
             * known-but-unsupported option (UNSUPPORTED_OPTION). up=true is
             * assumed when absent. */
            if (!value) {
                return make_credential
                           ? FIDO_CTAP2_ERR_INVALID_OPTION
                           : FIDO_CTAP2_ERR_UNSUPPORTED_OPTION;
            }
        }
    }
    return FIDO_CTAP2_OK;
}

static int parse_mc_extensions(fido_cbor_reader_t *r, bool *hmac_requested)
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        rc = fido_cbor_read_text(r, &key, &key_len);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (text_equals(key, key_len, "hmac-secret")) {
            bool value = false;
            rc = fido_cbor_read_bool(r, &value);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            *hmac_requested = value;
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    return FIDO_CTAP2_OK;
}

static int parse_platform_cose_key(fido_cbor_reader_t *r, uint8_t peer_pub[65])
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool have_kty = false;
    bool have_alg = false;
    bool have_crv = false;
    bool have_x = false;
    bool have_y = false;
    uint8_t x[32];
    uint8_t y[32];
    memset(x, 0, sizeof(x));
    memset(y, 0, sizeof(y));
    for (size_t i = 0; i < count; i++) {
        int64_t key = 0;
        rc = fido_cbor_read_int64(r, &key);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (key == 1) {
            int64_t v = 0;
            rc = fido_cbor_read_int64(r, &v);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (v != 2) {
                return FIDO_CTAP2_ERR_INVALID_PARAMETER;
            }
            have_kty = true;
        } else if (key == 3) {
            int64_t v = 0;
            rc = fido_cbor_read_int64(r, &v);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (v != -25) {
                return FIDO_CTAP2_ERR_INVALID_PARAMETER;
            }
            have_alg = true;
        } else if (key == -1) {
            int64_t v = 0;
            rc = fido_cbor_read_int64(r, &v);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (v != 1) {
                return FIDO_CTAP2_ERR_INVALID_PARAMETER;
            }
            have_crv = true;
        } else if (key == -2) {
            const uint8_t *p = NULL;
            size_t len = 0u;
            rc = fido_cbor_read_bytes(r, &p, &len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (len != 32u) {
                return FIDO_CTAP2_ERR_INVALID_PARAMETER;
            }
            memcpy(x, p, 32u);
            have_x = true;
        } else if (key == -3) {
            const uint8_t *p = NULL;
            size_t len = 0u;
            rc = fido_cbor_read_bytes(r, &p, &len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (len != 32u) {
                return FIDO_CTAP2_ERR_INVALID_PARAMETER;
            }
            memcpy(y, p, 32u);
            have_y = true;
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    if (!have_kty || !have_alg || !have_crv || !have_x || !have_y) {
        return FIDO_CTAP2_ERR_MISSING_PARAMETER;
    }
    peer_pub[0] = 0x04u;
    memcpy(peer_pub + 1u, x, 32u);
    memcpy(peer_pub + 33u, y, 32u);
    fido_zeroize(x, sizeof(x));
    fido_zeroize(y, sizeof(y));
    return FIDO_CTAP2_OK;
}

static int parse_hmac_secret_ext(fido_ctap2_session_t *s, fido_cbor_reader_t *r)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (ctx == NULL || ctx->rng.fn == NULL || ctx->key_agreement == NULL) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool have_key_agreement = false;
    bool have_salt_enc = false;
    bool have_salt_auth = false;
    uint8_t peer_pub[65];
    uint8_t shared_x[32];
    uint8_t shared_secret[32];
    uint8_t expect_auth[32];
    uint8_t zero_iv[16];
    memset(peer_pub, 0, sizeof(peer_pub));
    memset(shared_x, 0, sizeof(shared_x));
    memset(shared_secret, 0, sizeof(shared_secret));
    memset(expect_auth, 0, sizeof(expect_auth));
    memset(zero_iv, 0, sizeof(zero_iv));
    const uint8_t *salt_enc = NULL;
    size_t salt_enc_len = 0u;
    const uint8_t *salt_auth = NULL;
    size_t salt_auth_len = 0u;
    rc = FIDO_CTAP2_OK;
    for (size_t i = 0; i < count; i++) {
        int64_t key = 0;
        rc = fido_cbor_read_int64(r, &key);
        if (rc != FIDO_CBOR_OK) {
            rc = map_cbor_rc(rc);
            goto out;
        }
        if (key == 1) {
            rc = parse_platform_cose_key(r, peer_pub);
            if (rc != FIDO_CTAP2_OK) {
                goto out;
            }
            have_key_agreement = true;
        } else if (key == 2) {
            rc = fido_cbor_read_bytes(r, &salt_enc, &salt_enc_len);
            if (rc != FIDO_CBOR_OK) {
                rc = map_cbor_rc(rc);
                goto out;
            }
            have_salt_enc = true;
        } else if (key == 3) {
            rc = fido_cbor_read_bytes(r, &salt_auth, &salt_auth_len);
            if (rc != FIDO_CBOR_OK) {
                rc = map_cbor_rc(rc);
                goto out;
            }
            have_salt_auth = true;
        } else if (key == 4) {
            /* PIN/UV auth protocol v1 only; absent defaults to 1. */
            uint64_t proto = 0u;
            rc = fido_cbor_read_uint(r, &proto);
            if (rc != FIDO_CBOR_OK) {
                rc = map_cbor_rc(rc);
                goto out;
            }
            if (proto != 1u) {
                rc = FIDO_CTAP2_ERR_PIN_AUTH_INVALID;
                goto out;
            }
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                rc = map_cbor_rc(rc);
                goto out;
            }
        }
    }
    if (!have_key_agreement || !have_salt_enc || !have_salt_auth) {
        rc = FIDO_CTAP2_ERR_MISSING_PARAMETER;
        goto out;
    }
    if (fido_ctap2_key_agreement_ensure(ctx->key_agreement, &ctx->rng) !=
        FIDO_OK) {
        rc = FIDO_CTAP2_ERR_OTHER;
        goto out;
    }
    if (fido_ctap2_ecdh_p256(ctx->key_agreement, &ctx->rng, peer_pub,
                             shared_x) != FIDO_OK) {
        rc = FIDO_CTAP2_ERR_INVALID_PARAMETER;
        goto out;
    }
    if (fido_sha256(shared_x, sizeof(shared_x), shared_secret) != FIDO_OK) {
        rc = FIDO_CTAP2_ERR_OTHER;
        goto out;
    }
    /* CTAP2 hmac-secret verifies saltAuth over saltEnc first (PIN/UV
     * protocol one: HMAC-SHA-256, 16-byte compare); any verification failure
     * is PIN_AUTH_INVALID regardless of saltEnc length. */
    if (fido_hmac_sha256(shared_secret, sizeof(shared_secret), salt_enc,
                         salt_enc_len, expect_auth) != FIDO_OK) {
        rc = FIDO_CTAP2_ERR_OTHER;
        goto out;
    }
    if (salt_auth_len != 16u ||
        !fido_ctap2_ct_equal(expect_auth, salt_auth, 16u)) {
        rc = FIDO_CTAP2_ERR_PIN_AUTH_INVALID;
        goto out;
    }
    /* Only after authentication succeeds: decrypt and require 32 or 64
     * bytes of salt material (AES-CBC failure or wrong length is
     * INVALID_PARAMETER). */
    if ((salt_enc_len != 32u && salt_enc_len != 64u) ||
        fido_ctap2_aes256_cbc_decrypt(shared_secret, zero_iv, salt_enc,
                                      salt_enc_len, s->hmac_salts) != FIDO_OK) {
        rc = FIDO_CTAP2_ERR_INVALID_PARAMETER;
        goto out;
    }
    memcpy(s->hmac_shared_secret, shared_secret, 32u);
    s->hmac_salt_len = (uint8_t)salt_enc_len;
    s->has_hmac = true;
out:
    fido_zeroize(peer_pub, sizeof(peer_pub));
    fido_zeroize(shared_x, sizeof(shared_x));
    fido_zeroize(shared_secret, sizeof(shared_secret));
    fido_zeroize(expect_auth, sizeof(expect_auth));
    fido_zeroize(zero_iv, sizeof(zero_iv));
    return rc;
}

static int handle_client_pin_start(fido_ctap2_session_t *s,
                                   fido_cbor_reader_t *r)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (ctx == NULL || ctx->rng.fn == NULL || ctx->key_agreement == NULL) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool have_subcommand = false;
    bool have_protocol = false;
    uint64_t subcommand = 0u;
    uint64_t protocol = 1u;
    for (size_t i = 0; i < count; i++) {
        uint64_t key = 0u;
        rc = fido_cbor_read_uint(r, &key);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (key == 1u) {
            rc = fido_cbor_read_uint(r, &protocol);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            have_protocol = true;
        } else if (key == 2u) {
            rc = fido_cbor_read_uint(r, &subcommand);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            have_subcommand = true;
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    if (!have_subcommand) {
        return FIDO_CTAP2_ERR_MISSING_PARAMETER;
    }
    if (subcommand != FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT) {
        return FIDO_CTAP2_ERR_INVALID_SUBCOMMAND;
    }
    if (have_protocol && protocol != 1u) {
        return FIDO_CTAP2_ERR_INVALID_PARAMETER;
    }
    return FIDO_CTAP2_OK;
}

static int build_key_agreement_response(fido_ctap2_session_t *s)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (ctx == NULL || ctx->key_agreement == NULL || ctx->rng.fn == NULL) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_STATE;
    }
    if (fido_ctap2_key_agreement_ensure(ctx->key_agreement, &ctx->rng) !=
        FIDO_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_CRYPTO;
    }
    fido_cbor_writer_t w = response_writer(s);
    int rc = fido_cbor_write_map(&w, 1u);
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = write_cose_p256(&w, ctx->key_agreement->pub, -25);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc != FIDO_CBOR_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_CRYPTO;
    }
    return commit_writer(s, &w);
}

static int parse_ga_extensions(fido_ctap2_session_t *s, fido_cbor_reader_t *r)
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        rc = fido_cbor_read_text(r, &key, &key_len);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        if (text_equals(key, key_len, "hmac-secret")) {
            if (s->has_cred && s->cred.hmac_enabled) {
                rc = parse_hmac_secret_ext(s, r);
                if (rc != FIDO_CTAP2_OK) {
                    return rc;
                }
            } else {
                /* Credential lacks CredRandom: per spec ignore the
                 * extension and return an assertion without output. */
                rc = fido_cbor_skip_item(r, 1u);
                if (rc != FIDO_CBOR_OK) {
                    return map_cbor_rc(rc);
                }
            }
        } else {
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
        }
    }
    return FIDO_CTAP2_OK;
}

static int parse_empty_params(fido_cbor_reader_t *r)
{
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    if (count != 0u) {
        return FIDO_CTAP2_ERR_INVALID_CBOR;
    }
    return FIDO_CTAP2_OK;
}

static int build_getinfo(fido_ctap2_session_t *s)
{
    fido_cbor_writer_t w = response_writer(s);
    int rc = fido_cbor_write_map(&w, 10u);
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_array(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "FIDO_2_0", 8u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_array(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_array(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "hmac-secret", 11u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_array(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 3u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(&w, AAGUID, sizeof(AAGUID));
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 4u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_map(&w, 4u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "rk", 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bool(&w, false);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "up", 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bool(&w, true);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "uv", 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bool(&w, false);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "plat", 4u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bool(&w, false);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 5u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, FIDO_CTAP2_MAX_REQUEST);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 6u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_array(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_array(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 7u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, FIDO_CTAP2_MAX_CREDENTIAL_COUNT);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 8u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, FIDO_CTAP2_MAX_CREDENTIAL_ID_LENGTH);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 9u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_array(&w, 1u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "usb", 3u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_array(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_uint(&w, 10u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_array(&w, 2u);
    }
    for (int idx = 0; rc == FIDO_CBOR_OK && idx < 2; idx++) {
        rc = fido_cbor_write_map(&w, 2u);
        if (rc == FIDO_CBOR_OK) {
            rc = fido_cbor_write_text(&w, "alg", 3u);
        }
        if (rc == FIDO_CBOR_OK) {
            rc = fido_cbor_write_int64(
                &w, idx == 0 ? FIDO_CTAP2_ALG_ES256 : FIDO_CTAP2_ALG_EDDSA);
        }
        if (rc == FIDO_CBOR_OK) {
            rc = fido_cbor_write_text(&w, "type", 4u);
        }
        if (rc == FIDO_CBOR_OK) {
            rc = fido_cbor_write_text(&w, "public-key", 10u);
        }
        if (rc == FIDO_CBOR_OK) {
            rc = fido_cbor_end_map(&w);
        }
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_array(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc != FIDO_CBOR_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_CRYPTO;
    }
    return commit_writer(s, &w);
}

static int handle_make_credential_start(fido_ctap2_session_t *s,
                                        fido_cbor_reader_t *r)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (ctx == NULL || ctx->master_key == NULL || ctx->rng.fn == NULL) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    if (!ctx->enabled) {
        return FIDO_CTAP2_ERR_OPERATION_DENIED;
    }
    if (!ctx->storage_ok) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool seen_cdh = false;
    bool seen_rp = false;
    bool seen_user = false;
    bool seen_params = false;
    bool pin_present = false;
    bool excluded = false;
    bool hmac_requested = false;
    uint8_t client_data_hash[32];
    uint8_t rp_hash[32];
    int64_t alg = 0;
    memset(client_data_hash, 0, sizeof(client_data_hash));
    memset(rp_hash, 0, sizeof(rp_hash));
    for (size_t i = 0; i < count; i++) {
        uint64_t key = 0u;
        rc = fido_cbor_read_uint(r, &key);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        switch (key) {
        case 1: {
            const uint8_t *p = NULL;
            size_t len = 0u;
            rc = fido_cbor_read_bytes(r, &p, &len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (len != 32u) {
                return FIDO_CTAP2_ERR_INVALID_LENGTH;
            }
            memcpy(client_data_hash, p, 32u);
            seen_cdh = true;
            break;
        }
        case 2:
            rc = parse_rp(r, rp_hash);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            seen_rp = true;
            break;
        case 3:
            rc = parse_user(r);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            seen_user = true;
            break;
        case 4:
            rc = parse_pubkey_params(r, &alg);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            seen_params = true;
            break;
        case 5:
            if (!seen_rp) {
                return FIDO_CTAP2_ERR_INVALID_CBOR;
            }
            rc = parse_exclude_list(ctx, rp_hash, r, &excluded);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            break;
        case 6:
            rc = parse_mc_extensions(r, &hmac_requested);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            break;
        case 7:
            rc = parse_options(r, true);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            break;
        case 8:
        case 9:
            pin_present = true;
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            break;
        default:
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            break;
        }
    }
    if (!seen_cdh || !seen_rp || !seen_user || !seen_params) {
        return FIDO_CTAP2_ERR_MISSING_PARAMETER;
    }
    if (pin_present) {
        return FIDO_CTAP2_ERR_PIN_REQUIRED;
    }
    memcpy(s->client_data_hash, client_data_hash, 32u);
    memcpy(s->rp_id_hash, rp_hash, 32u);
    s->alg = alg;
    s->hmac_requested = hmac_requested;
    s->excluded = excluded;
    s->action = FIDO_CTAP2_ACTION_MAKE_CREDENTIAL;
    s->state = CTAP2_SESSION_PENDING;
    return FIDO_CTAP2_OK;
}

static int handle_get_assertion_start(fido_ctap2_session_t *s,
                                      fido_cbor_reader_t *r)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (ctx == NULL || ctx->master_key == NULL || ctx->rng.fn == NULL) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    if (!ctx->enabled) {
        return FIDO_CTAP2_ERR_OPERATION_DENIED;
    }
    if (!ctx->storage_ok) {
        return FIDO_CTAP2_ERR_OTHER;
    }
    size_t count = 0u;
    int rc = fido_cbor_read_map_len(r, &count);
    if (rc != FIDO_CBOR_OK) {
        return map_cbor_rc(rc);
    }
    bool seen_rp = false;
    bool seen_cdh = false;
    bool seen_allow = false;
    bool pin_present = false;
    bool found = false;
    uint8_t client_data_hash[32];
    uint8_t rp_hash[32];
    memset(client_data_hash, 0, sizeof(client_data_hash));
    memset(rp_hash, 0, sizeof(rp_hash));
    for (size_t i = 0; i < count; i++) {
        uint64_t key = 0u;
        rc = fido_cbor_read_uint(r, &key);
        if (rc != FIDO_CBOR_OK) {
            return map_cbor_rc(rc);
        }
        switch (key) {
        case 1: {
            const char *rp_id = NULL;
            size_t rp_id_len = 0u;
            rc = fido_cbor_read_text(r, &rp_id, &rp_id_len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (rp_id_len == 0u || rp_id_len > FIDO_CTAP2_MAX_RP_ID_LENGTH ||
                memchr(rp_id, 0, rp_id_len) != NULL) {
                return FIDO_CTAP2_ERR_INVALID_LENGTH;
            }
            if (fido_sha256((const uint8_t *)rp_id, rp_id_len, rp_hash) !=
                FIDO_OK) {
                return FIDO_CTAP2_ERR_OTHER;
            }
            seen_rp = true;
            break;
        }
        case 2: {
            const uint8_t *p = NULL;
            size_t len = 0u;
            rc = fido_cbor_read_bytes(r, &p, &len);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            if (len != 32u) {
                return FIDO_CTAP2_ERR_INVALID_LENGTH;
            }
            memcpy(client_data_hash, p, 32u);
            seen_cdh = true;
            break;
        }
        case 3:
            if (!seen_rp) {
                return FIDO_CTAP2_ERR_INVALID_CBOR;
            }
            rc = parse_allow_list(ctx, rp_hash, r, s, &found);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            seen_allow = true;
            break;
        case 4:
            rc = parse_ga_extensions(s, r);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            break;
        case 5:
            rc = parse_options(r, false);
            if (rc != FIDO_CTAP2_OK) {
                return rc;
            }
            break;
        case 6:
        case 7:
            pin_present = true;
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            break;
        default:
            rc = fido_cbor_skip_item(r, 1u);
            if (rc != FIDO_CBOR_OK) {
                return map_cbor_rc(rc);
            }
            break;
        }
    }
    if (!seen_rp || !seen_cdh) {
        return FIDO_CTAP2_ERR_MISSING_PARAMETER;
    }
    if (pin_present) {
        return FIDO_CTAP2_ERR_PIN_REQUIRED;
    }
    if (!seen_allow || !found) {
        return FIDO_CTAP2_ERR_NO_CREDENTIALS;
    }
    memcpy(s->client_data_hash, client_data_hash, 32u);
    memcpy(s->rp_id_hash, rp_hash, 32u);
    s->action = FIDO_CTAP2_ACTION_GET_ASSERTION;
    s->state = CTAP2_SESSION_PENDING;
    return FIDO_CTAP2_OK;
}

fido_ctap2_start_result_t fido_ctap2_start(fido_ctap2_session_t *session,
                                           const fido_ctap2_ctx_t *ctx,
                                           const uint8_t *req, size_t req_len)
{
    if (session == NULL) {
        return FIDO_CTAP2_START_ERROR;
    }
    memset(session, 0, sizeof(*session));
    session->state = CTAP2_SESSION_IDLE;
    session->ctx = ctx;
    if (req == NULL || req_len == 0u) {
        set_status(session, FIDO_CTAP2_ERR_INVALID_LENGTH);
        return FIDO_CTAP2_START_RESPONSE;
    }
    if (req_len > FIDO_CTAP2_MAX_REQUEST) {
        set_status(session, FIDO_CTAP2_ERR_REQUEST_TOO_LARGE);
        return FIDO_CTAP2_START_RESPONSE;
    }
    uint8_t cmd = req[0];
    if (cmd == FIDO_CTAP2_CMD_GET_NEXT_ASSERTION ||
        cmd == FIDO_CTAP2_CMD_GET_NEXT_ASSERTION_LEGACY) {
        set_status(session, FIDO_CTAP2_ERR_NOT_ALLOWED);
        return FIDO_CTAP2_START_RESPONSE;
    }
    if (cmd != FIDO_CTAP2_CMD_MAKE_CREDENTIAL &&
        cmd != FIDO_CTAP2_CMD_GET_ASSERTION &&
        cmd != FIDO_CTAP2_CMD_GET_INFO && cmd != FIDO_CTAP2_CMD_RESET &&
        cmd != FIDO_CTAP2_CMD_CLIENT_PIN) {
        /* bioEnrollment, credentialMgmt, selection, largeBlobs, config and
         * unknown commands are not implemented. authenticatorClientPIN is
         * limited to getKeyAgreement for hmac-secret key agreement. */
        set_status(session, FIDO_CTAP2_ERR_INVALID_COMMAND);
        return FIDO_CTAP2_START_RESPONSE;
    }
    if (req_len == 1u) {
        set_status(session, FIDO_CTAP2_ERR_INVALID_CBOR);
        return FIDO_CTAP2_START_RESPONSE;
    }
    if (fido_cbor_validate(req + 1u, req_len - 1u) != FIDO_CBOR_OK) {
        set_status(session, FIDO_CTAP2_ERR_INVALID_CBOR);
        return FIDO_CTAP2_START_RESPONSE;
    }
    fido_cbor_reader_t reader;
    fido_cbor_reader_init(&reader, req + 1u, req_len - 1u);

    int rc = FIDO_CTAP2_OK;
    switch (cmd) {
    case FIDO_CTAP2_CMD_GET_INFO:
        rc = parse_empty_params(&reader);
        if (rc == FIDO_CTAP2_OK) {
            if (build_getinfo(session) != FIDO_OK) {
                return FIDO_CTAP2_START_RESPONSE;
            }
            return FIDO_CTAP2_START_RESPONSE;
        }
        break;
    case FIDO_CTAP2_CMD_RESET:
        rc = parse_empty_params(&reader);
        if (rc == FIDO_CTAP2_OK) {
            session->action = FIDO_CTAP2_ACTION_RESET;
            session->state = CTAP2_SESSION_PENDING;
            return FIDO_CTAP2_START_NEED_PRESENCE;
        }
        break;
    case FIDO_CTAP2_CMD_MAKE_CREDENTIAL:
        rc = handle_make_credential_start(session, &reader);
        if (rc == FIDO_CTAP2_OK) {
            return FIDO_CTAP2_START_NEED_PRESENCE;
        }
        break;
    case FIDO_CTAP2_CMD_GET_ASSERTION:
        rc = handle_get_assertion_start(session, &reader);
        if (rc == FIDO_CTAP2_OK) {
            return FIDO_CTAP2_START_NEED_PRESENCE;
        }
        break;
    case FIDO_CTAP2_CMD_CLIENT_PIN:
        rc = handle_client_pin_start(session, &reader);
        if (rc == FIDO_CTAP2_OK) {
            (void)build_key_agreement_response(session);
            return FIDO_CTAP2_START_RESPONSE;
        }
        break;
    default:
        rc = FIDO_CTAP2_ERR_INVALID_COMMAND;
        break;
    }
    set_status(session, (uint8_t)rc);
    return FIDO_CTAP2_START_RESPONSE;
}

static int build_make_credential_response(fido_ctap2_session_t *s)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (s->excluded) {
        set_status(s, FIDO_CTAP2_ERR_CREDENTIAL_EXCLUDED);
        return FIDO_OK;
    }
    if (ctx == NULL || !ctx->storage_ok || ctx->master_key == NULL ||
        ctx->rng.fn == NULL) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_STATE;
    }
    if (s->alg != FIDO_CTAP2_ALG_ES256 && s->alg != FIDO_CTAP2_ALG_EDDSA) {
        set_status(s, FIDO_CTAP2_ERR_UNSUPPORTED_ALGORITHM);
        return FIDO_ERR_CRYPTO;
    }
    uint8_t key[32];
    uint8_t cred_random_with_uv[32];
    uint8_t cred_random_without_uv[32];
    uint8_t pub_ed[32];
    uint8_t pub_p256[65];
    uint8_t cred_id[FIDO_CTAP2_CRED_ID_SIZE];
    memset(key, 0, sizeof(key));
    memset(cred_random_with_uv, 0, sizeof(cred_random_with_uv));
    memset(cred_random_without_uv, 0, sizeof(cred_random_without_uv));
    memset(pub_ed, 0, sizeof(pub_ed));
    memset(pub_p256, 0, sizeof(pub_p256));
    memset(cred_id, 0, sizeof(cred_id));
    int rc = FIDO_OK;
    if (s->alg == FIDO_CTAP2_ALG_EDDSA) {
        if (fido_rng_bytes(&ctx->rng, key, sizeof(key)) != FIDO_OK ||
            fido_ed25519_public_key(key, pub_ed) != 0) {
            rc = FIDO_ERR_CRYPTO;
        }
    } else {
        rc = fido_ec_keygen(key, pub_p256, &ctx->rng);
    }
    /* Generate both CredRandomWithUV and CredRandomWithoutUV for every
     * credential (spec SHOULD) even when hmac-secret was not requested;
     * no UV support means GetAssertion always uses CredRandomWithoutUV. */
    if (rc == FIDO_OK &&
        (fido_rng_bytes(&ctx->rng, cred_random_with_uv,
                        sizeof(cred_random_with_uv)) != FIDO_OK ||
         fido_rng_bytes(&ctx->rng, cred_random_without_uv,
                        sizeof(cred_random_without_uv)) != FIDO_OK)) {
        rc = FIDO_ERR_RNG;
    }
    if (rc == FIDO_OK) {
        rc = fido_ctap2_cred_wrap(
            ctx->master_key, s->rp_id_hash, key, true, cred_random_with_uv,
            cred_random_without_uv, s->alg, &ctx->rng, cred_id);
    }
    if (rc != FIDO_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        goto out;
    }

    uint8_t auth_data[CTAP2_MAX_AUTHDATA];
    memset(auth_data, 0, sizeof(auth_data));
    size_t off = 0u;
    rc = write_bytes_at(auth_data, sizeof(auth_data), &off, s->rp_id_hash,
                        32u);
    uint8_t flags = 0x01u | 0x40u; /* UP | AT */
    if (s->hmac_requested) {
        flags |= 0x80u; /* ED */
    }
    if (rc == FIDO_OK && off < sizeof(auth_data)) {
        auth_data[off++] = flags;
    } else {
        rc = FIDO_ERR_FULL;
    }
    if (rc == FIDO_OK) {
        uint8_t ctr0[4] = {0, 0, 0, 0};
        rc = write_bytes_at(auth_data, sizeof(auth_data), &off, ctr0, 4u);
    }
    if (rc == FIDO_OK) {
        rc = write_bytes_at(auth_data, sizeof(auth_data), &off, AAGUID,
                            sizeof(AAGUID));
    }
    if (rc == FIDO_OK) {
        uint8_t idlen[2] = {(uint8_t)(FIDO_CTAP2_CRED_ID_SIZE >> 8),
                            (uint8_t)FIDO_CTAP2_CRED_ID_SIZE};
        rc = write_bytes_at(auth_data, sizeof(auth_data), &off, idlen, 2u);
    }
    if (rc == FIDO_OK) {
        rc = write_bytes_at(auth_data, sizeof(auth_data), &off, cred_id,
                            sizeof(cred_id));
    }
    size_t written = 0u;
    if (rc == FIDO_OK) {
        if (s->alg == FIDO_CTAP2_ALG_EDDSA) {
            rc = append_cose_ed25519(auth_data + off, sizeof(auth_data) - off,
                                     pub_ed, &written);
        } else {
            rc = append_cose_p256(auth_data + off, sizeof(auth_data) - off,
                                  pub_p256, s->alg, &written);
        }
        if (rc == FIDO_OK) {
            off += written;
        }
    }
    if (rc == FIDO_OK && s->hmac_requested) {
        fido_cbor_writer_t ew;
        fido_cbor_writer_init(&ew, auth_data + off, sizeof(auth_data) - off);
        if (fido_cbor_write_map(&ew, 1u) != FIDO_CBOR_OK ||
            fido_cbor_write_text(&ew, "hmac-secret", 11u) != FIDO_CBOR_OK ||
            fido_cbor_write_bool(&ew, true) != FIDO_CBOR_OK ||
            fido_cbor_end_map(&ew) != FIDO_CBOR_OK) {
            rc = FIDO_ERR_FULL;
        } else {
            rc = fido_cbor_writer_finish(&ew, &written);
            if (rc == FIDO_CBOR_OK) {
                off += written;
                rc = FIDO_OK;
            } else {
                rc = FIDO_ERR_FULL;
            }
        }
    }
    if (rc != FIDO_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        goto out;
    }
    fido_cbor_writer_t w = response_writer(s);
    rc = fido_cbor_write_map(&w, 3u);
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "fmt", 3u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "none", 4u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "attStmt", 7u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_map(&w, 0u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "authData", 8u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(&w, auth_data, off);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc != FIDO_CBOR_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        goto out;
    }
    (void)commit_writer(s, &w);
out:
    fido_zeroize(key, sizeof(key));
    fido_zeroize(cred_random_with_uv, sizeof(cred_random_with_uv));
    fido_zeroize(cred_random_without_uv, sizeof(cred_random_without_uv));
    fido_zeroize(pub_ed, sizeof(pub_ed));
    fido_zeroize(pub_p256, sizeof(pub_p256));
    fido_zeroize(cred_id, sizeof(cred_id));
    return rc;
}

static int build_get_assertion_response(fido_ctap2_session_t *s)
{
    const fido_ctap2_ctx_t *ctx = s->ctx;
    if (ctx == NULL || !ctx->storage_ok || ctx->rng.fn == NULL ||
        !s->has_cred) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        return FIDO_ERR_STATE;
    }
    uint8_t auth_data[CTAP2_MAX_AUTHDATA];
    uint8_t tbs[CTAP2_MAX_TBS];
    uint8_t digest[32];
    uint8_t sig[CTAP2_MAX_SIG_LEN];
    memset(auth_data, 0, sizeof(auth_data));
    memset(tbs, 0, sizeof(tbs));
    memset(digest, 0, sizeof(digest));
    memset(sig, 0, sizeof(sig));

    /* Compute hmac-secret outputs before consuming the counter so a local
     * crypto/allocation failure cannot burn a counter window value. */
    uint8_t hmac_outputs[64];
    uint8_t hmac_ciphertext[64];
    memset(hmac_outputs, 0, sizeof(hmac_outputs));
    memset(hmac_ciphertext, 0, sizeof(hmac_ciphertext));
    int rc = FIDO_OK;
    if (s->has_hmac) {
        uint8_t zero_iv[16];
        memset(zero_iv, 0, sizeof(zero_iv));
        rc = fido_hmac_sha256(s->cred.cred_random_without_uv,
                              sizeof(s->cred.cred_random_without_uv),
                              s->hmac_salts, 32u, hmac_outputs);
        if (rc == FIDO_OK && s->hmac_salt_len == 64u) {
            rc = fido_hmac_sha256(
                s->cred.cred_random_without_uv,
                sizeof(s->cred.cred_random_without_uv),
                s->hmac_salts + 32u, 32u, hmac_outputs + 32u);
        }
        if (rc == FIDO_OK) {
            rc = fido_ctap2_aes256_cbc_encrypt(
                s->hmac_shared_secret, zero_iv, hmac_outputs,
                s->hmac_salt_len, hmac_ciphertext);
        }
        fido_zeroize(zero_iv, sizeof(zero_iv));
        if (rc != FIDO_OK) {
            set_status(s, FIDO_CTAP2_ERR_OTHER);
            goto out;
        }
    }

    uint32_t counter = 0u;
    if (ctx->counter_next == NULL ||
        ctx->counter_next(ctx->counter_ctx, &counter) != FIDO_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        rc = FIDO_ERR_IO;
        goto out;
    }

    size_t off = 0u;
    rc = write_bytes_at(auth_data, sizeof(auth_data), &off, s->rp_id_hash,
                        32u);
    uint8_t flags = 0x01u; /* UP */
    if (s->has_hmac) {
        flags |= 0x80u; /* ED */
    }
    if (rc == FIDO_OK && off < sizeof(auth_data)) {
        auth_data[off++] = flags;
    } else {
        rc = FIDO_ERR_FULL;
    }
    if (rc == FIDO_OK) {
        uint8_t ctr[4] = {(uint8_t)(counter >> 24), (uint8_t)(counter >> 16),
                          (uint8_t)(counter >> 8), (uint8_t)counter};
        rc = write_bytes_at(auth_data, sizeof(auth_data), &off, ctr, 4u);
    }
    if (rc == FIDO_OK && s->has_hmac) {
        fido_cbor_writer_t w;
        fido_cbor_writer_init(&w, auth_data + off, sizeof(auth_data) - off);
        if (fido_cbor_write_map(&w, 1u) != FIDO_CBOR_OK ||
            fido_cbor_write_text(&w, "hmac-secret", 11u) != FIDO_CBOR_OK ||
            fido_cbor_write_bytes(&w, hmac_ciphertext, s->hmac_salt_len) !=
                FIDO_CBOR_OK ||
            fido_cbor_end_map(&w) != FIDO_CBOR_OK) {
            rc = FIDO_ERR_FULL;
        } else {
            size_t len = 0u;
            if (fido_cbor_writer_finish(&w, &len) != FIDO_CBOR_OK) {
                rc = FIDO_ERR_FULL;
            } else {
                off += len;
            }
        }
    }
    if (rc != FIDO_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        goto out;
    }
    memcpy(tbs, auth_data, off);
    memcpy(tbs + off, s->client_data_hash, 32u);
    size_t tbs_len = off + 32u;

    size_t sig_len = 0u;
    if (s->cred.alg == FIDO_CTAP2_ALG_EDDSA) {
        sig_len = 64u;
        if (fido_ed25519_sign(s->cred.key, tbs, tbs_len, sig) != 0) {
            rc = FIDO_ERR_CRYPTO;
        }
    } else if (s->cred.alg == FIDO_CTAP2_ALG_ES256) {
        rc = fido_sha256(tbs, tbs_len, digest);
        if (rc == FIDO_OK) {
            rc = fido_ecdsa_sign_digest(s->cred.key, digest, sig, sizeof(sig),
                                        &sig_len, &ctx->rng);
        }
    } else {
        rc = FIDO_ERR_CRYPTO;
    }
    if (rc != FIDO_OK || sig_len == 0u) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
        goto out;
    }

    fido_cbor_writer_t w = response_writer(s);
    rc = fido_cbor_write_map(&w, 3u);
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "authData", 8u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(&w, auth_data, off);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "signature", 9u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(&w, sig, sig_len);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "credential", 10u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_map(&w, 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "id", 2u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_bytes(&w, s->cred_id, sizeof(s->cred_id));
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "type", 4u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_write_text(&w, "public-key", 10u);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc == FIDO_CBOR_OK) {
        rc = fido_cbor_end_map(&w);
    }
    if (rc != FIDO_CBOR_OK) {
        set_status(s, FIDO_CTAP2_ERR_OTHER);
    } else {
        (void)commit_writer(s, &w);
    }
out:
    fido_zeroize(auth_data, sizeof(auth_data));
    fido_zeroize(tbs, sizeof(tbs));
    fido_zeroize(digest, sizeof(digest));
    fido_zeroize(sig, sizeof(sig));
    fido_zeroize(hmac_outputs, sizeof(hmac_outputs));
    fido_zeroize(hmac_ciphertext, sizeof(hmac_ciphertext));
    return rc;
}

int fido_ctap2_confirm(fido_ctap2_session_t *session,
                       fido_ctap2_up_result_t up)
{
    if (session == NULL || session->state != CTAP2_SESSION_PENDING) {
        return FIDO_ERR_STATE;
    }
    if (up != FIDO_CTAP2_UP_CONFIRMED) {
        uint8_t status = FIDO_CTAP2_ERR_OPERATION_DENIED;
        if (up == FIDO_CTAP2_UP_ERROR) {
            status = FIDO_CTAP2_ERR_OTHER;
        } else if (session->action == FIDO_CTAP2_ACTION_MAKE_CREDENTIAL &&
                   session->excluded) {
            /* MakeCredential excludeList precedence: once a matching
             * credential is found, CREDENTIAL_EXCLUDED is returned regardless
             * of a denied/cancelled or timed-out UP result; the prompt is
             * still required for privacy. Confirmed UP is handled when the
             * response is built. */
            status = FIDO_CTAP2_ERR_CREDENTIAL_EXCLUDED;
        } else if (up == FIDO_CTAP2_UP_TIMED_OUT) {
            status = FIDO_CTAP2_ERR_USER_ACTION_TIMEOUT;
        }
        set_status(session, status);
        return FIDO_OK;
    }
    switch (session->action) {
    case FIDO_CTAP2_ACTION_MAKE_CREDENTIAL:
        (void)build_make_credential_response(session);
        break;
    case FIDO_CTAP2_ACTION_GET_ASSERTION:
        (void)build_get_assertion_response(session);
        break;
    case FIDO_CTAP2_ACTION_RESET: {
        fido_cbor_writer_t w = response_writer(session);
        if (fido_cbor_write_map(&w, 0u) != FIDO_CBOR_OK ||
            fido_cbor_end_map(&w) != FIDO_CBOR_OK) {
            set_status(session, FIDO_CTAP2_ERR_OTHER);
        } else {
            (void)commit_writer(session, &w);
        }
        if (session->ctx != NULL &&
            session->ctx->key_agreement != NULL) {
            fido_ctap2_key_agreement_zeroize(session->ctx->key_agreement);
        }
        break;
    }
    default:
        set_status(session, FIDO_CTAP2_ERR_OTHER);
        break;
    }
    return FIDO_OK;
}

void fido_ctap2_set_status(fido_ctap2_session_t *session, uint8_t status)
{
    if (session != NULL) {
        set_status(session, status);
    }
}

bool fido_ctap2_response_ready(const fido_ctap2_session_t *session)
{
    return session != NULL && session->state == CTAP2_SESSION_RESPONSE;
}

const uint8_t *fido_ctap2_session_response(const fido_ctap2_session_t *session,
                                           uint16_t *len)
{
    if (session == NULL || session->state != CTAP2_SESSION_RESPONSE ||
        len == NULL) {
        if (len != NULL) {
            *len = 0u;
        }
        return NULL;
    }
    *len = session->response_len;
    return session->response;
}

fido_ctap2_action_t fido_ctap2_session_action(
    const fido_ctap2_session_t *session)
{
    if (session == NULL || session->state != CTAP2_SESSION_PENDING) {
        return FIDO_CTAP2_ACTION_NONE;
    }
    return session->action;
}

const uint8_t *fido_ctap2_session_rp_hash(
    const fido_ctap2_session_t *session)
{
    if (session == NULL || session->state != CTAP2_SESSION_PENDING) {
        return NULL;
    }
    return session->rp_id_hash;
}

void fido_ctap2_session_zeroize(fido_ctap2_session_t *session)
{
    if (session != NULL) {
        fido_zeroize(session, sizeof(*session));
        session->state = CTAP2_SESSION_IDLE;
    }
}
