/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable password manager policy and format helpers.
 * This module must not depend on ESP-IDF APIs.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Field limits (inclusive) */
#define PM_NAME_MIN_LEN       1u
#define PM_NAME_MAX_LEN       15u
#define PM_PASSWORD_MIN_LEN   8u
#define PM_PASSWORD_MAX_LEN   64u
#define PM_LOCAL_MIN_LEN      8u
#define PM_LOCAL_MAX_LEN      64u
#define PM_GEN_DEFAULT_LEN    16u
#define PM_GEN_MIN_LEN        8u
#define PM_GEN_MAX_LEN        64u

/* Generated-password character set bit masks. */
#define PM_CHARSET_UPPER      (1u << 0)
#define PM_CHARSET_LOWER      (1u << 1)
#define PM_CHARSET_DIGITS     (1u << 2)
#define PM_CHARSET_SYMBOLS    (1u << 3)
#define PM_CHARSET_ALL        (PM_CHARSET_UPPER | PM_CHARSET_LOWER | \
                               PM_CHARSET_DIGITS | PM_CHARSET_SYMBOLS)

/* Crypto sizes and format constants */
#define PM_KEY_LEN            32u
#define PM_SALT_LEN           16u
#define PM_NONCE_LEN          12u
#define PM_TAG_LEN            16u
#define PM_DEFAULT_ITERATIONS 20000u
#define PM_ITERATIONS_MIN     1000u
#define PM_ITERATIONS_MAX     1000000u

#define PM_META_MAGIC_0         'P'
#define PM_META_MAGIC_1         'M'
#define PM_RECORD_MAGIC_0       'P'
#define PM_RECORD_MAGIC_1       'R'
#define PM_META_FORMAT_VERSION   1u
#define PM_RECORD_FORMAT_VERSION 3u

/* Metadata blob layout:
 * [0..1] magic "PM", [2] version, [3] reserved (0),
 * [4..7] iterations LE, [8..23] salt,
 * [24..35] wrapped-key nonce, [36..67] wrapped vault key, [68..83] tag.
 */
#define PM_META_SALT_OFFSET    8u
#define PM_META_HEADER_LEN     24u
#define PM_META_NONCE_OFFSET   PM_META_HEADER_LEN
#define PM_META_KEY_OFFSET     (PM_META_NONCE_OFFSET + PM_NONCE_LEN)
#define PM_META_TAG_OFFSET     (PM_META_KEY_OFFSET + PM_KEY_LEN)
#define PM_META_BLOB_LEN       (PM_META_TAG_OFFSET + PM_TAG_LEN)

/* Record blob layout (v3), names are plaintext metadata, passwords are secret:
 * [0..1] magic "PR", [2] version = 3, [3] name length,
 * [4..4+name_len-1] plaintext name metadata,
 * [4+name_len..+11] unique random nonce,
 * then AES-256-GCM ciphertext of only the password bytes, tag at end.
 * The entire header [0 .. 4+name_len-1] (magic/version/name length/name)
 * is used as AES-GCM AAD so tampering with record metadata fails decrypt.
 * There is no numeric record ID byte; record identity is its plaintext name.
 */
#define PM_RECORD_HEADER_FIXED_LEN 4u
#define PM_RECORD_NAME_OFFSET      PM_RECORD_HEADER_FIXED_LEN
#define PM_RECORD_AAD_MAX_LEN      (PM_RECORD_HEADER_FIXED_LEN + PM_NAME_MAX_LEN)
#define PM_RECORD_HEADER_LEN(name_len) (PM_RECORD_HEADER_FIXED_LEN + (name_len))
#define PM_RECORD_NONCE_OFFSET(name_len) PM_RECORD_HEADER_LEN(name_len)
#define PM_RECORD_CIPHER_OFFSET(name_len) (PM_RECORD_NONCE_OFFSET(name_len) + PM_NONCE_LEN)
#define PM_RECORD_PASSWORD_MIN    PM_PASSWORD_MIN_LEN
#define PM_RECORD_PASSWORD_MAX    PM_PASSWORD_MAX_LEN
#define PM_RECORD_BLOB_MIN       (PM_RECORD_CIPHER_OFFSET(PM_NAME_MIN_LEN) + PM_RECORD_PASSWORD_MIN + PM_TAG_LEN)
#define PM_RECORD_BLOB_MAX       (PM_RECORD_CIPHER_OFFSET(PM_NAME_MAX_LEN) + PM_RECORD_PASSWORD_MAX + PM_TAG_LEN)

