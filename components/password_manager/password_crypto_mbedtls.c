/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mbedTLS-backed crypto callbacks for the password vault.
 */

#include "password_crypto.h"

#include <string.h>

#include "mbedtls/gcm.h"
#include "mbedtls/sha256.h"

#define PM_SHA256_BLOCK_LEN  64u
#define PM_SHA256_DIGEST_LEN 32u

/* Precompute the HMAC-SHA256 inner/outer states once per PBKDF2 call so each
 * iteration hashes only the 64-byte message blocks instead of re-processing
 * the ipad/opad blocks through mbedtls_md_hmac_reset()/finish(). Output is
 * byte-identical to RFC 8018 PBKDF2-HMAC-SHA256 and uses the configured
 * mbedtls_sha256 backend (hardware SHA when enabled, software otherwise). */
static int pm_hmac_sha256_prepare(mbedtls_sha256_context *ipad_state,
                                  mbedtls_sha256_context *opad_state,
                                  const uint8_t *key, size_t key_len)
{
    uint8_t key_block[PM_SHA256_BLOCK_LEN];
    uint8_t ipad[PM_SHA256_BLOCK_LEN];
    uint8_t opad[PM_SHA256_BLOCK_LEN];
    memset(key_block, 0, sizeof(key_block));

    if (key_len > sizeof(key_block)) {
        int rc = mbedtls_sha256_starts(ipad_state, 0);
        if (rc == 0) {
            rc = mbedtls_sha256_update(ipad_state, key, key_len);
        }
        if (rc == 0) {
            rc = mbedtls_sha256_finish(ipad_state, key_block);
        }
        if (rc != 0) {
            pm_secure_zero(key_block, sizeof(key_block));
            return -1;
        }
    } else if (key_len > 0) {
        memcpy(key_block, key, key_len);
    }

    for (size_t i = 0; i < sizeof(key_block); i++) {
        ipad[i] = (uint8_t)(key_block[i] ^ 0x36u);
        opad[i] = (uint8_t)(key_block[i] ^ 0x5Cu);
    }

    int rc = mbedtls_sha256_starts(ipad_state, 0);
    if (rc == 0) {
        rc = mbedtls_sha256_update(ipad_state, ipad, sizeof(ipad));
    }
    if (rc == 0) {
        rc = mbedtls_sha256_starts(opad_state, 0);
    }
    if (rc == 0) {
        rc = mbedtls_sha256_update(opad_state, opad, sizeof(opad));
    }

    pm_secure_zero(key_block, sizeof(key_block));
    pm_secure_zero(ipad, sizeof(ipad));
    pm_secure_zero(opad, sizeof(opad));
    return rc == 0 ? 0 : -1;
}

static int pm_hmac_sha256_parts(const mbedtls_sha256_context *ipad_state,
                                const mbedtls_sha256_context *opad_state,
                                mbedtls_sha256_context *inner,
                                mbedtls_sha256_context *outer,
                                const uint8_t *part1, size_t part1_len,
                                const uint8_t *part2, size_t part2_len,
                                uint8_t out[PM_SHA256_DIGEST_LEN])
{
    uint8_t inner_digest[PM_SHA256_DIGEST_LEN];
    int rc = 0;

    mbedtls_sha256_clone(inner, ipad_state);
    mbedtls_sha256_clone(outer, opad_state);

    if (mbedtls_sha256_update(inner, part1, part1_len) != 0) {
        rc = -1;
    } else if (part2_len > 0 &&
               mbedtls_sha256_update(inner, part2, part2_len) != 0) {
        rc = -1;
    } else if (mbedtls_sha256_finish(inner, inner_digest) != 0) {
        rc = -1;
    } else if (mbedtls_sha256_update(outer, inner_digest, sizeof(inner_digest)) != 0) {
        rc = -1;
    } else if (mbedtls_sha256_finish(outer, out) != 0) {
        rc = -1;
    }

    pm_secure_zero(inner_digest, sizeof(inner_digest));
    return rc;
}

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

    mbedtls_sha256_context ipad_state;
    mbedtls_sha256_context opad_state;
    mbedtls_sha256_context inner;
    mbedtls_sha256_context outer;
    mbedtls_sha256_init(&ipad_state);
    mbedtls_sha256_init(&opad_state);
    mbedtls_sha256_init(&inner);
    mbedtls_sha256_init(&outer);

    uint8_t u_a[PM_SHA256_DIGEST_LEN];
    uint8_t u_b[PM_SHA256_DIGEST_LEN];
    uint8_t t[PM_SHA256_DIGEST_LEN];
    uint8_t *u = u_a;
    uint8_t *next = u_b;
    memset(u_a, 0, sizeof(u_a));
    memset(u_b, 0, sizeof(u_b));
    memset(t, 0, sizeof(t));

    int rc = pm_hmac_sha256_prepare(&ipad_state, &opad_state,
                                    (const uint8_t *)password, password_len);
    if (rc != 0) {
        goto cleanup;
    }

    uint32_t block_index = 1u;
    size_t produced = 0;
    while (produced < out_len) {
        if (block_index == 0u) {
            rc = -1;
            goto cleanup;
        }
        uint8_t counter[4] = {
            (uint8_t)(block_index >> 24),
            (uint8_t)(block_index >> 16),
            (uint8_t)(block_index >> 8),
            (uint8_t)block_index,
        };

        if (pm_hmac_sha256_parts(&ipad_state, &opad_state, &inner, &outer,
                                 salt, salt_len, counter, sizeof(counter), u) != 0) {
            rc = -1;
            goto cleanup;
        }
        memcpy(t, u, sizeof(t));

        for (uint32_t i = 1u; i < iterations; i++) {
            if (pm_hmac_sha256_parts(&ipad_state, &opad_state, &inner, &outer,
                                     u, PM_SHA256_DIGEST_LEN,
                                     NULL, 0, next) != 0) {
                rc = -1;
                goto cleanup;
            }
            for (size_t j = 0; j < sizeof(t); j++) {
                t[j] = (uint8_t)(t[j] ^ next[j]);
            }
            uint8_t *swap = u;
            u = next;
            next = swap;
        }

        size_t take = out_len - produced;
        if (take > sizeof(t)) {
            take = sizeof(t);
        }
        memcpy(out + produced, t, take);
        produced += take;
        block_index++;
    }

cleanup:
    pm_secure_zero(u_a, sizeof(u_a));
    pm_secure_zero(u_b, sizeof(u_b));
    pm_secure_zero(t, sizeof(t));
    mbedtls_sha256_free(&inner);
    mbedtls_sha256_free(&outer);
    mbedtls_sha256_free(&ipad_state);
    mbedtls_sha256_free(&opad_state);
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
