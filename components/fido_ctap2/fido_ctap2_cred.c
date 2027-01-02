/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_ctap2_cred.h"

#include <string.h>

#include "fido_crypto.h"

#define CTAP2_CRED_MAGIC_0 0x46u
#define CTAP2_CRED_MAGIC_1 0x32u
#define CTAP2_CRED_VERSION 1u
#define CTAP2_CRED_NONCE_OFFSET 4u
#define CTAP2_CRED_NONCE_SIZE 12u
#define CTAP2_CRED_CIPHERTEXT_OFFSET 16u
#define CTAP2_CRED_TAG_OFFSET 145u
#define CTAP2_CRED_PLAINTEXT_SIZE 129u
#define CTAP2_CRED_PAYLOAD_ALG 0u
#define CTAP2_CRED_PAYLOAD_RP 1u
#define CTAP2_CRED_PAYLOAD_KEY 33u
#define CTAP2_CRED_PAYLOAD_RAND_UV 65u
#define CTAP2_CRED_PAYLOAD_RAND_NO_UV 97u
#define CTAP2_CRED_AAD_SIZE 37u
#define CTAP2_KH_LABEL "fido-c2-v1"
#define CTAP2_KH_LABEL_LEN 10u

_Static_assert(CTAP2_CRED_PAYLOAD_RAND_NO_UV + 32u ==
                   CTAP2_CRED_PLAINTEXT_SIZE,
               "credential plaintext layout");
_Static_assert(CTAP2_CRED_NONCE_OFFSET + CTAP2_CRED_NONCE_SIZE ==
                   CTAP2_CRED_CIPHERTEXT_OFFSET,
               "nonce/ciphertext offset");
_Static_assert(CTAP2_CRED_CIPHERTEXT_OFFSET + CTAP2_CRED_PLAINTEXT_SIZE ==
                   CTAP2_CRED_TAG_OFFSET,
               "ciphertext/tag offset");
_Static_assert(CTAP2_CRED_TAG_OFFSET + FIDO_AEAD_TAG_SIZE ==
                   FIDO_CTAP2_CRED_ID_SIZE,
               "handle size");

static uint8_t alg_byte(int64_t alg)
{
    return alg == FIDO_CTAP2_ALG_EDDSA ? (uint8_t)FIDO_CTAP2_ALG_EDDSA
                                       : (uint8_t)FIDO_CTAP2_ALG_ES256;
}

static void cred_derive_key(const uint8_t master_key[32],
                            const uint8_t nonce[CTAP2_CRED_NONCE_SIZE],
                            uint8_t out[32])
{
    uint8_t input[CTAP2_KH_LABEL_LEN + CTAP2_CRED_NONCE_SIZE];
    memcpy(input, CTAP2_KH_LABEL, CTAP2_KH_LABEL_LEN);
    memcpy(input + CTAP2_KH_LABEL_LEN, nonce, CTAP2_CRED_NONCE_SIZE);
    (void)fido_hmac_sha256(master_key, 32u, input, sizeof(input), out);
    fido_zeroize(input, sizeof(input));
}

static void cred_build_aad(const uint8_t header[4],
                           const uint8_t rp_id_hash[32], uint8_t alg,
                           uint8_t out[CTAP2_CRED_AAD_SIZE])
{
    memcpy(out, header, 4u);
    memcpy(out + 4u, rp_id_hash, 32u);
    out[36] = alg;
}

void fido_ctap2_cred_zeroize(fido_ctap2_cred_t *cred)
{
    if (cred != NULL) {
        fido_zeroize(cred, sizeof(*cred));
    }
}

