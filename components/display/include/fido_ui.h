/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * FIDO/U2F security-key LCD menu and confirmation prompt interface.
 *
 * The FIDO/U2F/CTAP backend lives outside the display component. This header
 * is the complete contract between that backend and the UI shell:
 *
 *  - Register a static backend ops table with fido_ui_register_backend()
 *    before keyboard_gui_init()/menu_state_init(). The PIN Settings menu item
 *    is created only when the registered backend reports CTAP2 + clientPIN
 *    support, so late registration is intentionally not supported. Passing
 *    NULL (or never registering) leaves the UI in the explicit Unsupported /
 *    Backend: Unavailable state.
 *  - get_status() may be called from a non-GUI task and must be thread-safe,
 *    non-blocking, and must not include private keys, wrapped key handles,
 *    attestation material, or PIN data in fido_ui_status_t.
 *  - set_enabled() and reset_credentials() are called only from the GUI task.
 *  - Prompt requests may be issued from any task. The UI routes them through
 *    the GUI event loop, captures local input while modal, and invokes the
 *    callback exactly once from the GUI context unless fido_ui_prompt_request()
 *    itself returns an error (in which case no prompt is shown and no callback
 *    is invoked).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "input_events.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FIDO_UI_APP_HASH_SIZE 32u
#define FIDO_UI_APP_HASH_DISPLAY_BYTES 8u
#define FIDO_UI_APP_LINE_MAX_LEN (4u + 2u * FIDO_UI_APP_HASH_DISPLAY_BYTES + 1u)
#define FIDO_UI_PROMPT_TIMEOUT_MS 30000u
#define FIDO_UI_RESET_CONFIRM_TIMEOUT_MS 10000u
#define FIDO_UI_PROMPT_FEEDBACK_MS 1200u

/**
 * @brief Non-secret security-key status exposed to the LCD UI.
 *
 * Deliberately contains no private key, key-handle, attestation, or PIN
 * material.
 */
typedef struct {
    bool available;             /* set by fido_ui_get_status() on success */
    bool enabled;               /* logical FIDO policy toggle */
    bool initializing;          /* worker still initializing/resetting */
    bool storage_ok;            /* false => Storage error, fail closed */
    bool ctap2_supported;       /* backend implements CTAP2 */
    bool ctap2_enabled;         /* CTAP2 active in the current mode */
    bool pin_supported;         /* CTAP2 clientPIN capability */
    bool pin_set;               /* clientPIN verifier configured */
    bool pin_locked;            /* clientPIN retry lockout active */
    bool keys_non_resident;     /* Phase 1 non-resident handles */
    uint32_t resident_key_count;/* valid when !keys_non_resident */
    uint32_t signature_counter; /* global monotonic signature counter */
} fido_ui_status_t;

/**
 * @brief Backend operations supplied by the FIDO implementation.
 *
 * The table is copied at registration; callers may keep it static or on
 * permanent storage. All function pointers are required.
 */
typedef struct {
    esp_err_t (*get_status)(fido_ui_status_t *status);
    esp_err_t (*set_enabled)(bool enabled);
    esp_err_t (*reset_credentials)(void);
} fido_ui_backend_ops_t;

/**
 * @brief Register (or clear) the FIDO backend.
 *
 * Call before keyboard_gui_init()/menu_state_init() so PIN Settings presence
 * reflects backend capability. Passing NULL clears the backend and restores
 * the Unsupported state.
 */
esp_err_t fido_ui_register_backend(const fido_ui_backend_ops_t *ops);

/** @brief True when a backend ops table is currently registered. */
bool fido_ui_backend_registered(void);

/**
 * @brief Read a fresh non-secret status snapshot.
 * @return ESP_OK and status->available=true on success; ESP_ERR_INVALID_ARG
 *         for NULL output; ESP_ERR_INVALID_STATE with no backend; otherwise
 *         the backend error.
 */
esp_err_t fido_ui_get_status(fido_ui_status_t *status);

/**
 * @brief True only when the registered backend supports CTAP2 + clientPIN.
 * Used at menu-tree setup time to gate the PIN Settings child.
 */
bool fido_ui_pin_settings_available(void);

