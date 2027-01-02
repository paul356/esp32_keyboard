/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * CTAP2 cryptographic helpers: AES-256-CBC (zero IV), persistent P-256
 * key agreement (PIN/UV auth protocol v1 key agreement primitive for
 * hmac-secret), and constant-time compare.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FIDO_CTAP2_AES_KEY_SIZE 32u
#define FIDO_CTAP2_HMAC_KEY_SIZE 32u
#define FIDO_CTAP2_KEY_AGREEMENT_PRIV_SIZE 32u
#define FIDO_CTAP2_KEY_AGREEMENT_PUB_SIZE 65u

/* Per-boot authenticator key agreement keypair for CTAP PIN/UV auth protocol
 * v1 (used by authenticatorClientPIN getKeyAgreement and hmac-secret).
 * Worker-owned memory only; never persisted, logged or exported. The private
 * scalar must be zeroized on reset. */
typedef struct {
    bool ready;
    uint8_t priv[FIDO_CTAP2_KEY_AGREEMENT_PRIV_SIZE];
    uint8_t pub[FIDO_CTAP2_KEY_AGREEMENT_PUB_SIZE];
} fido_ctap2_key_agreement_t;

/* AES-256-CBC with caller-supplied IV (zero IV for hmac-secret). No padding;
 * len must be a non-zero multiple of 16. Returns FIDO_OK or error. */
int fido_ctap2_aes256_cbc_encrypt(const uint8_t key[32], const uint8_t iv[16],
                                  const uint8_t *in, size_t len, uint8_t *out);
int fido_ctap2_aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16],
                                  const uint8_t *in, size_t len, uint8_t *out);

/* Lazily generate the per-boot P-256 key agreement keypair on the worker.
 * Repeated calls return FIDO_OK without regenerating while ready. */
int fido_ctap2_key_agreement_ensure(fido_ctap2_key_agreement_t *ka,
                                    const fido_rng_t *rng);

/* ECDH P-256 with the stored authenticator private scalar and a peer
 * uncompressed public point (0x04 || X || Y, validated on curve and not the
 * point at infinity). Returns the 32-byte x-coordinate shared secret Z.
 * Secret scalars/MPI values are zeroized/freed on all paths. */
int fido_ctap2_ecdh_p256(const fido_ctap2_key_agreement_t *ka,
                         const fido_rng_t *rng,
                         const uint8_t peer_pub[65], uint8_t shared_x[32]);

void fido_ctap2_key_agreement_zeroize(fido_ctap2_key_agreement_t *ka);

int fido_ctap2_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

#ifdef __cplusplus
}
#endif