int fido_ctap2_cred_wrap(const uint8_t master_key[32],
                         const uint8_t rp_id_hash[32],
                         const uint8_t *key32,
                         bool hmac_enabled,
                         const uint8_t cred_random_with_uv[32],
                         const uint8_t cred_random_without_uv[32],
                         int64_t alg,
                         const fido_rng_t *rng,
                         uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE])
{
    if (master_key == NULL || rp_id_hash == NULL || key32 == NULL ||
        cred_random_with_uv == NULL || cred_random_without_uv == NULL ||
        rng == NULL || rng->fn == NULL || handle == NULL ||
        (alg != FIDO_CTAP2_ALG_ES256 && alg != FIDO_CTAP2_ALG_EDDSA)) {
        if (handle != NULL) {
            memset(handle, 0, FIDO_CTAP2_CRED_ID_SIZE);
        }
        return FIDO_ERR_INVALID_ARG;
    }
    memset(handle, 0, FIDO_CTAP2_CRED_ID_SIZE);
    if (alg == FIDO_CTAP2_ALG_ES256 &&
        fido_ec_validate_scalar(key32) != FIDO_OK) {
        return FIDO_ERR_CRYPTO;
    }

    uint8_t nonce[CTAP2_CRED_NONCE_SIZE];
    if (fido_rng_bytes(rng, nonce, sizeof(nonce)) != FIDO_OK) {
        return FIDO_ERR_RNG;
    }
    uint8_t flags = 0u;
    if (alg == FIDO_CTAP2_ALG_EDDSA) {
        flags |= FIDO_CTAP2_CRED_FLAG_EDDSA;
    }
    if (hmac_enabled) {
        flags |= FIDO_CTAP2_CRED_FLAG_HMAC_SECRET;
    }
    uint8_t header[4] = {CTAP2_CRED_MAGIC_0, CTAP2_CRED_MAGIC_1,
                         CTAP2_CRED_VERSION, flags};
    uint8_t plaintext[CTAP2_CRED_PLAINTEXT_SIZE];
    memset(plaintext, 0, sizeof(plaintext));
    plaintext[CTAP2_CRED_PAYLOAD_ALG] = alg_byte(alg);
    memcpy(plaintext + CTAP2_CRED_PAYLOAD_RP, rp_id_hash, 32u);
    memcpy(plaintext + CTAP2_CRED_PAYLOAD_KEY, key32, 32u);
    memcpy(plaintext + CTAP2_CRED_PAYLOAD_RAND_UV, cred_random_with_uv, 32u);
    memcpy(plaintext + CTAP2_CRED_PAYLOAD_RAND_NO_UV, cred_random_without_uv,
           32u);

    uint8_t key[32];
    uint8_t aad[CTAP2_CRED_AAD_SIZE];
    uint8_t ciphertext[CTAP2_CRED_PLAINTEXT_SIZE];
    uint8_t tag[FIDO_AEAD_TAG_SIZE];
    cred_derive_key(master_key, nonce, key);
    cred_build_aad(header, rp_id_hash, plaintext[CTAP2_CRED_PAYLOAD_ALG], aad);
    int rc = fido_aes256_gcm_encrypt(key, nonce, aad, sizeof(aad), plaintext,
                                     sizeof(plaintext), ciphertext, tag);
    if (rc == FIDO_OK) {
        memcpy(handle, header, sizeof(header));
        memcpy(handle + CTAP2_CRED_NONCE_OFFSET, nonce, sizeof(nonce));
        memcpy(handle + CTAP2_CRED_CIPHERTEXT_OFFSET, ciphertext,
               sizeof(ciphertext));
        memcpy(handle + CTAP2_CRED_TAG_OFFSET, tag, sizeof(tag));
    } else {
        fido_zeroize(handle, FIDO_CTAP2_CRED_ID_SIZE);
    }
    fido_zeroize(plaintext, sizeof(plaintext));
    fido_zeroize(ciphertext, sizeof(ciphertext));
    fido_zeroize(tag, sizeof(tag));
    fido_zeroize(aad, sizeof(aad));
    fido_zeroize(key, sizeof(key));
    fido_zeroize(nonce, sizeof(nonce));
    return rc;
}

int fido_ctap2_cred_unwrap(const uint8_t master_key[32],
                           const uint8_t rp_id_hash[32],
                           const uint8_t *handle, size_t handle_len,
                           fido_ctap2_cred_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (master_key == NULL || rp_id_hash == NULL || handle == NULL ||
        out == NULL || handle_len != FIDO_CTAP2_CRED_ID_SIZE) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (handle[0] != CTAP2_CRED_MAGIC_0 || handle[1] != CTAP2_CRED_MAGIC_1 ||
        handle[2] != CTAP2_CRED_VERSION) {
        return FIDO_ERR_CORRUPT;
    }
    uint8_t flags = handle[3];
    if ((flags & (uint8_t)~(FIDO_CTAP2_CRED_FLAG_EDDSA |
                            FIDO_CTAP2_CRED_FLAG_HMAC_SECRET)) != 0u) {
        return FIDO_ERR_CORRUPT;
    }
    int64_t alg = (flags & FIDO_CTAP2_CRED_FLAG_EDDSA)
                      ? FIDO_CTAP2_ALG_EDDSA
                      : FIDO_CTAP2_ALG_ES256;
    uint8_t alg_b = alg_byte(alg);
    uint8_t key[32];
    uint8_t aad[CTAP2_CRED_AAD_SIZE];
    uint8_t plaintext[CTAP2_CRED_PLAINTEXT_SIZE];
    const uint8_t *nonce = handle + CTAP2_CRED_NONCE_OFFSET;
    const uint8_t *ciphertext = handle + CTAP2_CRED_CIPHERTEXT_OFFSET;
    const uint8_t *tag = handle + CTAP2_CRED_TAG_OFFSET;

    cred_derive_key(master_key, nonce, key);
    cred_build_aad(handle, rp_id_hash, alg_b, aad);
    int rc = fido_aes256_gcm_decrypt(key, nonce, aad, sizeof(aad), ciphertext,
                                     sizeof(plaintext), tag, plaintext);
    if (rc == FIDO_OK) {
        if (plaintext[CTAP2_CRED_PAYLOAD_ALG] != alg_b ||
            memcmp(plaintext + CTAP2_CRED_PAYLOAD_RP, rp_id_hash, 32u) != 0u) {
            rc = FIDO_ERR_CORRUPT;
        }
    }
    if (rc == FIDO_OK && alg == FIDO_CTAP2_ALG_ES256 &&
        fido_ec_validate_scalar(plaintext + CTAP2_CRED_PAYLOAD_KEY) !=
            FIDO_OK) {
        rc = FIDO_ERR_CORRUPT;
    }
    if (rc == FIDO_OK) {
        out->alg = alg;
        out->hmac_enabled =
            (flags & FIDO_CTAP2_CRED_FLAG_HMAC_SECRET) != 0u;
        memcpy(out->key, plaintext + CTAP2_CRED_PAYLOAD_KEY, 32u);
        if (out->hmac_enabled) {
            memcpy(out->cred_random_with_uv,
                   plaintext + CTAP2_CRED_PAYLOAD_RAND_UV, 32u);
            memcpy(out->cred_random_without_uv,
                   plaintext + CTAP2_CRED_PAYLOAD_RAND_NO_UV, 32u);
        }
    } else {
        fido_ctap2_cred_zeroize(out);
    }
    fido_zeroize(plaintext, sizeof(plaintext));
    fido_zeroize(aad, sizeof(aad));
    fido_zeroize(key, sizeof(key));
    return rc;
}
