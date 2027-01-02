/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_attest.h"

#include <stdlib.h>
#include <string.h>

#include <mbedtls/asn1.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509.h>
#include <mbedtls/x509_crt.h>

#include "fido_crypto.h"

#define FIDO_ATT_LABEL "fido-att-v1"
#define FIDO_ATT_LABEL_LEN 11u
#define FIDO_ATT_AAD_SIZE 4u

/* Compile-time contract: ESP-IDF 5.4.3 mbedTLS 3.6.5 must expose the X.509
 * writer pieces used below. */
#ifndef MBEDTLS_X509_CRT_WRITE_C
#error "MBEDTLS_X509_CRT_WRITE_C is required for FIDO attestation certificates"
#endif
#ifndef MBEDTLS_X509_CREATE_C
#error "MBEDTLS_X509_CREATE_C is required for FIDO attestation certificates"
#endif
#ifndef MBEDTLS_ASN1_WRITE_C
#error "MBEDTLS_ASN1_WRITE_C is required for FIDO attestation certificates"
#endif
#ifndef MBEDTLS_PK_WRITE_C
#error "MBEDTLS_PK_WRITE_C is required for FIDO attestation certificates"
#endif

_Static_assert(FIDO_ATT_KEY_SIZE == 64u, "attestation key blob must be 64 bytes");
_Static_assert(FIDO_ATT_CERT_MAX == 640u, "attestation cert cap must be 640 bytes");

static void att_derive_key(const uint8_t master_key[32],
                           const uint8_t nonce[12], uint8_t out[32])
{
    uint8_t input[FIDO_ATT_LABEL_LEN + 12u];
    memcpy(input, FIDO_ATT_LABEL, FIDO_ATT_LABEL_LEN);
    memcpy(input + FIDO_ATT_LABEL_LEN, nonce, 12u);
    (void)fido_hmac_sha256(master_key, 32u, input, sizeof(input), out);
    fido_zeroize(input, sizeof(input));
}

static void att_build_aad(const uint8_t header[4], uint8_t out[4])
{
    memcpy(out, header, 4u);
}

int fido_attest_wrap_key(const uint8_t master_key[32],
                         const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                         const fido_rng_t *rng,
                         uint8_t blob[FIDO_ATT_KEY_SIZE])
{
    if (master_key == NULL || scalar == NULL || rng == NULL || blob == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    memset(blob, 0, FIDO_ATT_KEY_SIZE);
    if (fido_ec_validate_scalar(scalar) != FIDO_OK) {
        return FIDO_ERR_CRYPTO;
    }

    uint8_t nonce[12];
    if (fido_rng_bytes(rng, nonce, sizeof(nonce)) != FIDO_OK) {
        return FIDO_ERR_RNG;
    }
    uint8_t header[4] = {FIDO_ATTKEY_MAGIC_0, FIDO_ATTKEY_MAGIC_1,
                         FIDO_ATTKEY_VERSION, FIDO_ATTKEY_FLAG_P256};
    uint8_t key[32];
    uint8_t aad[FIDO_ATT_AAD_SIZE];
    uint8_t ciphertext[FIDO_P256_SCALAR_SIZE];
    uint8_t tag[FIDO_AEAD_TAG_SIZE];
    att_derive_key(master_key, nonce, key);
    att_build_aad(header, aad);

    int rc = fido_aes256_gcm_encrypt(key, nonce, aad, sizeof(aad), scalar,
                                     FIDO_P256_SCALAR_SIZE, ciphertext, tag);
    if (rc == FIDO_OK) {
        memcpy(blob, header, sizeof(header));
        memcpy(blob + FIDO_ATTKEY_NONCE_OFFSET, nonce, sizeof(nonce));
        memcpy(blob + FIDO_ATTKEY_CIPHERTEXT_OFFSET, ciphertext,
               sizeof(ciphertext));
        memcpy(blob + FIDO_ATTKEY_TAG_OFFSET, tag, sizeof(tag));
    } else {
        fido_zeroize(blob, FIDO_ATT_KEY_SIZE);
    }

    fido_zeroize(ciphertext, sizeof(ciphertext));
    fido_zeroize(tag, sizeof(tag));
    fido_zeroize(aad, sizeof(aad));
    fido_zeroize(key, sizeof(key));
    fido_zeroize(nonce, sizeof(nonce));
    return rc;
}

int fido_attest_unwrap_key(const uint8_t master_key[32],
                           const uint8_t blob[FIDO_ATT_KEY_SIZE],
                           uint8_t scalar[FIDO_P256_SCALAR_SIZE])
{
    if (master_key == NULL || blob == NULL || scalar == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    memset(scalar, 0, FIDO_P256_SCALAR_SIZE);
    if (blob[0] != FIDO_ATTKEY_MAGIC_0 || blob[1] != FIDO_ATTKEY_MAGIC_1 ||
        blob[2] != FIDO_ATTKEY_VERSION ||
        blob[3] != FIDO_ATTKEY_FLAG_P256) {
        return FIDO_ERR_CORRUPT;
    }

    uint8_t key[32];
    uint8_t aad[FIDO_ATT_AAD_SIZE];
    uint8_t plaintext[FIDO_P256_SCALAR_SIZE];
    const uint8_t *nonce = blob + FIDO_ATTKEY_NONCE_OFFSET;
    const uint8_t *ciphertext = blob + FIDO_ATTKEY_CIPHERTEXT_OFFSET;
    const uint8_t *tag = blob + FIDO_ATTKEY_TAG_OFFSET;
    att_derive_key(master_key, nonce, key);
    att_build_aad(blob, aad);

    int rc = fido_aes256_gcm_decrypt(key, nonce, aad, sizeof(aad), ciphertext,
                                     sizeof(plaintext), tag, plaintext);
    if (rc == FIDO_OK && fido_ec_validate_scalar(plaintext) != FIDO_OK) {
        rc = FIDO_ERR_CORRUPT;
    }
    if (rc == FIDO_OK) {
        memcpy(scalar, plaintext, FIDO_P256_SCALAR_SIZE);
    } else {
        memset(scalar, 0, FIDO_P256_SCALAR_SIZE);
    }
    fido_zeroize(plaintext, sizeof(plaintext));
    fido_zeroize(aad, sizeof(aad));
    fido_zeroize(key, sizeof(key));
    return rc;
}

static bool dn_matches(const mbedtls_x509_name *dn, const char *expected)
{
    char buf[160];
    int rc = mbedtls_x509_dn_gets(buf, sizeof(buf), dn);
    if (rc < 0) {
        return false;
    }
    return strcmp(buf, expected) == 0;
}

static bool validity_matches(const mbedtls_x509_time *t, int year, int mon,
                             int day)
{
    return t->year == year && t->mon == mon && t->day == day &&
           t->hour == 0 && t->min == 0 && t->sec == 0;
}

/* mbedTLS RNG trampoline for the certificate writer. */
typedef struct {
    const fido_rng_t *rng;
} att_rng_ctx_t;

static int att_mbed_rng(void *p_rng, unsigned char *out, size_t len)
{
    att_rng_ctx_t *ctx = (att_rng_ctx_t *)p_rng;
    if (ctx == NULL || ctx->rng == NULL) {
        return -1;
    }
    return fido_rng_bytes(ctx->rng, out, len) == FIDO_OK ? 0 : -1;
}

int fido_attest_create_identity(const uint8_t master_key[32],
                                const fido_rng_t *rng,
                                uint8_t att_key_blob[FIDO_ATT_KEY_SIZE],
                                uint8_t cert_der[FIDO_ATT_CERT_MAX],
                                uint16_t *cert_len)
{
    if (master_key == NULL || rng == NULL || rng->fn == NULL ||
        att_key_blob == NULL || cert_der == NULL || cert_len == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    *cert_len = 0;
    memset(att_key_blob, 0, FIDO_ATT_KEY_SIZE);
    memset(cert_der, 0, FIDO_ATT_CERT_MAX);

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    uint8_t scalar[FIDO_P256_SCALAR_SIZE];
    memset(scalar, 0, sizeof(scalar));
    uint8_t serial[8];
    memset(serial, 0, sizeof(serial));
    att_rng_ctx_t rng_ctx = {.rng = rng};

    int rc = mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    mbedtls_ecp_keypair *ec = rc == 0 ? mbedtls_pk_ec(pk) : NULL;
    if (rc == 0 && ec == NULL) {
        rc = -1;
    }
    if (rc == 0) {
        rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, ec, att_mbed_rng,
                                 &rng_ctx);
    }
    size_t olen = 0;
    if (rc == 0) {
        rc = mbedtls_ecp_write_key_ext(ec, &olen, scalar,
                                       FIDO_P256_SCALAR_SIZE);
        if (rc == 0 && olen != FIDO_P256_SCALAR_SIZE) {
            rc = -1;
        }
    }
    if (rc == 0 && fido_rng_bytes(rng, serial, sizeof(serial)) != FIDO_OK) {
        rc = -1;
    }
    if (rc != 0) {
        mbedtls_pk_free(&pk);
        fido_zeroize(scalar, sizeof(scalar));
        return FIDO_ERR_CRYPTO;
    }
    /* Positive, non-zero, 64-bit random serial with MSB cleared and no
     * leading zero byte so the DER INTEGER is canonical. */
    serial[0] = (uint8_t)((serial[0] & 0x7Fu) | 0x01u);

    int wrap_rc = fido_attest_wrap_key(master_key, scalar, rng, att_key_blob);
    if (wrap_rc != FIDO_OK) {
        mbedtls_pk_free(&pk);
        fido_zeroize(scalar, sizeof(scalar));
        return wrap_rc;
    }

    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    rc = mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial));
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_validity(&crt, FIDO_ATT_VALID_FROM,
                                                FIDO_ATT_VALID_TO);
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_subject_name(&crt, FIDO_ATT_SUBJECT);
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_issuer_name(&crt, FIDO_ATT_SUBJECT);
    }
    if (rc == 0) {
        mbedtls_x509write_crt_set_subject_key(&crt, &pk);
        mbedtls_x509write_crt_set_issuer_key(&crt, &pk);
        mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
        rc = mbedtls_x509write_crt_set_basic_constraints(&crt, 0, 0);
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_key_usage(
            &crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    }
    if (rc == 0) {
        /* Heap scratch keeps the X.509 writer's ~900 B DER buffer off the
         * worker stack; zeroize before freeing (certificate is public but
         * avoid leaving encoding state around). mbedTLS writes backwards from
         * the end of the buffer. */
        const size_t scratch_size = FIDO_ATT_CERT_MAX + 256u;
        uint8_t *scratch = (uint8_t *)calloc(1u, scratch_size);
        if (scratch == NULL) {
            rc = -1;
        } else {
            int der_len = mbedtls_x509write_crt_der(
                &crt, scratch, scratch_size, att_mbed_rng, &rng_ctx);
            if (der_len <= 0 || der_len > (int)FIDO_ATT_CERT_MAX) {
                rc = -1;
            } else {
                memcpy(cert_der,
                       scratch + scratch_size - (size_t)der_len,
                       (size_t)der_len);
                *cert_len = (uint16_t)der_len;
            }
            fido_zeroize(scratch, scratch_size);
            free(scratch);
        }
    }

    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&pk);
    fido_zeroize(scalar, sizeof(scalar));
    fido_zeroize(serial, sizeof(serial));
    if (rc != 0) {
        memset(att_key_blob, 0, FIDO_ATT_KEY_SIZE);
        memset(cert_der, 0, FIDO_ATT_CERT_MAX);
        *cert_len = 0;
        return FIDO_ERR_CRYPTO;
    }

    /* Fail closed if the generated certificate does not self-validate. */
    if (fido_attest_validate(cert_der, *cert_len, master_key, att_key_blob,
                             rng) != FIDO_OK) {
        memset(att_key_blob, 0, FIDO_ATT_KEY_SIZE);
        memset(cert_der, 0, FIDO_ATT_CERT_MAX);
        *cert_len = 0;
        return FIDO_ERR_CRYPTO;
    }
    return FIDO_OK;
}