/**
 * @brief Apply the logical enable/disable policy through the backend.
 *
 * Never calls a backend when none is registered. The caller is responsible
 * for refreshing status and rendering the result.
 */
esp_err_t fido_ui_set_enabled(bool enabled);

/**
 * @brief Reset credentials through the backend (destructive).
 *
 * The Reset Credentials screen calls this only after explicit Enter
 * confirmation. Never calls a backend when none is registered.
 */
esp_err_t fido_ui_reset_credentials(void);

typedef enum {
    FIDO_UI_ACTION_REGISTER = 0,
    FIDO_UI_ACTION_LOGIN,
    FIDO_UI_ACTION_CTAP2_REGISTER,
    FIDO_UI_ACTION_CTAP2_LOGIN,
    FIDO_UI_ACTION_CTAP2_RESET,
} fido_ui_action_t;

typedef enum {
    FIDO_UI_PROMPT_CONFIRMED = 0,
    FIDO_UI_PROMPT_CANCELLED,
    FIDO_UI_PROMPT_TIMED_OUT,
    FIDO_UI_PROMPT_BUSY,
    FIDO_UI_PROMPT_ERROR,
} fido_ui_prompt_result_t;

typedef void (*fido_ui_prompt_cb_t)(fido_ui_action_t action,
                                    fido_ui_prompt_result_t result,
                                    void *ctx);

/**
 * @brief Request a modal local confirmation prompt (user presence).
 *
 * Safe to call from any task. On ESP_OK the request is queued and @p callback
 * is invoked exactly once from the GUI context with the final result
 * (confirmed/cancelled/timed out/busy/error). Returns ESP_ERR_INVALID_ARG for
 * bad arguments, ESP_ERR_INVALID_STATE when the backend is absent/disabled or
 * another prompt is pending/active, or the drv_loop post error. On any error
 * return no prompt is shown and the callback is not invoked.
 */
esp_err_t fido_ui_prompt_request(fido_ui_action_t action,
                                 const uint8_t app_hash[FIDO_UI_APP_HASH_SIZE],
                                 fido_ui_prompt_cb_t callback,
                                 void *ctx);

/** @brief True while the modal prompt is visible and awaiting input. */
bool fido_ui_prompt_is_active(void);

/**
 * @brief Cancel a pending or active prompt from any task.
 *
 * Thread-safe and non-blocking. When a prompt is pending or active, schedules
 * cancellation on the GUI loop; the prompt callback is invoked exactly once
 * with FIDO_UI_PROMPT_CANCELLED from the GUI context, the modal overlay is
 * dismissed and input capture/menu timeout are restored. Returns ESP_OK when
 * cancellation was scheduled, ESP_ERR_INVALID_STATE when no prompt is
 * pending/active. Host CANCEL/reset/suspend paths use this to avoid leaving a
 * stuck modal prompt.
 */
esp_err_t fido_ui_prompt_cancel(void);

/**
 * @brief Route a local input event to the active prompt.
 *
 * Enter confirms; Esc/Backspace cancels; encoder/arrows/other keys are
 * ignored. Returns true when the prompt consumed the event. Must be called
 * before menu navigation.
 */
bool fido_ui_prompt_handle_input(input_event_e event, char ch);

/**
 * @brief Report the backend outcome after a confirmed prompt.
 *
 * Updates the brief result feedback to Success/Failed. Safe to call from any
 * task; the next fido_ui_poll() (or the end of the prompt callback) applies
 * it in the GUI.
 */
void fido_ui_prompt_report_outcome(bool success);

/**
 * @brief Drive prompt/reset-confirmation timeouts and feedback expiry.
 *
 * Called from keyboard_gui_update() and deterministic in host tests.
 */
void fido_ui_poll(void);

/**
 * @brief Format the first 8 bytes of a 32-byte app hash as "App " + 16
 * lowercase hex characters. Never renders more than 8 bytes.
 */
void fido_ui_format_app_identity(
    const uint8_t app_hash[FIDO_UI_APP_HASH_SIZE],
    char out[FIDO_UI_APP_LINE_MAX_LEN]);

#ifdef __cplusplus
}
#endif
