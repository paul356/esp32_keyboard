/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Non-resident CTAP2 credential handle (161 bytes):
 *   0..1    magic "F2" (0x46 0x32)
 *   2       version 1
 *   3       flags: bit0 alg (0=ES256/-7, 1=EdDSA/-8), bit1 hmac-secret
 *           randoms present; other bits reserved 0
 *   4..15   12-byte random nonce
 *   16..144 AES-256-GCM ciphertext (129 bytes plaintext:
 *           alg(1) || rpIdHash(32) || key(32) ||
 *           CredRandomWithUV(32) || CredRandomWithoutUV(32))
 *   145..160 16-byte GCM tag
 *
 * K_wrap = HMAC-SHA256(K_master, "fido-c2-v1" || nonce)
 * AAD    = "F2" || version || flags || rpIdHash || algByte
 *
 * The magic differs from the CTAP1 "FK" handle and length differs (161 vs
 * 64) so CTAP1 and CTAP2 handles can never be confused.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FIDO_CTAP2_ALG_ES256 (-7)
#define FIDO_CTAP2_ALG_EDDSA (-8)
#define FIDO_CTAP2_CRED_ID_SIZE 161u
#define FIDO_CTAP2_CRED_FLAG_EDDSA 0x01u
#define FIDO_CTAP2_CRED_FLAG_HMAC_SECRET 0x02u

typedef struct {
    int64_t alg;
    bool hmac_enabled;
    uint8_t key[32];                  /* P-256 scalar or Ed25519 seed */
    uint8_t cred_random_with_uv[32];  /* CTAP2 CredRandomWithUV */
    uint8_t cred_random_without_uv[32]; /* CTAP2 CredRandomWithoutUV */
} fido_ctap2_cred_t;

int fido_ctap2_cred_wrap(const uint8_t master_key[32],
                         const uint8_t rp_id_hash[32],
                         const uint8_t *key32,
                         bool hmac_enabled,
                         const uint8_t cred_random_with_uv[32],
                         const uint8_t cred_random_without_uv[32],
                         int64_t alg,
                         const fido_rng_t *rng,
                         uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE]);

int fido_ctap2_cred_unwrap(const uint8_t master_key[32],
                           const uint8_t rp_id_hash[32],
                           const uint8_t *handle, size_t handle_len,
                           fido_ctap2_cred_t *out);

/* Zeroize the decrypted credential material. */
void fido_ctap2_cred_zeroize(fido_ctap2_cred_t *cred);

#ifdef __cplusplus
}
#endif
