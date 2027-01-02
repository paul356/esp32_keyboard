/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Shared constants, error codes and small helpers for the pure C U2F/CTAP1
 * engine. This component is host-testable: it must not include TinyUSB,
 * LVGL, NVS, FreeRTOS or other ESP-IDF headers. Only mbedTLS primitives are
 * used for cryptography.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* FIDO U2F / CTAP1 protocol constants (FIDO U2F 1.2 raw messages). */
#define FIDO_U2F_CLA 0x00u
#define FIDO_U2F_INS_REGISTER 0x01u
#define FIDO_U2F_INS_AUTHENTICATE 0x02u
#define FIDO_U2F_INS_VERSION 0x03u

#define FIDO_U2F_P1_CHECK_ONLY 0x07u
#define FIDO_U2F_P1_AUTHENTICATE 0x03u
#define FIDO_U2F_P1_DONT_ENFORCE_UP 0x08u

#define FIDO_U2F_SW_NO_ERROR 0x9000u
#define FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED 0x6985u
#define FIDO_U2F_SW_WRONG_DATA 0x6A80u
#define FIDO_U2F_SW_WRONG_P1P2 0x6B00u
#define FIDO_U2F_SW_INS_NOT_SUPPORTED 0x6D00u
#define FIDO_U2F_SW_CLA_NOT_SUPPORTED 0x6E00u
#define FIDO_U2F_SW_WRONG_LENGTH 0x6700u
#define FIDO_U2F_SW_INTERNAL_ERROR 0x6F00u

#define FIDO_U2F_VERSION_STRING "U2F_V2"
#define FIDO_U2F_VERSION_STRING_LEN 6u

/* Bounded engine buffers. U2F APDUs and responses are small: a maximum
 * REGISTER response is 1 + 65 + 1 + 64 + 640 (cert) + 72 (DER sig) + 2 = 845
 * bytes; AUTHENTICATE is at most 1 + 4 + 72 + 2 = 79 bytes. Keeping both
 * directions at 1024 bytes lets the async worker use a small static mailbox
 * and avoids multi-kilobyte copies on the main loop. Inputs larger than
 * FIDO_U2F_MAX_APDU are rejected with SW_WRONG_LENGTH without parsing. */
#define FIDO_U2F_MAX_APDU 1024u
#define FIDO_U2F_MAX_RESPONSE 1024u

#define FIDO_CHALLENGE_SIZE 32u
#define FIDO_APP_HASH_SIZE 32u
#define FIDO_P256_SCALAR_SIZE 32u
#define FIDO_P256_PUBKEY_SIZE 65u
#define FIDO_KEY_HANDLE_SIZE 64u
#define FIDO_ATT_KEY_SIZE 64u
#define FIDO_ATT_CERT_MAX 640u
#define FIDO_META_SIZE 44u
#define FIDO_CTR_SIZE 12u

#define FIDO_KEYHANDLE_MAGIC_0 0x46u /* 'F' */
#define FIDO_KEYHANDLE_MAGIC_1 0x4Bu /* 'K' */
#define FIDO_KEYHANDLE_VERSION 1u
#define FIDO_KEYHANDLE_FLAG_UP_REQUIRED 0x01u
#define FIDO_KEYHANDLE_NONCE_OFFSET 4u
#define FIDO_KEYHANDLE_CIPHERTEXT_OFFSET 16u
#define FIDO_KEYHANDLE_TAG_OFFSET 48u
#define FIDO_KEYHANDLE_NONCE_SIZE 12u
#define FIDO_AEAD_TAG_SIZE 16u

#define FIDO_ATTKEY_MAGIC_0 0x46u /* 'F' */
#define FIDO_ATTKEY_MAGIC_1 0x41u /* 'A' */
#define FIDO_ATTKEY_VERSION 1u
#define FIDO_ATTKEY_FLAG_P256 0x01u
#define FIDO_ATTKEY_NONCE_OFFSET 4u
#define FIDO_ATTKEY_CIPHERTEXT_OFFSET 16u
#define FIDO_ATTKEY_TAG_OFFSET 48u

#define FIDO_META_MAGIC_0 0x46u /* 'F' */
#define FIDO_META_MAGIC_1 0x49u /* 'I' */
#define FIDO_META_MAGIC_2 0x44u /* 'D' */
#define FIDO_META_MAGIC_3 0x4Du /* 'M' */
#define FIDO_META_VERSION 1u
#define FIDO_META_FLAG_INITIALIZED 0x01u
#define FIDO_META_FLAG_ENABLED 0x02u
#define FIDO_META_HANDLE_VERSION 1u
#define FIDO_META_ATTEST_VERSION 1u

#define FIDO_CTR_MAGIC_0 0x46u /* 'F' */
#define FIDO_CTR_MAGIC_1 0x43u /* 'C' */
#define FIDO_CTR_MAGIC_2 0x54u /* 'T' */
#define FIDO_CTR_MAGIC_3 0x52u /* 'R' */
#define FIDO_CTR_VERSION 1u
#define FIDO_CTR_WINDOW 256u
#define FIDO_CTR_MAX_BOUND 0xFFFFFF00u

/* NVS namespace and keys used by the prototype FIDO storage layer. */
#define FIDO_NVS_NAMESPACE "fido"
#define FIDO_NVS_KEY_META "meta"
#define FIDO_NVS_KEY_CTR "ctr"
#define FIDO_NVS_KEY_ATT_KEY "att_key"
#define FIDO_NVS_KEY_ATT_CERT "att_cert"

#define FIDO_ATT_SUBJECT "O=ESP32 Keyboard,CN=ESP32-S3 FIDO U2F Attestation"
#define FIDO_ATT_SUBJECT_DN "O=ESP32 Keyboard, CN=ESP32-S3 FIDO U2F Attestation"
#define FIDO_ATT_VALID_FROM "20260101000000"
#define FIDO_ATT_VALID_TO "20460101000000"

typedef enum {
    FIDO_OK = 0,
    FIDO_ERR_INVALID_ARG = -1,
    FIDO_ERR_RNG = -2,
    FIDO_ERR_CRYPTO = -3,
    FIDO_ERR_CORRUPT = -4,
    FIDO_ERR_NOT_FOUND = -5,
    FIDO_ERR_IO = -6,
    FIDO_ERR_FULL = -7,
    FIDO_ERR_EXHAUSTED = -8,
    FIDO_ERR_STATE = -9,
    FIDO_ERR_UNSUPPORTED = -10,
} fido_err_t;

/* RNG seam: production fills from esp_fill_random; host tests inject a
 * deterministic generator. Must return 0 on success. */
typedef int (*fido_rng_fn)(void *ctx, uint8_t *out, size_t len);

typedef struct {
    fido_rng_fn fn;
    void *ctx;
} fido_rng_t;

static inline int fido_rng_bytes(const fido_rng_t *rng, uint8_t *out, size_t len)
{
    if (rng == NULL || rng->fn == NULL || (len > 0u && out == NULL)) {
        return FIDO_ERR_INVALID_ARG;
    }
    return rng->fn(rng->ctx, out, len) == 0 ? FIDO_OK : FIDO_ERR_RNG;
}

void fido_zeroize(void *buf, size_t len);

#ifdef __cplusplus
}
#endif
