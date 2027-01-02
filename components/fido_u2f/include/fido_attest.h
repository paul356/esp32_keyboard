/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Per-device P-256 attestation key wrapping and self-signed X.509 v3
 * certificate generation/validation (design sections 4.5 and 4.6).
 */

#pragma once

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Wrap/unwrap the raw 32-byte P-256 attestation private scalar into the
 * 64-byte fido/att_key blob:
 *   "FA" || version(1) || flags(0x01) || nonce(12) || ciphertext(32) || tag(16)
 * K_att = HMAC-SHA256(K_master, "fido-att-v1" || nonce)
 * AAD   = "FA" || version || flags
 */
int fido_attest_wrap_key(const uint8_t master_key[32],
                         const uint8_t scalar[FIDO_P256_SCALAR_SIZE],
                         const fido_rng_t *rng,
                         uint8_t blob[FIDO_ATT_KEY_SIZE]);

int fido_attest_unwrap_key(const uint8_t master_key[32],
                           const uint8_t blob[FIDO_ATT_KEY_SIZE],
                           uint8_t scalar[FIDO_P256_SCALAR_SIZE]);

/*
 * Generate a fresh P-256 attestation key, wrap it under K_master and build a
 * self-signed X.509 v3 DER certificate with the fixed subject/issuer,
 * validity 2026-01-01Z..2046-01-01Z, BasicConstraints CA:FALSE and KeyUsage
 * digitalSignature. The DER is validated before returning and must fit in
 * FIDO_ATT_CERT_MAX (fail closed if larger).
 */
int fido_attest_create_identity(const uint8_t master_key[32],
                                const fido_rng_t *rng,
                                uint8_t att_key_blob[FIDO_ATT_KEY_SIZE],
                                uint8_t cert_der[FIDO_ATT_CERT_MAX],
                                uint16_t *cert_len);

/*
 * Validate a stored DER certificate against the wrapped attestation key:
 * parse DER, size <= FIDO_ATT_CERT_MAX, X.509 v3, subject==issuer and exact
 * fixed subject, fixed validity, CA:FALSE, digitalSignature key usage,
 * nonzero serial, public key matches the unwrapped attestation key and the
 * self-signature verifies. rng is used for public-point derivation blinding.
 */
int fido_attest_validate(const uint8_t *cert_der, size_t cert_len,
                         const uint8_t master_key[32],
                         const uint8_t att_key_blob[FIDO_ATT_KEY_SIZE],
                         const fido_rng_t *rng);

#ifdef __cplusplus
}
#endif
