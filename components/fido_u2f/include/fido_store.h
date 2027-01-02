/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure-C FIDO NVS persistence model (design section 4.5). The firmware
 * service adapts ESP-IDF NVS to fido_store_ops_t; host tests inject a fake
 * NVS with fault injection.
 *
 * Namespace `fido` keys (exactly):
 *   meta     44 B  magic "FIDM", format version, flags(initialized/enabled),
 *                  handle format version, attestation version, 32 B master
 *                  key, CRC32
 *   ctr      12 B  magic "FCTR", version, reserved, uint32 LE persisted
 *                  exclusive bound P (256-aligned, max 0xFFFFFF00)
 *   att_key  64 B  "FA" || version || flags(0x01) || nonce(12) ||
 *                  ciphertext(32) || tag(16)
 *   att_cert <=640 B DER self-signed X.509 v3 attestation certificate
 */

#pragma once

#include "fido_attest.h"
#include "fido_common.h"
#include "fido_counter.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    /* get_blob: FIDO_OK, FIDO_ERR_NOT_FOUND, FIDO_ERR_FULL or FIDO_ERR_IO.
     * On success *len holds the stored length; if cap is too small return
     * FIDO_ERR_FULL/IO without overflowing. */
    int (*get_blob)(void *ctx, const char *key, uint8_t *buf, size_t cap,
                    size_t *len);
    /* set_blob stages a blob; the caller commits explicitly. */
    int (*set_blob)(void *ctx, const char *key, const uint8_t *data,
                    size_t len);
    /* Erase only the `fido` namespace (never other namespaces). */
    int (*erase_all)(void *ctx);
    /* Persist all staged writes/erases. */
    int (*commit)(void *ctx);
} fido_store_ops_t;

typedef struct {
    const fido_store_ops_t *ops;
    fido_rng_t rng;
    bool storage_ok;
    bool initialized;
    bool enabled;
    uint8_t master_key[32];
    uint8_t att_key[FIDO_ATT_KEY_SIZE];
    uint8_t att_cert[FIDO_ATT_CERT_MAX];
    uint16_t att_cert_len;
    fido_counter_t counter;
} fido_store_t;

/* Initialize from NVS, running atomic first-init when no initialized meta
 * exists. On any storage/corruption/validation failure storage_ok=false and
 * no identity is exposed; the caller can recover only through reset. */
int fido_store_init(fido_store_t *store, const fido_store_ops_t *ops,
                    const fido_rng_t *rng);

/* Persist the logical enable/disable policy in meta. Default after first
 * init is enabled. */
int fido_store_set_enabled(fido_store_t *store, bool enabled);

/* Reserve the next signature counter value under the persisted-bound policy.
 * Persists the next bound before returning any value in a new window. */
int fido_store_counter_next(fido_store_t *store, uint32_t *value);

/* Erase only the `fido` namespace and zeroize all RAM copies. Does not touch
 * other NVS namespaces. Call fido_store_init() afterwards to create a fresh
 * identity. */
int fido_store_reset(fido_store_t *store);

/* Zeroize RAM copies and clear store state (ops/rng pointers are kept). */
void fido_store_clear(fido_store_t *store);

/* Non-secret current counter position (next value that would be issued). */
uint32_t fido_store_counter_value(const fido_store_t *store);

#ifdef __cplusplus
}
#endif
