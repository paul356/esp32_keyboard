/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure C FIDO U2F / CTAP1 engine (host-testable).
 *
 * The engine is a two-phase session state machine so firmware can wait for
 * physical user presence asynchronously without blocking the main loop:
 *
 *   fido_u2f_start() -> RESPONSE (VERSION / check-only / policy / error)
 *                    -> PRESENCE (valid REGISTER/AUTHENTICATE; no signing yet)
 *   fido_u2f_confirm(session, FIDO_U2F_UP_CONFIRMED) -> response ready
 *   fido_u2f_confirm(session, <cancel/timeout/error>) -> 0x6985 response
 *   fido_u2f_session_zeroize() on transport cancel/reset -> no response
 *
 * The request `application` parameter (32 bytes) is the U2F application
 * parameter, i.e. appIdHash = SHA-256(application identity) computed by the
 * host. For OpenSSH's default U2F credential the identity is "ssh:" and the
 * appIdHash is SHA-256("ssh:"); the engine uses the 32-byte APDU field
 * directly as appIdHash for key-handle AAD, signatures and the UI prompt.
 */

#pragma once

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FIDO_U2F_ACTION_NONE = 0,
    FIDO_U2F_ACTION_REGISTER,
    FIDO_U2F_ACTION_LOGIN,
} fido_u2f_action_t;

typedef enum {
    FIDO_U2F_UP_CONFIRMED = 0,
    FIDO_U2F_UP_CANCELLED,
    FIDO_U2F_UP_TIMED_OUT,
    FIDO_U2F_UP_DECLINED,
    FIDO_U2F_UP_ERROR,
} fido_u2f_up_result_t;

typedef enum {
    FIDO_U2F_START_RESPONSE = 0,
    FIDO_U2F_START_NEED_PRESENCE,
    FIDO_U2F_START_ERROR,
} fido_u2f_start_result_t;

typedef struct {
    const uint8_t *master_key; /* 32 bytes */
    const uint8_t *att_key_blob; /* 64 bytes: wrapped attestation key */
    const uint8_t *att_cert; /* DER <= FIDO_ATT_CERT_MAX */
    uint16_t att_cert_len;
    bool enabled;
    bool storage_ok;
    fido_rng_t rng;
    /* Persist/allocate the next signature counter value. Called only after a
     * confirmed AUTHENTICATE; must persist the exclusive bound before returning
     * a value. */
    int (*counter_next)(void *ctx, uint32_t *value);
    void *counter_ctx;
} fido_u2f_ctx_t;

typedef struct {
    uint8_t state;
    fido_u2f_action_t action;
    const fido_u2f_ctx_t *ctx;
    uint8_t challenge[FIDO_CHALLENGE_SIZE];
    uint8_t app_id_hash[FIDO_APP_HASH_SIZE];
    uint8_t key_handle[FIDO_KEY_HANDLE_SIZE];
    bool has_key_handle;
    uint8_t response[FIDO_U2F_MAX_RESPONSE];
    uint16_t response_len;
} fido_u2f_session_t;

/* SHA-256("ssh:"): OpenSSH's default U2F application parameter. */
int fido_u2f_openssh_app_hash(uint8_t out[FIDO_APP_HASH_SIZE]);

fido_u2f_start_result_t fido_u2f_start(fido_u2f_session_t *session,
                                       const fido_u2f_ctx_t *ctx,
                                       const uint8_t *apdu, size_t apdu_len);

/* Complete a pending presence request. Returns FIDO_OK when a response is
 * ready (also for cancel/timeout/prompt-error, which produce SW 0x6985 with
 * no data). */
int fido_u2f_confirm(fido_u2f_session_t *session, fido_u2f_up_result_t up);

bool fido_u2f_session_needs_presence(const fido_u2f_session_t *session);
bool fido_u2f_session_response_ready(const fido_u2f_session_t *session);
fido_u2f_action_t fido_u2f_session_action(const fido_u2f_session_t *session);
const uint8_t *fido_u2f_session_app_hash(const fido_u2f_session_t *session);
const uint8_t *fido_u2f_session_response(const fido_u2f_session_t *session,
                                         uint16_t *len);

/* Zeroize all session request/response/state buffers. No response is emitted. */
void fido_u2f_session_zeroize(fido_u2f_session_t *session);

#ifdef __cplusplus
}
#endif
