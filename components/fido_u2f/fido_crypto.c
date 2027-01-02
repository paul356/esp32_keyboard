/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mbedTLS crypto helpers for the pure U2F engine.
 */

#include "fido_crypto.h"

#include <string.h>

#include <mbedtls/asn1.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

typedef struct {
    const fido_rng_t *rng;
} fido_mbed_rng_ctx_t;

static int fido_mbed_rng(void *p_rng, unsigned char *out, size_t len)
{
    fido_mbed_rng_ctx_t *ctx = (fido_mbed_rng_ctx_t *)p_rng;
    if (ctx == NULL || ctx->rng == NULL) {
        return -1;
    }
    return fido_rng_bytes(ctx->rng, out, len) == FIDO_OK ? 0 : -1;
}

static int fido_md_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md == NULL) {
        return FIDO_ERR_CRYPTO;
    }
    if (len > 0u && data == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    return mbedtls_md(md, data, len, out) == 0 ? FIDO_OK : FIDO_ERR_CRYPTO;
}

int fido_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    if (out == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    return fido_md_sha256(data, len, out);
}

int fido_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data,
                     size_t data_len, uint8_t out[32])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md == NULL || out == NULL || (key == NULL && key_len > 0u) ||
        (data == NULL && data_len > 0u)) {
        return FIDO_ERR_INVALID_ARG;
    }
    return mbedtls_md_hmac(md, key, key_len, data, data_len, out) == 0
               ? FIDO_OK
               : FIDO_ERR_CRYPTO;
}

int fido_aes256_gcm_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *in, size_t len, uint8_t *out,
                            uint8_t tag[FIDO_AEAD_TAG_SIZE])
{
    if (key == NULL || nonce == NULL || tag == NULL ||
        (len > 0u && (in == NULL || out == NULL)) ||
        (aad_len > 0u && aad == NULL)) {
        return FIDO_ERR_INVALID_ARG;
    }
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, len, nonce,
                                       FIDO_KEYHANDLE_NONCE_SIZE, aad, aad_len,
                                       in, out, FIDO_AEAD_TAG_SIZE, tag);
    }
    mbedtls_gcm_free(&gcm);
    return rc == 0 ? FIDO_OK : FIDO_ERR_CRYPTO;
}

int fido_aes256_gcm_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *in, size_t len,
                            const uint8_t tag[FIDO_AEAD_TAG_SIZE],
                            uint8_t *out)
{
    if (key == NULL || nonce == NULL || tag == NULL ||
        (len > 0u && (in == NULL || out == NULL)) ||
        (aad_len > 0u && aad == NULL)) {
        return FIDO_ERR_INVALID_ARG;
    }
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_auth_decrypt(&gcm, len, nonce,
                                      FIDO_KEYHANDLE_NONCE_SIZE, aad, aad_len,
                                      tag, FIDO_AEAD_TAG_SIZE, in, out);
    }
    mbedtls_gcm_free(&gcm);
    if (rc != 0) {
        if (len > 0u && out != NULL) {
            fido_zeroize(out, len);
        }
        return FIDO_ERR_CRYPTO;
    }
    return FIDO_OK;
}

