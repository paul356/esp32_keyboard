/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure-C orchestration core for the Phase 1 U2F/CTAP1 firmware service.
 *
 * The ESP-IDF glue (`fido_service.c`) only supplies thin OS/NVS/UI/transport
 * callbacks and a FreeRTOS worker task; every decision (store init/reset/
 * enable, deferred request handling, prompt wait/keepalive/cancel, epoch
 * checks, counter access, post-confirm outcome reporting and status snapshot)
 * lives here so it can be exercised deterministically by host tests.
 *
 * Threading contract for the firmware:
 *  - `fido_service_core_worker_*` functions run only on the U2F worker task
 *    (large stack, owns `store` and all worker buffers).
 *  - `fido_service_core_handle_ctaphid()` runs on the main-loop task and only
 *    copies a bounded request into the mailbox; it never blocks or touches
 *    crypto/NVS.
 *  - `fido_service_core_request_reset()`/`request_enable()` may be called
 *    from another task; they only update atomic job fields, call the
 *    platform cancel/wake seams and return immediately. Callers serialize
 *    control jobs (the firmware glue uses one mutex + completion semaphore).
 *  - `fido_service_core_get_status()` is wait-free and returns only
 *    non-secret snapshot fields.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fido_common.h"
#include "fido_ctap2.h"
#include "fido_ctaphid.h"
#include "fido_store.h"
#include "fido_u2f.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FIDO_SERVICE_WORKER_STACK_SIZE 12288u
#define FIDO_SERVICE_WORKER_PRIORITY 5u
#define FIDO_SERVICE_KEEPALIVE_INTERVAL_US 100000u
#define FIDO_SERVICE_POLL_SLICE_MS 10u
#define FIDO_SERVICE_CANCEL_WAIT_SLICES 50u
#define FIDO_SERVICE_MAX_REQUEST FIDO_CTAP2_MAX_REQUEST
#define FIDO_SERVICE_MAX_RESPONSE FIDO_CTAP2_MAX_RESPONSE

typedef enum {
    FIDO_SERVICE_PROMPT_CONFIRMED = 0,
    FIDO_SERVICE_PROMPT_CANCELLED,
    FIDO_SERVICE_PROMPT_TIMED_OUT,
    FIDO_SERVICE_PROMPT_BUSY,
    FIDO_SERVICE_PROMPT_ERROR,
} fido_service_prompt_result_t;

typedef enum {
    FIDO_SERVICE_ACTION_REGISTER = 0,
    FIDO_SERVICE_ACTION_LOGIN,
    FIDO_SERVICE_ACTION_CTAP2_REGISTER,
    FIDO_SERVICE_ACTION_CTAP2_LOGIN,
    FIDO_SERVICE_ACTION_CTAP2_RESET,
} fido_service_action_t;

typedef enum {
    FIDO_SERVICE_UNINITIALIZED = 0,
    FIDO_SERVICE_INITIALIZING,
    FIDO_SERVICE_READY,
    FIDO_SERVICE_STORAGE_ERROR,
    FIDO_SERVICE_RESETTING,
} fido_service_lifecycle_t;

typedef struct {
    bool enabled;
    bool storage_ok;
    uint32_t signature_counter;
    fido_service_lifecycle_t lifecycle;
} fido_service_status_t;

typedef void (*fido_service_prompt_done_fn)(
    void *ctx, uint32_t token, fido_service_prompt_result_t result);

typedef struct {
    void *ctx;
    uint64_t (*now_us)(void *ctx);
    bool (*deferred_cancelled)(void *ctx);
    bool (*deferred_respond)(void *ctx, uint32_t cid, int rc,
                             const uint8_t *resp, uint16_t len);
    bool (*send_keepalive)(void *ctx, uint32_t cid, uint8_t status);
    void (*usb_reset)(void *ctx);
    void (*wake_worker)(void *ctx);
    /* Platform prompt_request returns 0 when the prompt was queued and the
     * callback will fire exactly once, non-zero when no prompt/callback will
     * occur. The callback carries the prompt token supplied by the core so
     * stale/duplicate completions can be ignored safely. */
    int (*prompt_request)(void *ctx, uint32_t token,
                          fido_service_action_t action,
                          const uint8_t app_hash[FIDO_APP_HASH_SIZE],
                          fido_service_prompt_done_fn done, void *done_ctx);
    void (*prompt_cancel)(void *ctx);
    void (*report_outcome)(void *ctx, bool success);
    /* Worker-only sleep hook (FreeRTOS notification wait in firmware). */
    void (*wait_for_event)(void *ctx, uint32_t timeout_ms);
    /* Called after a reset/enable job result is published (optional). */
    void (*job_done)(void *ctx);
} fido_service_core_platform_t;

