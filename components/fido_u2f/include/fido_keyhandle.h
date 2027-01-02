/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * U2F non-resident 64-byte key handle wrap/unwrap (design section 4.2).
 *
 * Layout:
 *   0..1   magic "FK"
 *   2      handle version = 1
 *   3      flags (bit 0 UP-required = 1, other bits reserved 0)
 *   4..15  12-byte random nonce
 *   16..47 AES-256-GCM ciphertext of the 32-byte P-256 private scalar
 *   48..63 16-byte GCM tag
 *
 * K_wrap = HMAC-SHA256(K_master, "fido-kh-v1" || nonce)
 * AAD    = "FK" || version || flags || appIdHash
 */

#pragma once

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

int fido_keyhandle_wrap(const uint8_t master_key[32],
                        const uint8_t app_id_hash[FIDO_APP_HASH_SIZE],
                        const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                        const fido_rng_t *rng,
                        uint8_t handle[FIDO_KEY_HANDLE_SIZE]);

int fido_keyhandle_unwrap(const uint8_t master_key[32],
                          const uint8_t app_id_hash[FIDO_APP_HASH_SIZE],
                          const uint8_t handle[FIDO_KEY_HANDLE_SIZE],
                          uint8_t scalar[FIDO_P256_SCALAR_SIZE]);

#ifdef __cplusplus
}
#endif
