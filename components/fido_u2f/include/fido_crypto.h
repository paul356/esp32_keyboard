/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Thin mbedTLS crypto helpers for the pure U2F engine (host-testable).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

int fido_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
int fido_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data,
                     size_t data_len, uint8_t out[32]);

int fido_aes256_gcm_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *in, size_t len, uint8_t *out,
                            uint8_t tag[FIDO_AEAD_TAG_SIZE]);
int fido_aes256_gcm_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *in, size_t len,
                            const uint8_t tag[FIDO_AEAD_TAG_SIZE],
                            uint8_t *out);

/* Validate that scalar is a canonical P-256 private key (1 <= d < n). */
int fido_ec_validate_scalar(const uint8_t scalar[FIDO_P256_SCALAR_SIZE]);

/* Generate a fresh P-256 keypair and export the big-endian private scalar and
 * uncompressed 65-byte public point (0x04 || X || Y). */
int fido_ec_keygen(uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                   uint8_t pubkey[FIDO_P256_PUBKEY_SIZE], const fido_rng_t *rng);

/* Derive the uncompressed public point from a private scalar. rng is used for
 * scalar-multiplication blinding and must be non-NULL. */
int fido_ec_pubkey_from_scalar(const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                               uint8_t pubkey[FIDO_P256_PUBKEY_SIZE],
                               const fido_rng_t *rng);

/* ECDSA P-256 / SHA-256 over a precomputed 32-byte digest. Emits DER. */
int fido_ecdsa_sign_digest(const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                           const uint8_t digest[32], uint8_t *sig,
                           size_t sig_cap, size_t *sig_len,
                           const fido_rng_t *rng);

/* Verify a DER ECDSA P-256 / SHA-256 signature against an uncompressed
 * public point. Used by host tests and internal self-checks. */
int fido_ecdsa_verify_digest(const uint8_t pubkey[FIDO_P256_PUBKEY_SIZE],
                             const uint8_t digest[32], const uint8_t *sig,
                             size_t sig_len);

#ifdef __cplusplus
}
#endif
