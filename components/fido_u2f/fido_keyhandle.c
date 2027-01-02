/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_keyhandle.h"

#include <string.h>

#include "fido_crypto.h"

#define FIDO_KH_LABEL "fido-kh-v1"
#define FIDO_KH_LABEL_LEN 10u
#define FIDO_KH_AAD_SIZE 36u

static void derive_wrap_key(const uint8_t master_key[32],
                            const uint8_t nonce[FIDO_KEYHANDLE_NONCE_SIZE],
                            uint8_t out[32])
{
    uint8_t input[FIDO_KH_LABEL_LEN + FIDO_KEYHANDLE_NONCE_SIZE];
    memcpy(input, FIDO_KH_LABEL, FIDO_KH_LABEL_LEN);
    memcpy(input + FIDO_KH_LABEL_LEN, nonce, FIDO_KEYHANDLE_NONCE_SIZE);
    (void)fido_hmac_sha256(master_key, 32u, input, sizeof(input), out);
    fido_zeroize(input, sizeof(input));
}

static void build_aad(const uint8_t header[4],
                      const uint8_t app_id_hash[FIDO_APP_HASH_SIZE],
                      uint8_t out[FIDO_KH_AAD_SIZE])
{
    memcpy(out, header, 4u);
    memcpy(out + 4u, app_id_hash, FIDO_APP_HASH_SIZE);
}

int fido_keyhandle_wrap(const uint8_t master_key[32],
                        const uint8_t app_id_hash[FIDO_APP_HASH_SIZE],
                        const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                        const fido_rng_t *rng,
                        uint8_t handle[FIDO_KEY_HANDLE_SIZE])
{
    if (master_key == NULL || app_id_hash == NULL || scalar == NULL ||
        rng == NULL || handle == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    memset(handle, 0, FIDO_KEY_HANDLE_SIZE);

    if (fido_ec_validate_scalar(scalar) != FIDO_OK) {
        return FIDO_ERR_CRYPTO;
    }

    uint8_t nonce[FIDO_KEYHANDLE_NONCE_SIZE];
    if (fido_rng_bytes(rng, nonce, sizeof(nonce)) != FIDO_OK) {
        return FIDO_ERR_RNG;
    }

    uint8_t header[4] = {FIDO_KEYHANDLE_MAGIC_0, FIDO_KEYHANDLE_MAGIC_1,
                         FIDO_KEYHANDLE_VERSION,
                         FIDO_KEYHANDLE_FLAG_UP_REQUIRED};
    uint8_t key[32];
    uint8_t aad[FIDO_KH_AAD_SIZE];
    uint8_t ciphertext[FIDO_P256_SCALAR_SIZE];
    uint8_t tag[FIDO_AEAD_TAG_SIZE];
    derive_wrap_key(master_key, nonce, key);
    build_aad(header, app_id_hash, aad);

    int rc = fido_aes256_gcm_encrypt(key, nonce, aad, sizeof(aad), scalar,
                                     FIDO_P256_SCALAR_SIZE, ciphertext, tag);
    if (rc == FIDO_OK) {
        memcpy(handle, header, sizeof(header));
        memcpy(handle + FIDO_KEYHANDLE_NONCE_OFFSET, nonce, sizeof(nonce));
        memcpy(handle + FIDO_KEYHANDLE_CIPHERTEXT_OFFSET, ciphertext,
               sizeof(ciphertext));
        memcpy(handle + FIDO_KEYHANDLE_TAG_OFFSET, tag, sizeof(tag));
    } else {
        fido_zeroize(handle, FIDO_KEY_HANDLE_SIZE);
    }

    fido_zeroize(ciphertext, sizeof(ciphertext));
    fido_zeroize(tag, sizeof(tag));
    fido_zeroize(aad, sizeof(aad));
    fido_zeroize(key, sizeof(key));
    fido_zeroize(nonce, sizeof(nonce));
    return rc;
}

int fido_keyhandle_unwrap(const uint8_t master_key[32],
                          const uint8_t app_id_hash[FIDO_APP_HASH_SIZE],
                          const uint8_t handle[FIDO_KEY_HANDLE_SIZE],
                          uint8_t scalar[FIDO_P256_SCALAR_SIZE])
{
    if (master_key == NULL || app_id_hash == NULL || handle == NULL ||
        scalar == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    memset(scalar, 0, FIDO_P256_SCALAR_SIZE);

    if (handle[0] != FIDO_KEYHANDLE_MAGIC_0 ||
        handle[1] != FIDO_KEYHANDLE_MAGIC_1 ||
        handle[2] != FIDO_KEYHANDLE_VERSION ||
        handle[3] != FIDO_KEYHANDLE_FLAG_UP_REQUIRED) {
        return FIDO_ERR_CORRUPT;
    }

    uint8_t key[32];
    uint8_t aad[FIDO_KH_AAD_SIZE];
    uint8_t plaintext[FIDO_P256_SCALAR_SIZE];
    const uint8_t *nonce = handle + FIDO_KEYHANDLE_NONCE_OFFSET;
    const uint8_t *ciphertext = handle + FIDO_KEYHANDLE_CIPHERTEXT_OFFSET;
    const uint8_t *tag = handle + FIDO_KEYHANDLE_TAG_OFFSET;

    derive_wrap_key(master_key, nonce, key);
    build_aad(handle, app_id_hash, aad);

    int rc = fido_aes256_gcm_decrypt(key, nonce, aad, sizeof(aad), ciphertext,
                                     sizeof(plaintext), tag, plaintext);
    if (rc == FIDO_OK &&
        fido_ec_validate_scalar(plaintext) != FIDO_OK) {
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
