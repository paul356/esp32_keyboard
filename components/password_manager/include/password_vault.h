/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable encrypted password vault core.
 *
 * Physical NVS storage is name-keyed: metadata lives under the reserved key
 * "meta"; every password record is stored directly under the NVS key equal to
 * its trimmed plaintext name (ASCII case preserved, max 15 bytes). Record
 * identity and lookup are by canonical plaintext name only; there are no
 * numeric record IDs. No rNN record keys are created or read, and legacy rNN
 * records and v2 record blobs are intentionally ignored (no migration).
 *
 * Storage, crypto, RNG and time are injected through callbacks so the state
 * machine and authentication gating can be tested on a host while the
 * firmware adapter wires mbedTLS, NVS and esp_fill_random.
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
#define PM_VAULT_NAMESPACE_A    PM_NVS_NAMESPACE
#define PM_VAULT_NAMESPACE_B    "pwvault_b"
#define PM_CONTROL_NAMESPACE    "pwctl"
#define PM_CONTROL_NVS_KEY      "state"
#define PM_META_NVS_KEY         "meta"
#define PM_NVS_KEY_MAX_LEN      PM_NAME_MAX_LEN
#define PM_NVS_KEY_SIZE         (PM_NVS_KEY_MAX_LEN + 1u)

/* Double-buffer vault slots: the active slot is addressed by the ordinary
 * vault callbacks; the other slot is only used for restore staging and is
 * never exposed by read/list/backup/admin paths. */
#define PM_VAULT_SLOT_A         0u
#define PM_VAULT_SLOT_B         1u

/* Dedicated control-state blob in namespace "pwctl" under key "state".
 * Layout (16 bytes, little-endian):
 *   [0]='P', [1]='C', [2]=version(1), [3]=active_slot(0/1),
 *   [4..7]=reserved(0), [8..15]=vault_revision u64 LE.
 * Missing control state maps a legacy initialized vault to active slot A with
 * revision 0. A 16-byte payload fits one 32-byte NVS variable-length data
 * chunk; one nvs_set_blob/nvs_commit writes it atomically (NVS replaces the
 * blob-index entry only after the data chunk is written and CRC-checked). */
#define PM_CONTROL_MAGIC_0      'P'
#define PM_CONTROL_MAGIC_1      'C'
#define PM_CONTROL_FORMAT_VERSION 1u
#define PM_CONTROL_BLOB_LEN     16u
#define PM_CONTROL_REVISION_OFFSET 8u

typedef struct {
    bool present;
    uint8_t active_slot;
    uint64_t revision;
} pm_vault_control_t;

/* Documented ops return code for storage-capacity exhaustion. kv_write (and
 * optionally kv_erase) returns PM_KV_ERR_FULL when the backing store has no
 * space left; metadata setup, record add and record update map it to
 * PM_ERR_FULL. All other non-zero failures map to PM_ERR_STORAGE. */
#define PM_KV_ERR_FULL          2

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

    /* Enumerate blob keys in the vault namespace (any order). cb returns 0 to
     * continue, >0 to stop cleanly, <0 to abort with an error. The callback
     * must not mutate storage: the core only reads/copies keys and blobs
     * during iteration. Return 0 on normal completion (including an empty or
     * missing namespace), <0 on storage error. */
    int (*kv_iterate)(void *ctx,
                      int (*cb)(void *cb_ctx, const char *key),
                      void *cb_ctx);

    /* Optional revision persistence. When revision_read is NULL the legacy
     * in-core behavior is preserved: pm_vault_get_revision reports 0 and
     * mutations do not persist revisions. When provided, revision_read
     * returns 0 on success and writes the current revision, while
     * revision_write returns 0 on success, PM_KV_ERR_FULL when storage is
     * full, or <0 on another failure. Mutations reserve current+1 before
     * writing and roll back on ordinary failure. */
    int (*revision_read)(void *ctx, uint64_t *revision_out);
    int (*revision_write)(void *ctx, uint64_t revision);
} pm_vault_ops_t;

typedef struct {
    pm_vault_ops_t ops;
    pm_lockout_t lockout;
    bool unlocked;
    uint8_t vault_key[PM_KEY_LEN];
} pm_vault_t;

typedef struct {
    char name[PM_NAME_MAX_LEN + 1];
    size_t name_len;
} pm_entry_t;

/* Resolved physical name-key record reference. key_len is the trimmed name
 * length (NVS key bytes); key is NUL-terminated. */
typedef struct {
    char key[PM_NVS_KEY_SIZE];
    uint8_t key_len;
} pm_vault_ref_t;

pm_status_t pm_vault_init(pm_vault_t *vault, const pm_vault_ops_t *ops);
void pm_vault_lock(pm_vault_t *vault);
bool pm_vault_is_unlocked(const pm_vault_t *vault);

/* Monotonic vault revision. With no revision callback configured this reports
 * 0 (legacy). Legacy initialized vaults without control state read as 0; the
 * next successful mutation reserves revision 1. Never wraps: a mutation at
 * UINT64_MAX fails without changing the vault. */
pm_status_t pm_vault_get_revision(pm_vault_t *vault, uint64_t *revision_out);

/* Control-state blob codec (16-byte layout documented above). */
void pm_vault_control_encode(const pm_vault_control_t *control,
                             uint8_t out[PM_CONTROL_BLOB_LEN]);
pm_status_t pm_vault_control_decode(const uint8_t *blob, size_t len,
                                    pm_vault_control_t *out);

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