typedef struct fido_service_core fido_service_core_t;

typedef struct {
    fido_service_core_t *core;
    uint32_t epoch;
} fido_service_counter_ctx_t;

struct fido_service_core {
    bool configured;
    fido_store_ops_t ops;
    fido_rng_t rng;
    fido_service_core_platform_t plat;
    fido_store_t store; /* worker-owned; never accessed from other tasks */

    /* Non-secret status snapshot; worker writes, wait-free readers. */
    bool snap_enabled;
    bool snap_storage_ok;
    uint32_t snap_counter;
    int lifecycle; /* fido_service_lifecycle_t, atomic access */

    /* Cross-task generation/job state. */
    uint32_t state_epoch;
    uint32_t reset_request_seq;
    uint32_t reset_pending_seq;
    uint32_t reset_done_seq;
    int reset_result;
    uint32_t enable_request_seq;
    uint32_t enable_pending_seq;
    uint32_t enable_done_seq;
    int enable_result;
    bool enable_value;

    /* Deferred request mailbox (main writes only while !busy, worker reads). */
    bool busy;
    uint32_t req_cid;
    uint16_t req_len;
    uint32_t req_epoch;
    uint8_t req_cmd; /* FIDO_CTAPHID_CMD_MSG or FIDO_CTAPHID_CMD_CBOR */
    uint8_t req[FIDO_SERVICE_MAX_REQUEST];
    uint8_t resp[FIDO_SERVICE_MAX_RESPONSE];
    fido_u2f_session_t session;
    fido_ctap2_session_t ctap2_session;
    /* Worker-owned per-boot CTAP2 hmac-secret/getKeyAgreement keypair;
     * zeroized on reset and never persisted/logged. */
    fido_ctap2_key_agreement_t ctap2_key_agreement;
    fido_service_counter_ctx_t counter_ctx;

    /* Prompt request state (worker starts, callback completes). */
    uint32_t next_prompt_token;
    uint32_t active_prompt_token;
    uint32_t prompt_status; /* 0 pending, (result + 1) once terminal */
};

/* Work flags returned by fido_service_core_worker_run_pending(). */
#define FIDO_SERVICE_WORK_REQUEST 0x01u
#define FIDO_SERVICE_WORK_RESET 0x02u
#define FIDO_SERVICE_WORK_ENABLE 0x04u

/* Configure/reset the core. Does not call store or crypto. */
void fido_service_core_configure(fido_service_core_t *core,
                                 const fido_store_ops_t *ops,
                                 const fido_rng_t *rng,
                                 const fido_service_core_platform_t *plat);

/* Worker-only: run initial store load/validation/first-init and publish
 * lifecycle/snapshot. Heavy X.509/P-256 work stays on the worker stack. */
int fido_service_core_worker_store_init(fido_service_core_t *core);

/* Any task: enqueue reset/enable jobs (non-blocking). Results are published
 * with a request sequence number and `job_done` is called on the worker. */
uint32_t fido_service_core_request_reset(fido_service_core_t *core);
uint32_t fido_service_core_request_enable(fido_service_core_t *core,
                                          bool enabled);

/* Worker-only: execute all pending worker work (reset first, active request,
 * any reset arriving during the request, then enable). Returns work flags. */
unsigned fido_service_core_worker_run_pending(fido_service_core_t *core);

/* Main-loop CTAPHID handler contract. Never blocks on worker/prompt/NVS. */
int fido_service_core_handle_ctaphid(fido_service_core_t *core, uint32_t cid,
                                     uint8_t cmd, const uint8_t *req,
                                     uint16_t req_len, uint8_t *resp,
                                     uint16_t resp_cap, uint16_t *resp_len);

/* Wait-free non-secret status snapshot. */
void fido_service_core_get_status(const fido_service_core_t *core,
                                  fido_service_status_t *status);

/* Job completion queries (atomic reads, safe from any task). */
bool fido_service_core_reset_completed(const fido_service_core_t *core,
                                       uint32_t seq, int *result);
bool fido_service_core_enable_completed(const fido_service_core_t *core,
                                        uint32_t seq, int *result);
uint32_t fido_service_core_epoch(const fido_service_core_t *core);

#ifdef __cplusplus
}
#endif