int fido_ec_validate_scalar(const uint8_t scalar[FIDO_P256_SCALAR_SIZE])
{
    if (scalar == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    mbedtls_ecp_keypair key;
    mbedtls_ecp_keypair_init(&key);
    int rc = mbedtls_ecp_read_key(MBEDTLS_ECP_DP_SECP256R1, &key, scalar,
                                  FIDO_P256_SCALAR_SIZE);
    mbedtls_ecp_keypair_free(&key);
    return rc == 0 ? FIDO_OK : FIDO_ERR_CRYPTO;
}

int fido_ec_keygen(uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                   uint8_t pubkey[FIDO_P256_PUBKEY_SIZE], const fido_rng_t *rng)
{
    if (scalar == NULL || pubkey == NULL || rng == NULL || rng->fn == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    fido_mbed_rng_ctx_t rng_ctx = {.rng = rng};
    mbedtls_ecp_keypair key;
    mbedtls_ecp_keypair_init(&key);
    int rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &key, fido_mbed_rng,
                                 &rng_ctx);
    size_t olen = 0;
    if (rc == 0) {
        rc = mbedtls_ecp_write_key_ext(&key, &olen, scalar,
                                       FIDO_P256_SCALAR_SIZE);
        if (rc == 0 && olen != FIDO_P256_SCALAR_SIZE) {
            rc = -1;
        }
    }
    if (rc == 0) {
        olen = 0;
        rc = mbedtls_ecp_write_public_key(&key, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                          &olen, pubkey,
                                          FIDO_P256_PUBKEY_SIZE);
        if (rc == 0 && (olen != FIDO_P256_PUBKEY_SIZE ||
                        pubkey[0] != 0x04u)) {
            rc = -1;
        }
    }
    mbedtls_ecp_keypair_free(&key);
    if (rc != 0) {
        fido_zeroize(scalar, FIDO_P256_SCALAR_SIZE);
        fido_zeroize(pubkey, FIDO_P256_PUBKEY_SIZE);
        return FIDO_ERR_CRYPTO;
    }
    return FIDO_OK;
}

int fido_ec_pubkey_from_scalar(const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                               uint8_t pubkey[FIDO_P256_PUBKEY_SIZE],
                               const fido_rng_t *rng)
{
    if (scalar == NULL || pubkey == NULL || rng == NULL || rng->fn == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    fido_mbed_rng_ctx_t rng_ctx = {.rng = rng};
    mbedtls_ecp_keypair key;
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point q;
    mbedtls_ecp_keypair_init(&key);
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&q);

    int rc = mbedtls_ecp_read_key(MBEDTLS_ECP_DP_SECP256R1, &key, scalar,
                                  FIDO_P256_SCALAR_SIZE);
    if (rc == 0) {
        rc = mbedtls_ecp_export(&key, &grp, &d, NULL);
    }
    if (rc == 0) {
        rc = mbedtls_ecp_mul(&grp, &q, &d, &grp.G, fido_mbed_rng, &rng_ctx);
    }
    size_t olen = 0;
    if (rc == 0) {
        rc = mbedtls_ecp_point_write_binary(&grp, &q,
                                            MBEDTLS_ECP_PF_UNCOMPRESSED, &olen,
                                            pubkey,
                                            FIDO_P256_PUBKEY_SIZE);
        if (rc == 0 && (olen != FIDO_P256_PUBKEY_SIZE ||
                        pubkey[0] != 0x04u)) {
            rc = -1;
        }
    }

    mbedtls_ecp_point_free(&q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    mbedtls_ecp_keypair_free(&key);
    if (rc != 0) {
        fido_zeroize(pubkey, FIDO_P256_PUBKEY_SIZE);
        return FIDO_ERR_CRYPTO;
    }
    return FIDO_OK;
}

int fido_ecdsa_sign_digest(const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                           const uint8_t digest[32], uint8_t *sig,
                           size_t sig_cap, size_t *sig_len,
                           const fido_rng_t *rng)
{
    if (scalar == NULL || digest == NULL || sig == NULL || sig_len == NULL ||
        rng == NULL || rng->fn == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    fido_mbed_rng_ctx_t rng_ctx = {.rng = rng};
    mbedtls_ecp_keypair key;
    mbedtls_ecp_keypair_init(&key);
    int rc = mbedtls_ecp_read_key(MBEDTLS_ECP_DP_SECP256R1, &key, scalar,
                                  FIDO_P256_SCALAR_SIZE);
    size_t olen = 0;
    if (rc == 0) {
        rc = mbedtls_ecdsa_write_signature(
            &key, MBEDTLS_MD_SHA256, digest, 32, sig, sig_cap, &olen,
            fido_mbed_rng, &rng_ctx);
    }
    mbedtls_ecp_keypair_free(&key);
    if (rc != 0 || olen == 0u || olen > sig_cap) {
        *sig_len = 0;
        return FIDO_ERR_CRYPTO;
    }
    *sig_len = olen;
    return FIDO_OK;
}

int fido_ecdsa_verify_digest(const uint8_t pubkey[FIDO_P256_PUBKEY_SIZE],
                             const uint8_t digest[32], const uint8_t *sig,
                             size_t sig_len)
{
    if (pubkey == NULL || digest == NULL || sig == NULL || sig_len == 0u) {
        return FIDO_ERR_INVALID_ARG;
    }
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi r;
    mbedtls_mpi s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    unsigned char *p = (unsigned char *)sig;
    const unsigned char *end = sig + sig_len;
    size_t len = 0;
    int rc = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (rc == 0) {
        rc = mbedtls_ecp_point_read_binary(&grp, &q, pubkey,
                                           FIDO_P256_PUBKEY_SIZE);
    }
    if (rc == 0) {
        rc = mbedtls_ecp_check_pubkey(&grp, &q);
    }
    if (rc == 0) {
        rc = mbedtls_asn1_get_tag(&p, end, &len,
                                  MBEDTLS_ASN1_CONSTRUCTED |
                                      MBEDTLS_ASN1_SEQUENCE);
        if (rc == 0 && (size_t)(end - p) != len) {
            rc = MBEDTLS_ERR_ASN1_LENGTH_MISMATCH;
        }
    }
    const unsigned char *seq_end = p + len;
    if (rc == 0) {
        rc = mbedtls_asn1_get_mpi(&p, seq_end, &r);
    }
    if (rc == 0) {
        rc = mbedtls_asn1_get_mpi(&p, seq_end, &s);
    }
    if (rc == 0 && p != seq_end) {
        rc = MBEDTLS_ERR_ASN1_LENGTH_MISMATCH;
    }
    if (rc == 0) {
        rc = mbedtls_ecdsa_verify(&grp, digest, 32, &q, &r, &s);
    }

    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    return rc == 0 ? FIDO_OK : FIDO_ERR_CRYPTO;
}