/* Administrative authentication for one command. Uses the same PBKDF2,
 * metadata and lockout state as unlock but never changes vault->unlocked or
 * vault->vault_key. On success writes the derived vault key to key_out.
 * Returns PM_ERR_LOCKED without PBKDF2 while locked, PM_ERR_AUTH after a
 * failed attempt (recording the shared lockout failure). */
pm_status_t pm_vault_admin_authenticate(pm_vault_t *vault,
                                        const char *local_password, size_t local_len,
                                        uint8_t key_out[PM_KEY_LEN]);

uint32_t pm_vault_lockout_remaining_s(pm_vault_t *vault);

/* Record existence and plaintext name/list metadata do not require an unlocked
 * vault. Names are trimmed and resolved canonically (ASCII case-insensitive).
 * Integrity failures (a structurally valid v3 blob stored under a key that is
 * not its trimmed stored name, or two distinct keys with the same canonical
 * name) fail closed with PM_ERR_CORRUPT. */
pm_status_t pm_vault_exists(pm_vault_t *vault,
                            const char *name, size_t name_len,
                            bool *exists);

/* List plaintext names without unlocking; passwords are never decrypted.
 * Entries are sorted by canonical ASCII-case-insensitive name and carry the
 * preserved trimmed display name. Integrity failures return PM_ERR_CORRUPT
 * and clear the output buffer. */
pm_status_t pm_vault_list(pm_vault_t *vault, pm_entry_t *entries,
                          size_t max_entries, size_t *count_out);

/* Count valid records (same integrity and ordering scan as pm_vault_list). */
pm_status_t pm_vault_count(pm_vault_t *vault, size_t *count_out);

/* All operations below require an unlocked vault. */
pm_status_t pm_vault_add(pm_vault_t *vault,
                         const char *name, size_t name_len,
                         const char *password, size_t password_len);

/* Decrypt only the password for one record selected by canonical name.
 * Output buffer is zeroed on error; password_out requires cap >= len + 1. */
pm_status_t pm_vault_decrypt(pm_vault_t *vault,
                             const char *name, size_t name_len,
                             char *password_out, size_t password_cap,
                             size_t *password_len_out);

pm_status_t pm_vault_delete(pm_vault_t *vault,
                            const char *name, size_t name_len);

/* Name-keyed management primitives used by the BLE admin core. The caller
 * supplies the derived vault key (from pm_vault_admin_authenticate) and has
 * already enforced frame/auth status precedence. All names are trimmed and
 * validated again here; passwords are plaintext inputs that are never
 * returned or logged. Mutations fail closed with PM_ERR_CORRUPT before any
 * lookup/write/erase when the name-keyed storage has ambiguous canonical
 * names or malformed v3 name/key bindings. */
pm_status_t pm_vault_manage_lookup(pm_vault_t *vault,
                                   const char *name, size_t name_len,
                                   pm_vault_ref_t *out_ref);
pm_status_t pm_vault_manage_add(pm_vault_t *vault,
                                const uint8_t vault_key[PM_KEY_LEN],
                                const char *name, size_t name_len,
                                const char *password, size_t password_len);
/* new_name NULL/0 keeps the name; new_password NULL/0 keeps the password.
 * Rename writes and verifies the new key before erasing the old one. */
pm_status_t pm_vault_manage_update(pm_vault_t *vault,
                                   const uint8_t vault_key[PM_KEY_LEN],
                                   const pm_vault_ref_t *target,
                                   const char *new_name, size_t new_name_len,
                                   const char *new_password, size_t new_password_len);
pm_status_t pm_vault_manage_delete(pm_vault_t *vault,
                                   const pm_vault_ref_t *target);

/* Read-only raw vault backup helpers. These only read and structurally
 * validate existing NVS blobs; they never decrypt, derive keys, unlock or
 * change lockout state. Provided output buffers (non-NULL) are wiped on
 * failure. Records are enumerated from name-keyed NVS v3 blobs whose stored
 * trimmed name equals the NVS key; legacy rNN/v2 blobs are ignored, while
 * ambiguous canonical names or malformed v3 key/name bindings fail closed
 * with PM_ERR_CORRUPT. All record helpers require structurally valid
 * initialized vault metadata. */
pm_status_t pm_vault_read_raw_meta(pm_vault_t *vault,
                                   uint8_t *out, size_t out_cap, size_t *out_len);
pm_status_t pm_vault_read_raw_record(pm_vault_t *vault,
                                     const char *name, size_t name_len,
                                     uint8_t *out, size_t out_cap, size_t *out_len);

/* Virtual sorted name-list blob: concatenation of [name_len u8][name bytes]
 * entries for every valid record, sorted by canonical ASCII-case-insensitive
 * name, without a count or ID prefix. Empty (length 0, *out_data=NULL) when no
 * records exist. Never persisted; requires valid initialized metadata and
 * fails closed on integrity errors.
 *
 * pm_vault_snapshot_name_list builds one owned snapshot with exactly one
 * metadata validation and one NVS enumeration/sort; the caller owns *out_data
 * (non-NULL only when *out_len > 0) and must wipe/free it. The len/read
 * compatibility helpers call the same single-snapshot builder. */
pm_status_t pm_vault_snapshot_name_list(pm_vault_t *vault,
                                        uint8_t **out_data, size_t *out_len);
pm_status_t pm_vault_name_list_len(pm_vault_t *vault, size_t *out_len);
pm_status_t pm_vault_read_name_list(pm_vault_t *vault,
                                    uint8_t *out, size_t out_cap, size_t *out_len);
#ifdef __cplusplus
}
#endif
