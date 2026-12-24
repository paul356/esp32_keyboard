/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mbedTLS-backed crypto callbacks for the password vault.
 * Kept separate from the ESP-IDF adapter so the exact crypto wiring can be
 * round-trip tested on a host with mbedTLS sources.
 */

#pragma once

#include "password_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

int pm_crypto_pbkdf2_sha256(void *ctx,
                            const char *password, size_t password_len,
                            const uint8_t *salt, size_t salt_len,
                            uint32_t iterations,
                            uint8_t *out, size_t out_len);

int pm_crypto_aes_gcm_encrypt(void *ctx,
                              const uint8_t key[PM_KEY_LEN],
                              const uint8_t nonce[PM_NONCE_LEN],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *plaintext, size_t plaintext_len,
                              uint8_t *ciphertext, uint8_t tag[PM_TAG_LEN]);

int pm_crypto_aes_gcm_decrypt(void *ctx,
                              const uint8_t key[PM_KEY_LEN],
                              const uint8_t nonce[PM_NONCE_LEN],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *ciphertext, size_t ciphertext_len,
                              const uint8_t tag[PM_TAG_LEN],
                              uint8_t *plaintext);

#ifdef __cplusplus
}
#endif
