/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Firmware password manager facade: ESP-IDF adapter wiring mbedTLS,
 * NVS, esp_fill_random and esp_timer into the pure vault core.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "password_vault.h"
#include "password_backup.h"
#include "password_admin.h"
#include "password_restore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Called with a NUL-terminated printable password to type to the active
 * HID report target. Runs on the dedicated output worker task and returns
 * true only when the full string was sent successfully. */
typedef bool (*password_manager_output_fn)(const char *password, void *ctx);

/* Synchronous readiness probe for the currently selected report target. */
typedef bool (*password_manager_output_ready_fn)(void *ctx);

void password_manager_init(void);
void password_manager_set_output_callback(password_manager_output_fn fn, void *ctx);
void password_manager_set_output_ready_callback(password_manager_output_ready_fn fn, void *ctx);
bool password_manager_has_output_callback(void);

pm_status_t password_manager_vault_probe(bool *initialized);
pm_status_t password_manager_setup_local(const char *local_password, size_t local_len);
pm_status_t password_manager_unlock(const char *local_password, size_t local_len);
void password_manager_lock(void);
bool password_manager_is_unlocked(void);
uint32_t password_manager_lockout_remaining_s(void);

/* All record APIs are keyed by canonical plaintext name; no numeric IDs. */
pm_status_t password_manager_exists(const char *name, size_t name_len, bool *exists);
pm_status_t password_manager_add(const char *name, size_t name_len,
                                 const char *password, size_t password_len);
/* Plaintext metadata access; does not require an unlocked vault. */
pm_status_t password_manager_list(pm_entry_t *entries, size_t max_entries, size_t *count_out);
pm_status_t password_manager_count(size_t *count_out);
/* Password decryption and deletion require an unlocked vault. */
pm_status_t password_manager_get_password(const char *name, size_t name_len,
                                          char *out, size_t out_cap, size_t *out_len);
pm_status_t password_manager_delete(const char *name, size_t name_len);

/* Read-only encrypted vault backup: raw/virtual NVS blobs only, no unlock/decrypt. */
pm_status_t password_manager_backup_select(pm_backup_session_t *session,
                                           uint8_t kind, uint16_t offset,
                                           const char *name, size_t name_len);
pm_status_t password_manager_backup_read_chunk(const pm_backup_session_t *session,
                                               size_t max_chunk,
                                               uint8_t *out, size_t out_cap,
                                               size_t *out_len);

/* Authenticated vault management for BLE 0xE104/0xE105. Executes one complete
 * command frame synchronously, stores the newest 8-byte result for E105 and
 * copies it to result. Concurrent admin commands are rejected with BUSY; all
 * facade vault operations are serialized so LCD menus and BLE admin commands
 * cannot interleave. Admin auth shares the LCD PBKDF2/lockout state and never
 * leaves a previously locked vault unlocked. */
void password_manager_admin_command(const uint8_t *frame, size_t frame_len,
                                    uint8_t result[PM_ADMIN_RESULT_LEN]);
/* Copy the latest 8-byte admin result (all zero before the first command). */
void password_manager_admin_result(uint8_t result[PM_ADMIN_RESULT_LEN]);

/* Encrypted vault restore protocol for 0xE104 opcodes 5..9 / 0xE105 result.
 * Uses the same shared admin busy flag and vault/LCD serialization as
 * management commands; the latest 8-byte restore result is also stored in
 * the admin result slot read through 0xE105. */
void password_manager_restore_command(const uint8_t *frame, size_t frame_len,
                                      uint8_t result[PM_RESTORE_RESULT_LEN]);
/* Clear active restore staging and inactive/stale staging data (BLE
 * disconnect, service/init reset, boot cleanup). */
void password_manager_restore_reset(void);
/* Erase both vault namespaces and the control blob (factory reset/clear),
 * leaving the vault locked and the shared lockout reset. On partial failure the
 * persisted control state is re-read and the in-RAM vault remains locked. */
pm_status_t password_manager_factory_reset(void);
/* Register a callback (e.g. BLE backup-session cache invalidation) invoked
 * outside the vault state mutex after a factory-reset attempt or successful
 * restore commit. Pass NULL to unregister. */
void password_manager_set_backup_reset_hook(void (*fn)(void));

/* Generate a strong random password using only the character sets enabled in
 * enabled_mask (PM_CHARSET_*); every enabled set appears at least once. */
bool password_manager_generate_password(char *out, size_t out_size, size_t length,
                                        uint8_t enabled_mask);

/* Validate and queue a decrypted password for typing on the dedicated output
 * worker. Returns PM_OK once accepted (UI should then show "Typing..."), or
 * PM_ERR_OUTPUT immediately if the target is not ready / callbacks are absent,
 * PM_ERR_BUSY if another output job is active, or a validation error. */
pm_status_t password_manager_type_password_async(const char *password, size_t password_len);

/* Query the async output worker state and last result. result_out is PM_OK on
 * success and PM_ERR_OUTPUT on worker/target failure (meaningful when state is
 * SUCCESS or FAILED). */
pm_output_state_t password_manager_output_state(pm_status_t *result_out);
bool password_manager_output_is_typing(void);

#ifdef __cplusplus
}
#endif