int fido_attest_validate(const uint8_t *cert_der, size_t cert_len,
                         const uint8_t master_key[32],
                         const uint8_t att_key_blob[FIDO_ATT_KEY_SIZE],
                         const fido_rng_t *rng)
{
    if (cert_der == NULL || master_key == NULL || att_key_blob == NULL ||
        rng == NULL || rng->fn == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (cert_len == 0u || cert_len > FIDO_ATT_CERT_MAX) {
        return FIDO_ERR_CORRUPT;
    }

    uint8_t scalar[FIDO_P256_SCALAR_SIZE];
    memset(scalar, 0, sizeof(scalar));
    int rc = fido_attest_unwrap_key(master_key, att_key_blob, scalar);
    if (rc != FIDO_OK) {
        return FIDO_ERR_CORRUPT;
    }

    uint8_t derived_pub[FIDO_P256_PUBKEY_SIZE];
    memset(derived_pub, 0, sizeof(derived_pub));
    rc = fido_ec_pubkey_from_scalar(scalar, derived_pub, rng);
    fido_zeroize(scalar, sizeof(scalar));
    if (rc != FIDO_OK) {
        return FIDO_ERR_CORRUPT;
    }

    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    rc = mbedtls_x509_crt_parse_der(&crt, cert_der, cert_len);
    bool ok = (rc == 0);
    if (ok && (crt.raw.len != cert_len)) {
        ok = false;
    }
    if (ok && crt.version != 3) {
        ok = false;
    }
    if (ok && (crt.subject_raw.len != crt.issuer_raw.len ||
               memcmp(crt.subject_raw.p, crt.issuer_raw.p,
                      crt.subject_raw.len) != 0)) {
        ok = false;
    }
    if (ok && !dn_matches(&crt.subject, FIDO_ATT_SUBJECT_DN)) {
        ok = false;
    }
    if (ok && (!validity_matches(&crt.valid_from, 2026, 1, 1) ||
               !validity_matches(&crt.valid_to, 2046, 1, 1))) {
        ok = false;
    }
    if (ok) {
        if (crt.serial.len == 0u || crt.serial.len > 8u) {
            ok = false;
        } else {
            bool nonzero = false;
            for (size_t i = 0; i < crt.serial.len; i++) {
                if (crt.serial.p[i] != 0u) {
                    nonzero = true;
                    break;
                }
            }
            if (!nonzero || (crt.serial.p[0] & 0x80u) != 0u) {
                ok = false;
            }
        }
    }
    if (ok) {
        if ((crt.MBEDTLS_PRIVATE(ext_types) &
             MBEDTLS_X509_EXT_BASIC_CONSTRAINTS) == 0 ||
            crt.MBEDTLS_PRIVATE(ca_istrue) != 0) {
            ok = false;
        }
        if ((crt.MBEDTLS_PRIVATE(ext_types) &
             MBEDTLS_X509_EXT_KEY_USAGE) == 0 ||
            crt.MBEDTLS_PRIVATE(key_usage) !=
                MBEDTLS_X509_KU_DIGITAL_SIGNATURE) {
            ok = false;
        }
    }
    if (ok) {
        if (crt.MBEDTLS_PRIVATE(sig_md) != MBEDTLS_MD_SHA256) {
            ok = false;
        }
    }
    if (ok) {
        mbedtls_pk_context *pk = &crt.pk;
        mbedtls_ecp_keypair *ec = mbedtls_pk_ec(*pk);
        uint8_t cert_pub[FIDO_P256_PUBKEY_SIZE];
        size_t pub_len = 0;
        if (ec == NULL ||
            mbedtls_ecp_write_public_key(ec, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                         &pub_len, cert_pub,
                                         sizeof(cert_pub)) != 0 ||
            pub_len != sizeof(cert_pub)) {
            ok = false;
        } else if (memcmp(cert_pub, derived_pub, sizeof(cert_pub)) != 0) {
            ok = false;
        }
        fido_zeroize(cert_pub, sizeof(cert_pub));
    }
    if (ok) {
        uint8_t digest[32];
        if (fido_sha256(crt.tbs.p, crt.tbs.len, digest) != FIDO_OK) {
            ok = false;
        } else if (mbedtls_pk_verify(&crt.pk, crt.MBEDTLS_PRIVATE(sig_md),
                                     digest, sizeof(digest),
                                     crt.MBEDTLS_PRIVATE(sig).p,
                                     crt.MBEDTLS_PRIVATE(sig).len) != 0) {
            ok = false;
        }
        fido_zeroize(digest, sizeof(digest));
    }

    mbedtls_x509_crt_free(&crt);
    fido_zeroize(derived_pub, sizeof(derived_pub));
    return ok ? FIDO_OK : FIDO_ERR_CORRUPT;
}
