/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable encrypted password vault core.
 * Storage, crypto, RNG and time are injected through callbacks so the
 * state machine and authentication gating can be tested on a host while
 * the firmware adapter wires mbedTLS, NVS and esp_fill_random.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_NVS_NAMESPACE        "pwvault"
#define PM_META_NVS_KEY         "meta"
#define PM_RECORD_KEY_SIZE      4u /* "rNN" + NUL */
#define PM_BACKUP_INDEX_LEN     13u /* 104 bits: IDs 1..99, bit id-1 */

typedef struct {
    void *ctx;

    /* PBKDF2-HMAC-SHA256(password, salt, iterations) -> out. 0 on success. */
    int (*pbkdf2_sha256)(void *ctx,
                         const char *password, size_t password_len,
                         const uint8_t *salt, size_t salt_len,
                         uint32_t iterations,
                         uint8_t *out, size_t out_len);

    /* AES-256-GCM encrypt/decrypt with 12-byte nonce and 16-byte tag.
     * Encrypt/decrypt return 0 on success, non-zero on failure.
     * Decrypt must not treat unauthenticated data as plaintext. */
    int (*aes_gcm_encrypt)(void *ctx,
                           const uint8_t key[PM_KEY_LEN],
                           const uint8_t nonce[PM_NONCE_LEN],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *plaintext, size_t plaintext_len,
                           uint8_t *ciphertext, uint8_t tag[PM_TAG_LEN]);

    int (*aes_gcm_decrypt)(void *ctx,
                           const uint8_t key[PM_KEY_LEN],
                           const uint8_t nonce[PM_NONCE_LEN],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *ciphertext, size_t ciphertext_len,
                           const uint8_t tag[PM_TAG_LEN],
                           uint8_t *plaintext);

    void (*random_bytes)(void *ctx, uint8_t *buf, size_t len);
    uint64_t (*now_ms)(void *ctx);

    /* Read blob: 0 found, 1 not found, <0 error.
     * If the stored blob is larger than cap, return 0 and set *out_len to
     * the stored size (the core treats the size mismatch as corruption). */
    int (*kv_read)(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len);
    int (*kv_write)(void *ctx, const char *key, const uint8_t *data, size_t len);
    int (*kv_erase)(void *ctx, const char *key);
    int (*kv_exists)(void *ctx, const char *key); /* 1 exists, 0 absent, <0 error */
} pm_vault_ops_t;

typedef struct {
    pm_vault_ops_t ops;
    pm_lockout_t lockout;
    bool unlocked;
    uint8_t vault_key[PM_KEY_LEN];
} pm_vault_t;

typedef struct {
    uint8_t id;
    char name[PM_NAME_MAX_LEN + 1];
} pm_entry_t;

bool pm_record_key(uint8_t id, char out[PM_RECORD_KEY_SIZE]);

pm_status_t pm_vault_init(pm_vault_t *vault, const pm_vault_ops_t *ops);
void pm_vault_lock(pm_vault_t *vault);
bool pm_vault_is_unlocked(const pm_vault_t *vault);

/* Metadata probe: PM_OK + *initialized false when no vault exists. */
pm_status_t pm_vault_probe(pm_vault_t *vault, bool *initialized);

/* First-run setup: generates salt/vault key, wraps the vault key and stores
 * metadata, leaving the vault unlocked for the initial record add. */
pm_status_t pm_vault_setup(pm_vault_t *vault,
                           const char *local_password, size_t local_len);

/* Unlock with local password. Enforces the in-RAM lockout policy and never
 * invokes KDF/decrypt while locked. On success the vault key stays in RAM
 * until pm_vault_lock(). */
pm_status_t pm_vault_unlock(pm_vault_t *vault,
                            const char *local_password, size_t local_len);

uint32_t pm_vault_lockout_remaining_s(pm_vault_t *vault);

/* Record existence and plaintext name/list metadata do not require an unlocked vault. */
pm_status_t pm_vault_exists(pm_vault_t *vault, uint8_t id, bool *exists);

/* Read a record's plaintext name metadata without decrypting its password. */
pm_status_t pm_vault_get_name(pm_vault_t *vault, uint8_t id,
                              char *name_out, size_t name_cap, size_t *name_len_out);

/* List ID + plaintext name metadata without unlocking; passwords are never decrypted. */
pm_status_t pm_vault_list(pm_vault_t *vault, pm_entry_t *entries,
                          size_t max_entries, size_t *count_out);

/* All operations below require an unlocked vault. */
pm_status_t pm_vault_add(pm_vault_t *vault,
                         const char *name, size_t name_len,
                         const char *password, size_t password_len,
                         uint8_t *out_id);

/* Decrypt only the password for one record. Output buffer is zeroed on error;
 * password_out requires cap >= password_len + 1. */
pm_status_t pm_vault_decrypt(pm_vault_t *vault, uint8_t id,
                             char *password_out, size_t password_cap,
                             size_t *password_len_out);

pm_status_t pm_vault_delete(pm_vault_t *vault, uint8_t id);

/* Read-only raw vault backup helpers. These only read and structurally
 * validate existing NVS blobs; they never decrypt, derive keys, unlock or
 * change lockout state. Provided output buffers (non-NULL) are wiped on
 * failure. */
pm_status_t pm_vault_backup_index(pm_vault_t *vault,
                                  uint8_t out[PM_BACKUP_INDEX_LEN]);
pm_status_t pm_vault_read_raw_meta(pm_vault_t *vault,
                                   uint8_t *out, size_t out_cap, size_t *out_len);
pm_status_t pm_vault_read_raw_record(pm_vault_t *vault, uint8_t id,
                                     uint8_t *out, size_t out_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif
