/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Self-contained RFC 8032 Ed25519 (pure C, no mbedTLS/PSA dependency).
 *
 * Prototype software implementation based on 16-bit limb field arithmetic
 * (TweetNaCl-style), with square-and-multiply scalar multiplication and a
 * scalar-reduction loop that uses data-dependent conditional subtraction
 * (not constant-time). It is not hardened against physical/fault/compiler
 * side channels; secret material is zeroized on all paths but stack
 * caching/compiler behavior is not audited. Verification uses strict point
 * decoding (canonical y/x encoding) and rejects small-order A and R.
 */

#ifndef FIDO_ED25519_H
#define FIDO_ED25519_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int fido_ed25519_public_key(const uint8_t seed[32], uint8_t pub[32]);
int fido_ed25519_sign(const uint8_t seed[32], const uint8_t *msg, size_t len,
                      uint8_t sig[64]);
int fido_ed25519_verify(const uint8_t pub[32], const uint8_t *msg, size_t len,
                        const uint8_t sig[64]);

#ifdef __cplusplus
}
#endif

#endif