/* Lockout policy (RAM only; a reboot clears the counter and lock).
 * The lock duration is fixed at 60 s: the first four consecutive failures
 * do not lock, the fifth and every later failure lock for 60 s. */
#define PM_LOCKOUT_THRESHOLD   5u
#define PM_LOCKOUT_BASE_S      60u
#define PM_LOCKOUT_MAX_S       60u

typedef enum {
    PM_OK = 0,
    PM_ERR_INVALID_ARG = -1,
    PM_ERR_NAME = -2,
    PM_ERR_PASSWORD = -3,
    PM_ERR_LOCAL_PASSWORD = -4,
    PM_ERR_NOT_INITIALIZED = -5,
    PM_ERR_ALREADY_INITIALIZED = -6,
    PM_ERR_NOT_FOUND = -7,
    PM_ERR_FULL = -8,
    PM_ERR_LOCKED = -9,
    PM_ERR_AUTH = -10,
    PM_ERR_CORRUPT = -11,
    PM_ERR_CRYPTO = -12,
    PM_ERR_STORAGE = -13,
    PM_ERR_NOT_UNLOCKED = -14,
    PM_ERR_BUFFER_TOO_SMALL = -15,
    PM_ERR_BUSY = -16,
    PM_ERR_OUTPUT = -17,
    PM_ERR_DUPLICATE_NAME = -18,
    PM_ERR_RESERVED_NAME = -19
} pm_status_t;

typedef enum {
    PM_OUTPUT_IDLE = 0,
    PM_OUTPUT_TYPING,
    PM_OUTPUT_SUCCESS,
    PM_OUTPUT_FAILED
} pm_output_state_t;

typedef struct {
    pm_output_state_t state;
    pm_status_t result;
    char password[PM_PASSWORD_MAX_LEN + 1];
    size_t password_len;
} pm_output_job_t;

/* RNG callback: fill buf with len unpredictable bytes. */
typedef void (*pm_random_fn)(void *ctx, uint8_t *buf, size_t len);

typedef struct {
    uint32_t iterations;
    uint8_t salt[PM_SALT_LEN];
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t wrapped_key[PM_KEY_LEN];
    uint8_t tag[PM_TAG_LEN];
} pm_meta_fields_t;

typedef struct {
    char name[PM_NAME_MAX_LEN + 1];
    size_t name_len;
    size_t header_len;
    uint8_t nonce[PM_NONCE_LEN];
    uint8_t tag[PM_TAG_LEN];
    size_t ciphertext_len;
    size_t ciphertext_offset;
} pm_record_info_t;

typedef struct {
    uint32_t consecutive_failures;
    uint64_t locked_until_ms;
    bool locked;
} pm_lockout_t;

/* Best-effort compiler-safe memory wipe. */
void pm_secure_zero(void *buf, size_t len);

bool pm_is_printable_ascii(uint8_t c);
bool pm_is_printable_nonspace(uint8_t c);

/* Names: leading/trailing ASCII spaces (0x20) are trimmed; internal spaces are
 * allowed; the trimmed name must be 1..15 printable ASCII bytes. */
void pm_trim_name(const char *name, size_t len,
                  const char **trimmed, size_t *trimmed_len);
