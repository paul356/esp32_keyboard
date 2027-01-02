/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal pure-C CTAP2 authenticator engine (host-testable).
 *
 * Supported commands: authenticatorGetInfo (0x04),
 * authenticatorMakeCredential (0x01), authenticatorGetAssertion (0x02),
 * authenticatorReset (0x07), and minimal authenticatorClientPIN (0x06)
 * subcommand getKeyAgreement (0x02) for PIN/UV auth protocol v1 key
 * agreement (required by hmac-secret; no PIN/UV/token/lockout state).
 * Non-resident credentials only (ES256 -7 and EdDSA/Ed25519 -8),
 * attestation format "none", spec-compliant hmac-secret extension.
 * No PIN/UV authentication or PIN token, resident keys, credential
 * management, biometrics, largeBlobs, config, BLE FIDO or attestation
 * chains.
 *
 * Session lifecycle mirrors the U2F engine:
 *   start() -> RESPONSE (getInfo / error / immediate failure)
 *           -> PENDING  (needs physical UP via core prompt)
 *   confirm(up) -> response ready (and for getAssertion consumes the
 *                  global counter only after UP confirmation).
 * Reset action is confirmed by the service core: on confirmation the core
 * erases the fido namespace and re-initializes the store, then calls
 * confirm(CONFIRMED) to build the success response; on failure it calls
 * fido_ctap2_set_status(session, error).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fido_common.h"
#include "fido_ctap2_cbor.h"
#include "fido_ctap2_crypto.h"
#include "fido_ctap2_cred.h"

