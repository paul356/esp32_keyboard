/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mbedTLS-backed crypto callbacks for the password vault.
 */

#include "password_crypto.h"

#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

int pm_crypto_pbkdf2_sha256(void *ctx,
                            const char *password, size_t password_len,
                            const uint8_t *salt, size_t salt_len,
                            uint32_t iterations,
                            uint8_t *out, size_t out_len)
{
    (void)ctx;
    if (!password || !salt || !out || iterations == 0 || out_len == 0) {
        return -1;
    }
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                           (const unsigned char *)password, password_len,
                                           salt, salt_len,
                                           (unsigned int)iterations,
                                           (uint32_t)out_len,
                                           out);
    return rc == 0 ? 0 : -1;
}

int pm_crypto_aes_gcm_encrypt(void *ctx,
                              const uint8_t key[PM_KEY_LEN],
                              const uint8_t nonce[PM_NONCE_LEN],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *plaintext, size_t plaintext_len,
                              uint8_t *ciphertext, uint8_t tag[PM_TAG_LEN])
{
    (void)ctx;
    if (!key || !nonce || !plaintext || !ciphertext || !tag) {
        return -1;
    }
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_crypt_and_tag(&gcm,
                                       MBEDTLS_GCM_ENCRYPT,
                                       plaintext_len,
                                       nonce, PM_NONCE_LEN,
                                       aad, aad_len,
                                       plaintext,
                                       ciphertext,
                                       PM_TAG_LEN,
                                       tag);
    }
    mbedtls_gcm_free(&gcm);
    return rc == 0 ? 0 : -1;
}

int pm_crypto_aes_gcm_decrypt(void *ctx,
                              const uint8_t key[PM_KEY_LEN],
                              const uint8_t nonce[PM_NONCE_LEN],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *ciphertext, size_t ciphertext_len,
                              const uint8_t tag[PM_TAG_LEN],
                              uint8_t *plaintext)
{
    (void)ctx;
    if (!key || !nonce || !ciphertext || !tag || !plaintext) {
        return -1;
    }
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_auth_decrypt(&gcm,
                                      ciphertext_len,
                                      nonce, PM_NONCE_LEN,
                                      aad, aad_len,
                                      tag, PM_TAG_LEN,
                                      ciphertext,
                                      plaintext);
    }
    mbedtls_gcm_free(&gcm);
    return rc == 0 ? 0 : -1;
}