pm_status_t pm_validate_name(const char *name, size_t len);
/* Reserved NVS key (case-insensitive, trimmed): "meta". */
bool pm_name_is_reserved(const char *name, size_t len);
/* Canonical comparison: trimmed names, ASCII A-Z folded to a-z, spaces
 * significant. Both arguments are already trimmed by callers. */
bool pm_name_canonical_equal(const char *a, size_t a_len,
                             const char *b, size_t b_len);
/* Deterministic ordering of trimmed names: ASCII A-Z folded to a-z, byte
 * comparison, shorter prefix first. Returns <0, 0 or >0. */
int pm_name_canonical_compare(const char *a, size_t a_len,
                              const char *b, size_t b_len);
pm_status_t pm_validate_password(const char *password, size_t len);
pm_status_t pm_validate_local_password(const char *password, size_t len);

/* Generate a password of requested length (PM_GEN_MIN_LEN..PM_GEN_MAX_LEN)
 * using only characters from the character sets enabled in enabled_mask.
 * enabled_mask must be non-zero and contain only PM_CHARSET_* bits; every
 * enabled set is guaranteed to appear at least once. Invalid masks and
 * arguments return PM_ERR_INVALID_ARG (with out cleared when available). */
pm_status_t pm_generate_password(char *out, size_t out_size, size_t length,
                                 uint8_t enabled_mask,
                                 pm_random_fn rng, void *rng_ctx);

/* Metadata blob codec. */
void pm_meta_build_blob(const pm_meta_fields_t *fields, uint8_t out[PM_META_BLOB_LEN]);
pm_status_t pm_meta_parse_blob(const uint8_t *blob, size_t len, pm_meta_fields_t *out);
void pm_meta_make_aad(const pm_meta_fields_t *fields, uint8_t out[PM_META_HEADER_LEN]);

/* Record blob codec. Name/version are authenticated as GCM AAD. */
pm_status_t pm_record_make_aad(const char *name, size_t name_len,
                               uint8_t out[PM_RECORD_AAD_MAX_LEN], size_t *out_len);
pm_status_t pm_record_build_blob(const char *name, size_t name_len,
                                 const uint8_t nonce[PM_NONCE_LEN],
                                 const uint8_t *ciphertext, size_t ciphertext_len,
                                 const uint8_t tag[PM_TAG_LEN],
                                 uint8_t *out_blob, size_t out_cap, size_t *out_len);
pm_status_t pm_record_parse_blob(const uint8_t *blob, size_t len,
                                 pm_record_info_t *out);

/* Async output job state, owned password buffer and result propagation (pure).
 * Callers in firmware serialize access; worker takes the payload into its own
 * stack buffer via pm_output_job_take_payload(), wipes it there after use, and
 * completes the job with PM_OK or an error status. */
void pm_output_job_init(pm_output_job_t *job);
bool pm_output_job_is_typing(const pm_output_job_t *job);
pm_status_t pm_output_job_try_start(pm_output_job_t *job,
                                    const char *password, size_t password_len,
                                    bool callbacks_available, bool target_ready);
bool pm_output_job_take_payload(pm_output_job_t *job,
                                char *out_password, size_t out_cap,
                                size_t *out_len);
bool pm_output_job_complete(pm_output_job_t *job, pm_status_t result);

/* Fixed-window lockout policy: duration is 0 before PM_LOCKOUT_THRESHOLD
 * consecutive failures and 60 s (capped by PM_LOCKOUT_MAX_S) from the
 * threshold onward; a success resets the counter and lock. */
void pm_lockout_init(pm_lockout_t *state);
bool pm_lockout_can_attempt(pm_lockout_t *state, uint64_t now_ms);
uint32_t pm_lockout_record_failure(pm_lockout_t *state, uint64_t now_ms);
uint32_t pm_lockout_remaining_s(const pm_lockout_t *state, uint64_t now_ms);
void pm_lockout_record_success(pm_lockout_t *state);

#ifdef __cplusplus
}
#endif