#ifdef __cplusplus
extern "C" {
#endif

/* CTAP2 commands. */
#define FIDO_CTAP2_CMD_MAKE_CREDENTIAL 0x01u
#define FIDO_CTAP2_CMD_GET_ASSERTION 0x02u
#define FIDO_CTAP2_CMD_GET_NEXT_ASSERTION 0x03u
#define FIDO_CTAP2_CMD_GET_INFO 0x04u
#define FIDO_CTAP2_CMD_CLIENT_PIN 0x06u
#define FIDO_CTAP2_CMD_RESET 0x07u
#define FIDO_CTAP2_CMD_GET_NEXT_ASSERTION_LEGACY 0x08u
#define FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT 0x02u
#define FIDO_CTAP2_CMD_BIO_ENROLLMENT 0x09u
#define FIDO_CTAP2_CMD_CREDENTIAL_MGMT 0x0Au
#define FIDO_CTAP2_CMD_SELECTION 0x0Bu
#define FIDO_CTAP2_CMD_LARGE_BLOBS 0x0Cu
#define FIDO_CTAP2_CMD_CONFIG 0x0Du

/* CTAP2 status codes (CTAP 2.x section 6.3 / 8.x). */
#define FIDO_CTAP2_OK 0x00u
#define FIDO_CTAP2_ERR_INVALID_COMMAND 0x01u
#define FIDO_CTAP2_ERR_INVALID_PARAMETER 0x02u
#define FIDO_CTAP2_ERR_INVALID_LENGTH 0x03u
#define FIDO_CTAP2_ERR_INVALID_SEQ 0x04u
#define FIDO_CTAP2_ERR_TIMEOUT 0x05u
#define FIDO_CTAP2_ERR_CHANNEL_BUSY 0x06u
#define FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE 0x11u
#define FIDO_CTAP2_ERR_INVALID_CBOR 0x12u
#define FIDO_CTAP2_ERR_MISSING_PARAMETER 0x14u
#define FIDO_CTAP2_ERR_LIMIT_EXCEEDED 0x15u
#define FIDO_CTAP2_ERR_UNSUPPORTED_EXTENSION 0x16u
#define FIDO_CTAP2_ERR_CREDENTIAL_EXCLUDED 0x19u
#define FIDO_CTAP2_ERR_PROCESSING 0x21u
#define FIDO_CTAP2_ERR_INVALID_CREDENTIAL 0x22u
#define FIDO_CTAP2_ERR_UNSUPPORTED_ALGORITHM 0x26u
#define FIDO_CTAP2_ERR_OPERATION_DENIED 0x27u
#define FIDO_CTAP2_ERR_UNSUPPORTED_OPTION 0x2Bu
#define FIDO_CTAP2_ERR_INVALID_OPTION 0x2Cu
#define FIDO_CTAP2_ERR_KEEPALIVE_CANCEL 0x2Du
#define FIDO_CTAP2_ERR_NO_CREDENTIALS 0x2Eu
#define FIDO_CTAP2_ERR_USER_ACTION_TIMEOUT 0x2Fu
#define FIDO_CTAP2_ERR_NOT_ALLOWED 0x30u
#define FIDO_CTAP2_ERR_PIN_INVALID 0x31u
#define FIDO_CTAP2_ERR_PIN_BLOCKED 0x32u
#define FIDO_CTAP2_ERR_PIN_AUTH_INVALID 0x33u
#define FIDO_CTAP2_ERR_PIN_AUTH_BLOCKED 0x34u
#define FIDO_CTAP2_ERR_PIN_NOT_SET 0x35u
#define FIDO_CTAP2_ERR_PIN_REQUIRED 0x36u
#define FIDO_CTAP2_ERR_REQUEST_TOO_LARGE 0x39u
#define FIDO_CTAP2_ERR_INVALID_SUBCOMMAND 0x3Eu
#define FIDO_CTAP2_ERR_OTHER 0x7Fu

#define FIDO_CTAP2_MAX_REQUEST FIDO_CBOR_MAX_BYTES
#define FIDO_CTAP2_MAX_RESPONSE 2048u
#define FIDO_CTAP2_MAX_CREDENTIAL_COUNT 8u
#define FIDO_CTAP2_MAX_CREDENTIAL_ID_LENGTH FIDO_CTAP2_CRED_ID_SIZE
#define FIDO_CTAP2_MAX_RP_ID_LENGTH 253u
#define FIDO_CTAP2_MAX_USER_ID_LENGTH 64u

/* Stable public AAGUID (ASCII "ESP32S3-FIDO2001"), not secret. */
#define FIDO_CTAP2_AAGUID_BYTES                                              \
    0x45, 0x53, 0x50, 0x33, 0x32, 0x53, 0x33, 0x2D, 0x46, 0x49, 0x44, 0x4F,   \
        0x32, 0x30, 0x30, 0x31

typedef enum {
    FIDO_CTAP2_START_RESPONSE = 0,
    FIDO_CTAP2_START_NEED_PRESENCE,
    FIDO_CTAP2_START_ERROR,
} fido_ctap2_start_result_t;

typedef enum {
    FIDO_CTAP2_ACTION_NONE = 0,
    FIDO_CTAP2_ACTION_MAKE_CREDENTIAL,
    FIDO_CTAP2_ACTION_GET_ASSERTION,
    FIDO_CTAP2_ACTION_RESET,
} fido_ctap2_action_t;

typedef enum {
    FIDO_CTAP2_UP_CONFIRMED = 0,
    FIDO_CTAP2_UP_CANCELLED,
    FIDO_CTAP2_UP_TIMED_OUT,
    FIDO_CTAP2_UP_DECLINED,
    FIDO_CTAP2_UP_ERROR,
} fido_ctap2_up_result_t;

typedef struct {
    const uint8_t *master_key; /* 32 bytes */
    bool enabled;              /* FIDO logical enable policy */
    bool storage_ok;           /* store initialized and valid */
    fido_rng_t rng;
    /* Worker-owned per-boot key agreement keypair; required by
     * authenticatorClientPIN getKeyAgreement and hmac-secret. */
    fido_ctap2_key_agreement_t *key_agreement;
    int (*counter_next)(void *ctx, uint32_t *value);
    void *counter_ctx;
} fido_ctap2_ctx_t;

typedef struct {
    uint8_t state;
    fido_ctap2_action_t action;
    const fido_ctap2_ctx_t *ctx;

    uint8_t response[FIDO_CTAP2_MAX_RESPONSE];
    uint16_t response_len;

    uint8_t client_data_hash[32];
    uint8_t rp_id_hash[32];
    int64_t alg;
    bool hmac_requested;
    bool excluded;

    uint8_t cred_id[FIDO_CTAP2_CRED_ID_SIZE];
    bool has_cred;
    fido_ctap2_cred_t cred;

    bool has_hmac;
    uint8_t hmac_shared_secret[32];
    uint8_t hmac_salts[64];
    uint8_t hmac_salt_len;
} fido_ctap2_session_t;

fido_ctap2_start_result_t fido_ctap2_start(fido_ctap2_session_t *session,
                                           const fido_ctap2_ctx_t *ctx,
                                           const uint8_t *req, size_t req_len);

int fido_ctap2_confirm(fido_ctap2_session_t *session,
                       fido_ctap2_up_result_t up);

/* Build a status-only error response (used by the service core if the
 * store reset for authenticatorReset fails). */
void fido_ctap2_set_status(fido_ctap2_session_t *session, uint8_t status);

bool fido_ctap2_response_ready(const fido_ctap2_session_t *session);
const uint8_t *fido_ctap2_session_response(const fido_ctap2_session_t *session,
                                           uint16_t *len);
fido_ctap2_action_t fido_ctap2_session_action(
    const fido_ctap2_session_t *session);
const uint8_t *fido_ctap2_session_rp_hash(
    const fido_ctap2_session_t *session);

/* Zeroize every request/response/key/hmac buffer in the session. The
 * persistent per-boot key agreement store is owned by the caller and is
 * zeroized only on authenticatorReset. */
void fido_ctap2_session_zeroize(fido_ctap2_session_t *session);

#ifdef __cplusplus
}
#endif
