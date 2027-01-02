/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_ctap2_crypto.h"

#include <string.h>

#include <mbedtls/aes.h>
#include <mbedtls/ecp.h>
#include <mbedtls/platform_util.h>

#include "fido_crypto.h"

typedef struct {
    const fido_rng_t *rng;
} ctap2_mbed_rng_ctx_t;

static int ctap2_mbed_rng(void *p_rng, unsigned char *out, size_t len)
{
    ctap2_mbed_rng_ctx_t *ctx = (ctap2_mbed_rng_ctx_t *)p_rng;
    if (ctx == NULL || ctx->rng == NULL) {
        return -1;
    }
    return fido_rng_bytes(ctx->rng, out, len) == FIDO_OK ? 0 : -1;
}

int fido_ctap2_aes256_cbc_encrypt(const uint8_t key[32], const uint8_t iv[16],
                                  const uint8_t *in, size_t len, uint8_t *out)
{
    if (key == NULL || iv == NULL || in == NULL || out == NULL ||
        len == 0u || (len % 16u) != 0u) {
        return FIDO_ERR_INVALID_ARG;
    }
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    uint8_t iv_copy[16];
    memcpy(iv_copy, iv, sizeof(iv_copy));
    int rc = mbedtls_aes_setkey_enc(&aes, key, 256);
    if (rc == 0) {
        rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, len, iv_copy, in,
                                   out);
    }
    mbedtls_aes_free(&aes);
    fido_zeroize(iv_copy, sizeof(iv_copy));
    return rc == 0 ? FIDO_OK : FIDO_ERR_CRYPTO;
}

int fido_ctap2_aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16],
                                  const uint8_t *in, size_t len, uint8_t *out)
{
    if (key == NULL || iv == NULL || in == NULL || out == NULL ||
        len == 0u || (len % 16u) != 0u) {
        return FIDO_ERR_INVALID_ARG;
    }
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    uint8_t iv_copy[16];
    memcpy(iv_copy, iv, sizeof(iv_copy));
    int rc = mbedtls_aes_setkey_dec(&aes, key, 256);
    if (rc == 0) {
        rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, len, iv_copy, in,
                                   out);
    }
    mbedtls_aes_free(&aes);
    fido_zeroize(iv_copy, sizeof(iv_copy));
    if (rc != 0) {
        if (out != NULL && len > 0u) {
            fido_zeroize(out, len);
        }
        return FIDO_ERR_CRYPTO;
    }
    return FIDO_OK;
}

void fido_ctap2_key_agreement_zeroize(fido_ctap2_key_agreement_t *ka)
{
    if (ka != NULL) {
        fido_zeroize(ka, sizeof(*ka));
    }
}

int fido_ctap2_key_agreement_ensure(fido_ctap2_key_agreement_t *ka,
                                    const fido_rng_t *rng)
{
    if (ka == NULL || rng == NULL || rng->fn == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (ka->ready) {
        if (ka->pub[0] == 0x04u &&
            fido_ec_validate_scalar(ka->priv) == FIDO_OK) {
            return FIDO_OK;
        }
        fido_ctap2_key_agreement_zeroize(ka);
    }
    memset(ka, 0, sizeof(*ka));
    int rc = fido_ec_keygen(ka->priv, ka->pub, rng);
    if (rc != FIDO_OK || fido_ec_validate_scalar(ka->priv) != FIDO_OK ||
        ka->pub[0] != 0x04u) {
        fido_ctap2_key_agreement_zeroize(ka);
        return rc != FIDO_OK ? rc : FIDO_ERR_CRYPTO;
    }
    ka->ready = true;
    return FIDO_OK;
}

int fido_ctap2_ecdh_p256(const fido_ctap2_key_agreement_t *ka,
                         const fido_rng_t *rng,
                         const uint8_t peer_pub[65], uint8_t shared_x[32])
{
    if (ka == NULL || !ka->ready || rng == NULL || rng->fn == NULL ||
        peer_pub == NULL || shared_x == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (ka->pub[0] != 0x04u || peer_pub[0] != 0x04u ||
        fido_ec_validate_scalar(ka->priv) != FIDO_OK) {
        return FIDO_ERR_CRYPTO;
    }

    ctap2_mbed_rng_ctx_t rng_ctx = {.rng = rng};
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q_peer;
    mbedtls_ecp_point q_shared;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q_peer);
    mbedtls_ecp_point_init(&q_shared);
    mbedtls_mpi_init(&d);

    int merr = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (merr == 0) {
        merr = mbedtls_ecp_point_read_binary(&grp, &q_peer, peer_pub,
                                             FIDO_P256_PUBKEY_SIZE);
    }
    if (merr == 0) {
        merr = mbedtls_ecp_check_pubkey(&grp, &q_peer);
    }
    if (merr == 0) {
        merr = mbedtls_mpi_read_binary(&d, ka->priv,
                                       FIDO_CTAP2_KEY_AGREEMENT_PRIV_SIZE);
    }
    if (merr == 0) {
        merr = mbedtls_ecp_mul(&grp, &q_shared, &d, &q_peer, ctap2_mbed_rng,
                               &rng_ctx);
    }
    size_t olen = 0u;
    uint8_t shared_pub[FIDO_P256_PUBKEY_SIZE];
    memset(shared_pub, 0, sizeof(shared_pub));
    if (merr == 0) {
        merr = mbedtls_ecp_point_write_binary(
            &grp, &q_shared, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, shared_pub,
            sizeof(shared_pub));
    }
    if (merr == 0) {
        if (olen != sizeof(shared_pub) || shared_pub[0] != 0x04u) {
            merr = -1;
        } else {
            memcpy(shared_x, shared_pub + 1u, 32u);
        }
    }
    fido_zeroize(shared_pub, sizeof(shared_pub));

    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&q_shared);
    mbedtls_ecp_point_free(&q_peer);
    mbedtls_ecp_group_free(&grp);
    if (merr != 0) {
        fido_zeroize(shared_x, 32u);
        return FIDO_ERR_CRYPTO;
    }
    return FIDO_OK;
}

int fido_ctap2_ct_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0u ? 1 : 0;
}
