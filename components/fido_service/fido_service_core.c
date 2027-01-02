/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure-C orchestration core for the U2F/CTAP1 firmware service. No ESP-IDF,
 * FreeRTOS, NVS or LVGL includes live here; the host test suite drives this
 * file directly with fake platform/store seams.
 */

#include "fido_service_core.h"

#include <string.h>

_Static_assert(FIDO_SERVICE_WORKER_STACK_SIZE >= 12288u,
               "U2F worker stack must retain measured crypto/X.509 margin");
_Static_assert(FIDO_SERVICE_MAX_REQUEST == FIDO_CTAP2_MAX_REQUEST,
               "request bound must match CTAPHID/CTAP2 bound");
_Static_assert(FIDO_SERVICE_MAX_RESPONSE == FIDO_CTAP2_MAX_RESPONSE &&
                   FIDO_SERVICE_MAX_RESPONSE >= 1024u,
               "response buffer must fit U2F and CTAP2 responses");
_Static_assert(FIDO_SERVICE_KEEPALIVE_INTERVAL_US == 100000u,
               "keepalive cadence is part of the CTAPHID contract");

#define CORE_PROMPT_STATUS_PENDING 0u

static bool core_epoch_current(const fido_service_core_t *core, uint32_t epoch)
{
    return __atomic_load_n(&core->state_epoch, __ATOMIC_ACQUIRE) == epoch;
}

static bool core_deferred_cancelled(const fido_service_core_t *core)
{
    return core->plat.deferred_cancelled != NULL &&
           core->plat.deferred_cancelled(core->plat.ctx);
}

static bool core_request_current(const fido_service_core_t *core,
                                 uint32_t epoch)
{
    return core_epoch_current(core, epoch) &&
           !core_deferred_cancelled(core);
}

static void core_publish_initializing(fido_service_core_t *core)
{
    __atomic_store_n(&core->snap_enabled, false, __ATOMIC_RELEASE);
    __atomic_store_n(&core->snap_storage_ok, false, __ATOMIC_RELEASE);
    __atomic_store_n(&core->snap_counter, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&core->lifecycle, (int)FIDO_SERVICE_INITIALIZING,
                     __ATOMIC_RELEASE);
}

static fido_service_lifecycle_t core_store_lifecycle(
    const fido_service_core_t *core, bool init_ok)
{
    if (init_ok && core->store.initialized && core->store.storage_ok) {
        return FIDO_SERVICE_READY;
    }
    return FIDO_SERVICE_STORAGE_ERROR;
}

static void core_publish_store_status(fido_service_core_t *core,
                                      fido_service_lifecycle_t lifecycle)
{
    if ((lifecycle == FIDO_SERVICE_READY ||
         lifecycle == FIDO_SERVICE_STORAGE_ERROR) &&
        __atomic_load_n(&core->reset_pending_seq, __ATOMIC_ACQUIRE) != 0u) {
        lifecycle = FIDO_SERVICE_RESETTING;
    }
    bool enabled = core->store.enabled;
    bool storage_ok = core->store.initialized && core->store.storage_ok;
    uint32_t counter = fido_store_counter_value(&core->store);
    __atomic_store_n(&core->snap_enabled, enabled, __ATOMIC_RELEASE);
    __atomic_store_n(&core->snap_storage_ok, storage_ok, __ATOMIC_RELEASE);
    __atomic_store_n(&core->snap_counter, counter, __ATOMIC_RELEASE);
    __atomic_store_n(&core->lifecycle, (int)lifecycle, __ATOMIC_RELEASE);
}

void fido_service_core_configure(fido_service_core_t *core,
                                 const fido_store_ops_t *ops,
                                 const fido_rng_t *rng,
                                 const fido_service_core_platform_t *plat)
{
    if (core == NULL || ops == NULL || rng == NULL || plat == NULL) {
        return;
    }
    memset(core, 0, sizeof(*core));
    core->ops = *ops;
    core->rng = *rng;
    core->plat = *plat;
    core->configured = true;
    __atomic_store_n(&core->lifecycle, (int)FIDO_SERVICE_UNINITIALIZED,
                     __ATOMIC_RELEASE);
}

int fido_service_core_worker_store_init(fido_service_core_t *core)
{
    if (core == NULL || !core->configured) {
        return FIDO_ERR_STATE;
    }
    core_publish_initializing(core);
    int rc = fido_store_init(&core->store, &core->ops, &core->rng);
    fido_service_lifecycle_t lifecycle =
        core_store_lifecycle(core, rc == FIDO_OK);
    core_publish_store_status(core, lifecycle);
    return rc;
}

uint32_t fido_service_core_request_reset(fido_service_core_t *core)
{
    if (core == NULL || !core->configured) {
        return 0u;
    }
    uint32_t seq = __atomic_add_fetch(&core->reset_request_seq, 1u,
                                      __ATOMIC_ACQ_REL);
    if (seq == 0u) {
        seq = __atomic_add_fetch(&core->reset_request_seq, 1u,
                                 __ATOMIC_ACQ_REL);
    }
    __atomic_store_n(&core->reset_pending_seq, seq, __ATOMIC_RELEASE);
    __atomic_add_fetch(&core->state_epoch, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&core->lifecycle, (int)FIDO_SERVICE_RESETTING,
                     __ATOMIC_RELEASE);

    /* Cancel prompt/transport before the worker executes any reset work; the
     * epoch bump already prevents an in-flight confirm from signing. */
    if (core->plat.prompt_cancel != NULL) {
        core->plat.prompt_cancel(core->plat.ctx);
    }
    if (core->plat.usb_reset != NULL) {
        core->plat.usb_reset(core->plat.ctx);
    }
    if (core->plat.wake_worker != NULL) {
        core->plat.wake_worker(core->plat.ctx);
    }
    return seq;
}

uint32_t fido_service_core_request_enable(fido_service_core_t *core,
                                          bool enabled)
{
    if (core == NULL || !core->configured) {
        return 0u;
    }
    uint32_t seq = __atomic_add_fetch(&core->enable_request_seq, 1u,
                                      __ATOMIC_ACQ_REL);
    if (seq == 0u) {
        seq = __atomic_add_fetch(&core->enable_request_seq, 1u,
                                 __ATOMIC_ACQ_REL);
    }
    __atomic_store_n(&core->enable_value, enabled, __ATOMIC_RELEASE);
    __atomic_store_n(&core->enable_pending_seq, seq, __ATOMIC_RELEASE);
    if (core->plat.wake_worker != NULL) {
        core->plat.wake_worker(core->plat.ctx);
    }
    return seq;
}

static int core_worker_perform_enable(fido_service_core_t *core, bool enabled)
{
    int rc = fido_store_set_enabled(&core->store, enabled);
    fido_service_lifecycle_t lifecycle =
        core_store_lifecycle(core, rc == FIDO_OK);
    core_publish_store_status(core, lifecycle);
    return rc;
}

static int core_worker_perform_reset(fido_service_core_t *core)
{
    int rc = fido_store_reset(&core->store);
    if (rc == FIDO_OK) {
        /* The per-boot key agreement keypair is not persisted; drop it with
         * the old identity so the next getKeyAgreement/hmac-secret use
         * generates a fresh key. */
        fido_ctap2_key_agreement_zeroize(&core->ctap2_key_agreement);
        core_publish_store_status(core, FIDO_SERVICE_INITIALIZING);
        rc = fido_store_init(&core->store, &core->ops, &core->rng);
    }
    fido_service_lifecycle_t lifecycle =
        core_store_lifecycle(core, rc == FIDO_OK);
    core_publish_store_status(core, lifecycle);
    return rc;
}

static int core_counter_next(void *opaque, uint32_t *value)
{
    fido_service_counter_ctx_t *ctx = (fido_service_counter_ctx_t *)opaque;
    if (ctx == NULL || ctx->core == NULL || value == NULL) {
        return FIDO_ERR_STATE;
    }
    fido_service_core_t *core = ctx->core;
    if (!core_epoch_current(core, ctx->epoch)) {
        return FIDO_ERR_STATE;
    }
    if (!core->store.initialized || !core->store.storage_ok) {
        return FIDO_ERR_STATE;
    }
    int rc = fido_store_counter_next(&core->store, value);
    fido_service_lifecycle_t lifecycle =
        core_store_lifecycle(core, rc != FIDO_ERR_STATE);
    core_publish_store_status(core, lifecycle);
    return rc;
}

static void core_prompt_done_trampoline(
    void *ctx, uint32_t token, fido_service_prompt_result_t result)
{
    fido_service_core_t *core = (fido_service_core_t *)ctx;
    if (core == NULL || token == 0u) {
        return;
    }
    if (__atomic_load_n(&core->active_prompt_token, __ATOMIC_ACQUIRE) !=
        token) {
        return;
    }
    uint32_t expected = CORE_PROMPT_STATUS_PENDING;
    uint32_t terminal = (uint32_t)result + 1u;
    if (!__atomic_compare_exchange_n(&core->prompt_status, &expected,
                                     terminal, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        /* Duplicate terminal callback for the same prompt: ignore. */
        return;
    }
    if (core->plat.wake_worker != NULL) {
        core->plat.wake_worker(core->plat.ctx);
    }
}

static fido_u2f_up_result_t core_map_up_result(int result)
{
    switch ((fido_service_prompt_result_t)result) {
    case FIDO_SERVICE_PROMPT_CONFIRMED:
        return FIDO_U2F_UP_CONFIRMED;
    case FIDO_SERVICE_PROMPT_CANCELLED:
        return FIDO_U2F_UP_CANCELLED;
    case FIDO_SERVICE_PROMPT_TIMED_OUT:
        return FIDO_U2F_UP_TIMED_OUT;
    case FIDO_SERVICE_PROMPT_BUSY:
    case FIDO_SERVICE_PROMPT_ERROR:
    default:
        return FIDO_U2F_UP_ERROR;
    }
}

static fido_u2f_up_result_t core_wait_for_user_presence(
    fido_service_core_t *core, uint32_t cid, uint32_t epoch,
    fido_service_action_t core_action,
    const uint8_t app_hash[FIDO_APP_HASH_SIZE])
{
    uint32_t token = core->next_prompt_token + 1u;
    if (token == 0u) {
        token = 1u;
    }
    core->next_prompt_token = token;
    __atomic_store_n(&core->active_prompt_token, token, __ATOMIC_RELEASE);
    __atomic_store_n(&core->prompt_status, CORE_PROMPT_STATUS_PENDING,
                     __ATOMIC_RELEASE);
    if (core->plat.prompt_request == NULL) {
        return FIDO_U2F_UP_ERROR;
    }
    int requested = core->plat.prompt_request(
        core->plat.ctx, token, core_action, app_hash,
        core_prompt_done_trampoline, core);
    if (requested != 0) {
        /* Busy/unavailable prompt: reject without signing, no keepalives. */
        return FIDO_U2F_UP_ERROR;
    }

    bool sent_keepalive = false;
    uint64_t last_keepalive_us = 0u;
    for (;;) {
        if (!core_epoch_current(core, epoch)) {
            /* Credential reset: cancel the prompt request; the reset job
             * serialized behind this request performs the erase/re-init. */
            if (core->plat.prompt_cancel != NULL) {
                core->plat.prompt_cancel(core->plat.ctx);
            }
            return FIDO_U2F_UP_CANCELLED;
        }
        if (core_deferred_cancelled(core)) {
            if (core->plat.prompt_cancel != NULL) {
                core->plat.prompt_cancel(core->plat.ctx);
            }
            /* Give the GUI a bounded chance to deliver the terminal callback
             * and dismiss the modal before the worker goes idle. */
            for (uint32_t i = 0; i < FIDO_SERVICE_CANCEL_WAIT_SLICES; i++) {
                if (__atomic_load_n(&core->prompt_status, __ATOMIC_ACQUIRE) !=
                    CORE_PROMPT_STATUS_PENDING) {
                    break;
                }
                if (!core_epoch_current(core, epoch)) {
                    break;
                }
                if (core->plat.wait_for_event != NULL) {
                    core->plat.wait_for_event(core->plat.ctx,
                                              FIDO_SERVICE_POLL_SLICE_MS);
                }
            }
            return FIDO_U2F_UP_CANCELLED;
        }
        uint32_t status =
            __atomic_load_n(&core->prompt_status, __ATOMIC_ACQUIRE);
        if (status != CORE_PROMPT_STATUS_PENDING) {
            return core_map_up_result((int)(status - 1u));
        }

        uint64_t now_us =
            core->plat.now_us != NULL ? core->plat.now_us(core->plat.ctx)
                                      : 0u;
        if (!sent_keepalive ||
            (now_us - last_keepalive_us) >=
                FIDO_SERVICE_KEEPALIVE_INTERVAL_US) {
            if (core->plat.send_keepalive != NULL) {
                (void)core->plat.send_keepalive(
                    core->plat.ctx, cid, FIDO_CTAPHID_STATUS_UP_NEEDED);
            }
            /* Rate-limit attempts even when the keepalive queue is full. */
            last_keepalive_us = now_us;
            sent_keepalive = true;
        }
        if (core->plat.wait_for_event != NULL) {
            core->plat.wait_for_event(core->plat.ctx,
                                      FIDO_SERVICE_POLL_SLICE_MS);
        }
    }
}

static bool core_respond_session(fido_service_core_t *core, uint32_t cid,
                                 uint32_t epoch)
{
    if (!core_request_current(core, epoch)) {
        return false;
    }
    uint16_t len = 0u;
    const uint8_t *resp = fido_u2f_session_response(&core->session, &len);
    if (core->plat.deferred_respond == NULL) {
        return false;
    }
    if (resp == NULL || len > FIDO_SERVICE_MAX_RESPONSE) {
        (void)core->plat.deferred_respond(core->plat.ctx, cid,
                                           FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        return false;
    }
    memcpy(core->resp, resp, len);
    bool accepted = core->plat.deferred_respond(core->plat.ctx, cid, 0,
                                                core->resp, len);
    bool success =
        accepted && len >= 2u &&
        core->resp[len - 2u] == (uint8_t)(FIDO_U2F_SW_NO_ERROR >> 8) &&
        core->resp[len - 1u] == (uint8_t)FIDO_U2F_SW_NO_ERROR;
    fido_zeroize(core->resp, sizeof(core->resp));
    return success;
}

static void core_finish_worker_request(fido_service_core_t *core)
{
    fido_u2f_session_zeroize(&core->session);
    fido_ctap2_session_zeroize(&core->ctap2_session);
    fido_zeroize(core->req, sizeof(core->req));
    fido_zeroize(core->resp, sizeof(core->resp));
    core->req_cid = 0u;
    core->req_len = 0u;
    core->req_epoch = 0u;
    core->req_cmd = 0u;
    fido_zeroize(&core->counter_ctx, sizeof(core->counter_ctx));
    __atomic_store_n(&core->active_prompt_token, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&core->busy, false, __ATOMIC_RELEASE);
}

static void core_worker_process_u2f_request(fido_service_core_t *core)
{
    uint32_t cid = core->req_cid;
    uint16_t req_len = core->req_len;
    uint32_t epoch = core->req_epoch;
    bool epoch_ok = core_epoch_current(core, epoch);

    fido_u2f_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.enabled = core->store.enabled;
    ctx.storage_ok =
        core->store.initialized && core->store.storage_ok &&
        core->store.att_cert_len > 0u &&
        core->store.att_cert_len <= FIDO_ATT_CERT_MAX;
    if (ctx.storage_ok) {
        ctx.master_key = core->store.master_key;
        ctx.att_key_blob = core->store.att_key;
        ctx.att_cert = core->store.att_cert;
        ctx.att_cert_len = core->store.att_cert_len;
    }
    ctx.rng = core->rng;
    core->counter_ctx.core = core;
    core->counter_ctx.epoch = epoch;
    ctx.counter_next = core_counter_next;
    ctx.counter_ctx = &core->counter_ctx;

    if (!epoch_ok) {
        /* Request accepted before a credential reset completed: drop it
         * without touching the replaced identity or replying. */
        core_finish_worker_request(core);
        return;
    }

    fido_u2f_start_result_t start = fido_u2f_start(
        &core->session, &ctx, core->req, req_len);
    fido_zeroize(core->req, sizeof(core->req));
    core->req_len = 0u;

    if (start == FIDO_U2F_START_RESPONSE) {
        (void)core_respond_session(core, cid, epoch);
        core_finish_worker_request(core);
        return;
    }
    if (start != FIDO_U2F_START_NEED_PRESENCE) {
        if (core_request_current(core, epoch) &&
            core->plat.deferred_respond != NULL) {
            (void)core->plat.deferred_respond(
                core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        }
        core_finish_worker_request(core);
        return;
    }
    if (!core_request_current(core, epoch)) {
        core_finish_worker_request(core);
        return;
    }

    fido_u2f_action_t action = fido_u2f_session_action(&core->session);
    const uint8_t *app_hash = fido_u2f_session_app_hash(&core->session);
    if (app_hash == NULL) {
        if (core_request_current(core, epoch) &&
            core->plat.deferred_respond != NULL) {
            (void)core->plat.deferred_respond(
                core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        }
        core_finish_worker_request(core);
        return;
    }
    uint8_t app_copy[FIDO_APP_HASH_SIZE];
    memcpy(app_copy, app_hash, sizeof(app_copy));
    fido_service_action_t core_action =
        action == FIDO_U2F_ACTION_REGISTER ? FIDO_SERVICE_ACTION_REGISTER
                                           : FIDO_SERVICE_ACTION_LOGIN;
    fido_u2f_up_result_t up =
        core_wait_for_user_presence(core, cid, epoch, core_action, app_copy);
    fido_zeroize(app_copy, sizeof(app_copy));

    uint32_t prompt_status =
        __atomic_load_n(&core->prompt_status, __ATOMIC_ACQUIRE);
    bool prompt_confirmed =
        prompt_status ==
        (uint32_t)FIDO_SERVICE_PROMPT_CONFIRMED + 1u;
    bool confirmed = (up == FIDO_U2F_UP_CONFIRMED) || prompt_confirmed;
    if (!core_request_current(core, epoch)) {
        if (confirmed && core->plat.report_outcome != NULL) {
            core->plat.report_outcome(core->plat.ctx, false);
        }
        core_finish_worker_request(core);
        return;
    }

    int confirm_rc = fido_u2f_confirm(&core->session, up);
    if (confirm_rc != FIDO_OK) {
        if (core_request_current(core, epoch) &&
            core->plat.deferred_respond != NULL) {
            (void)core->plat.deferred_respond(
                core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        }
        if (confirmed && core->plat.report_outcome != NULL) {
            core->plat.report_outcome(core->plat.ctx, false);
        }
        core_finish_worker_request(core);
        return;
    }

    bool success = core_respond_session(core, cid, epoch);
    if (confirmed && core->plat.report_outcome != NULL) {
        core->plat.report_outcome(core->plat.ctx, success);
    }
    core_finish_worker_request(core);
}

static fido_ctap2_up_result_t core_map_ctap2_up_result(
    fido_u2f_up_result_t up)
{
    switch (up) {
    case FIDO_U2F_UP_CONFIRMED:
        return FIDO_CTAP2_UP_CONFIRMED;
    case FIDO_U2F_UP_CANCELLED:
        return FIDO_CTAP2_UP_CANCELLED;
    case FIDO_U2F_UP_TIMED_OUT:
        return FIDO_CTAP2_UP_TIMED_OUT;
    case FIDO_U2F_UP_DECLINED:
        return FIDO_CTAP2_UP_DECLINED;
    case FIDO_U2F_UP_ERROR:
    default:
        return FIDO_CTAP2_UP_ERROR;
    }
}

static bool core_respond_ctap2_session(fido_service_core_t *core,
                                       uint32_t cid, uint32_t epoch)
{
    if (!core_request_current(core, epoch)) {
        return false;
    }
    uint16_t len = 0u;
    const uint8_t *resp =
        fido_ctap2_session_response(&core->ctap2_session, &len);
    if (core->plat.deferred_respond == NULL) {
        return false;
    }
    if (resp == NULL || len > sizeof(core->resp)) {
        (void)core->plat.deferred_respond(core->plat.ctx, cid,
                                           FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        return false;
    }
    memcpy(core->resp, resp, len);
    bool accepted = core->plat.deferred_respond(core->plat.ctx, cid, 0,
                                                core->resp, len);
    bool success = accepted && len >= 1u &&
                   core->resp[0] == (uint8_t)FIDO_CTAP2_OK;
    fido_zeroize(core->resp, sizeof(core->resp));
    return success;
}

static void core_worker_process_ctap2_request(fido_service_core_t *core)
{
    uint32_t cid = core->req_cid;
    uint16_t req_len = core->req_len;
    uint32_t epoch = core->req_epoch;
    bool epoch_ok = core_epoch_current(core, epoch);

    fido_ctap2_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.enabled = core->store.enabled;
    ctx.storage_ok = core->store.initialized && core->store.storage_ok;
    if (ctx.storage_ok) {
        ctx.master_key = core->store.master_key;
    }
    ctx.rng = core->rng;
    ctx.key_agreement = &core->ctap2_key_agreement;
    core->counter_ctx.core = core;
    core->counter_ctx.epoch = epoch;
    ctx.counter_next = core_counter_next;
    ctx.counter_ctx = &core->counter_ctx;

    if (!epoch_ok) {
        core_finish_worker_request(core);
        return;
    }

    fido_ctap2_start_result_t start = fido_ctap2_start(
        &core->ctap2_session, &ctx, core->req, req_len);
    fido_zeroize(core->req, sizeof(core->req));
    core->req_len = 0u;

    if (start == FIDO_CTAP2_START_RESPONSE) {
        (void)core_respond_ctap2_session(core, cid, epoch);
        core_finish_worker_request(core);
        return;
    }
    if (start != FIDO_CTAP2_START_NEED_PRESENCE) {
        if (core_request_current(core, epoch) &&
            core->plat.deferred_respond != NULL) {
            (void)core->plat.deferred_respond(
                core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        }
        core_finish_worker_request(core);
        return;
    }
    if (!core_request_current(core, epoch)) {
        core_finish_worker_request(core);
        return;
    }

    fido_ctap2_action_t action = fido_ctap2_session_action(
        &core->ctap2_session);
    const uint8_t *rp_hash = fido_ctap2_session_rp_hash(
        &core->ctap2_session);
    fido_service_action_t core_action = FIDO_SERVICE_ACTION_CTAP2_LOGIN;
    if (action == FIDO_CTAP2_ACTION_MAKE_CREDENTIAL) {
        core_action = FIDO_SERVICE_ACTION_CTAP2_REGISTER;
    } else if (action == FIDO_CTAP2_ACTION_RESET) {
        core_action = FIDO_SERVICE_ACTION_CTAP2_RESET;
    } else if (action != FIDO_CTAP2_ACTION_GET_ASSERTION) {
        if (core_request_current(core, epoch) &&
            core->plat.deferred_respond != NULL) {
            (void)core->plat.deferred_respond(
                core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        }
        core_finish_worker_request(core);
        return;
    }
    if (rp_hash == NULL) {
        if (core_request_current(core, epoch) &&
            core->plat.deferred_respond != NULL) {
            (void)core->plat.deferred_respond(
                core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
        }
        core_finish_worker_request(core);
        return;
    }
    uint8_t rp_copy[FIDO_APP_HASH_SIZE];
    memcpy(rp_copy, rp_hash, sizeof(rp_copy));
    fido_u2f_up_result_t up = core_wait_for_user_presence(
        core, cid, epoch, core_action, rp_copy);
    fido_zeroize(rp_copy, sizeof(rp_copy));

    uint32_t prompt_status =
        __atomic_load_n(&core->prompt_status, __ATOMIC_ACQUIRE);
    bool prompt_confirmed =
        prompt_status ==
        (uint32_t)FIDO_SERVICE_PROMPT_CONFIRMED + 1u;
    bool confirmed = (up == FIDO_U2F_UP_CONFIRMED) || prompt_confirmed;
    if (!core_request_current(core, epoch)) {
        if (confirmed && core->plat.report_outcome != NULL) {
            core->plat.report_outcome(core->plat.ctx, false);
        }
        core_finish_worker_request(core);
        return;
    }

    if (action == FIDO_CTAP2_ACTION_RESET) {
        if (up == FIDO_U2F_UP_CONFIRMED) {
            int reset_rc = core_worker_perform_reset(core);
            if (reset_rc == FIDO_OK) {
                (void)fido_ctap2_confirm(&core->ctap2_session,
                                         FIDO_CTAP2_UP_CONFIRMED);
            } else {
                fido_ctap2_set_status(&core->ctap2_session,
                                      FIDO_CTAP2_ERR_OTHER);
            }
        } else {
            (void)fido_ctap2_confirm(&core->ctap2_session,
                                     core_map_ctap2_up_result(up));
        }
    } else {
        int confirm_rc = fido_ctap2_confirm(
            &core->ctap2_session, core_map_ctap2_up_result(up));
        if (confirm_rc != FIDO_OK) {
            if (core_request_current(core, epoch) &&
                core->plat.deferred_respond != NULL) {
                (void)core->plat.deferred_respond(
                    core->plat.ctx, cid, FIDO_CTAPHID_ERR_OTHER, NULL, 0u);
            }
            if (confirmed && core->plat.report_outcome != NULL) {
                core->plat.report_outcome(core->plat.ctx, false);
            }
            core_finish_worker_request(core);
            return;
        }
    }

    bool success = core_respond_ctap2_session(core, cid, epoch);
    if (confirmed && core->plat.report_outcome != NULL) {
        core->plat.report_outcome(core->plat.ctx, success);
    }
    core_finish_worker_request(core);
}

static void core_worker_process_request(fido_service_core_t *core)
{
    if (core->req_cmd == FIDO_CTAPHID_CMD_CBOR) {
        core_worker_process_ctap2_request(core);
    } else {
        core_worker_process_u2f_request(core);
    }
}

unsigned fido_service_core_worker_run_pending(fido_service_core_t *core)
{
    if (core == NULL || !core->configured) {
        return 0u;
    }
    unsigned work = 0u;
    uint32_t seq = 0u;

    /* Reset job wins over concurrently accepted requests so a replaced
     * identity can never service an old-epoch request. */
    while ((seq = __atomic_exchange_n(&core->reset_pending_seq, 0u,
                                      __ATOMIC_ACQ_REL)) != 0u) {
        int rc = core_worker_perform_reset(core);
        __atomic_store_n(&core->reset_result, rc, __ATOMIC_RELAXED);
        __atomic_store_n(&core->reset_done_seq, seq, __ATOMIC_RELEASE);
        if (core->plat.job_done != NULL) {
            core->plat.job_done(core->plat.ctx);
        }
        work |= FIDO_SERVICE_WORK_RESET;
    }

    if (__atomic_load_n(&core->busy, __ATOMIC_ACQUIRE)) {
        core_worker_process_request(core);
        work |= FIDO_SERVICE_WORK_REQUEST;
    }

    while ((seq = __atomic_exchange_n(&core->reset_pending_seq, 0u,
                                      __ATOMIC_ACQ_REL)) != 0u) {
        int rc = core_worker_perform_reset(core);
        __atomic_store_n(&core->reset_result, rc, __ATOMIC_RELAXED);
        __atomic_store_n(&core->reset_done_seq, seq, __ATOMIC_RELEASE);
        if (core->plat.job_done != NULL) {
            core->plat.job_done(core->plat.ctx);
        }
        work |= FIDO_SERVICE_WORK_RESET;
    }

    while ((seq = __atomic_exchange_n(&core->enable_pending_seq, 0u,
                                      __ATOMIC_ACQ_REL)) != 0u) {
        bool enabled = __atomic_load_n(&core->enable_value, __ATOMIC_ACQUIRE);
        int rc = core_worker_perform_enable(core, enabled);
        __atomic_store_n(&core->enable_result, rc, __ATOMIC_RELAXED);
        __atomic_store_n(&core->enable_done_seq, seq, __ATOMIC_RELEASE);
        if (core->plat.job_done != NULL) {
            core->plat.job_done(core->plat.ctx);
        }
        work |= FIDO_SERVICE_WORK_ENABLE;
    }
    return work;
}

static int core_immediate_sw(uint8_t *resp, uint16_t resp_cap,
                             uint16_t *resp_len, uint16_t sw)
{
    if (resp == NULL || resp_len == NULL || resp_cap < 2u) {
        return FIDO_CTAPHID_ERR_OTHER;
    }
    resp[0] = (uint8_t)(sw >> 8);
    resp[1] = (uint8_t)sw;
    *resp_len = 2u;
    return 0;
}

int fido_service_core_handle_ctaphid(fido_service_core_t *core, uint32_t cid,
                                     uint8_t cmd, const uint8_t *req,
                                     uint16_t req_len, uint8_t *resp,
                                     uint16_t resp_cap, uint16_t *resp_len)
{
    if (resp_len == NULL) {
        return FIDO_CTAPHID_ERR_OTHER;
    }
    *resp_len = 0u;
    if (cmd != FIDO_CTAPHID_CMD_MSG && cmd != FIDO_CTAPHID_CMD_CBOR) {
        return FIDO_CTAPHID_ERR_INVALID_COMMAND;
    }
    if (req == NULL && req_len > 0u) {
        return FIDO_CTAPHID_ERR_INVALID_LENGTH;
    }
    if (cmd == FIDO_CTAPHID_CMD_MSG && req_len > FIDO_U2F_MAX_APDU) {
        return core_immediate_sw(resp, resp_cap, resp_len,
                                 FIDO_U2F_SW_WRONG_LENGTH);
    }
    if (cmd == FIDO_CTAPHID_CMD_CBOR &&
        req_len > FIDO_SERVICE_MAX_REQUEST) {
        if (resp == NULL || resp_len == NULL || resp_cap < 1u) {
            return FIDO_CTAPHID_ERR_OTHER;
        }
        resp[0] = (uint8_t)FIDO_CTAP2_ERR_REQUEST_TOO_LARGE;
        *resp_len = 1u;
        return 0;
    }
    if (core == NULL || !core->configured) {
        return FIDO_CTAPHID_ERR_OTHER;
    }
    if (__atomic_load_n(&core->reset_pending_seq, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&core->lifecycle, __ATOMIC_ACQUIRE) ==
            (int)FIDO_SERVICE_RESETTING) {
        return FIDO_CTAPHID_ERR_CHANNEL_BUSY;
    }

    bool expected = false;
    if (!__atomic_compare_exchange_n(&core->busy, &expected, true, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return FIDO_CTAPHID_ERR_CHANNEL_BUSY;
    }
    if (req_len > 0u) {
        memcpy(core->req, req, req_len);
    }
    core->req_len = req_len;
    core->req_cmd = cmd;
    core->req_cid = cid;
    core->req_epoch = __atomic_load_n(&core->state_epoch, __ATOMIC_ACQUIRE);
    return FIDO_CTAPHID_HANDLER_DEFER;
}

void fido_service_core_get_status(const fido_service_core_t *core,
                                  fido_service_status_t *status)
{
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof(*status));
    if (core == NULL) {
        status->lifecycle = FIDO_SERVICE_UNINITIALIZED;
        return;
    }
    fido_service_lifecycle_t lifecycle =
        (fido_service_lifecycle_t)__atomic_load_n(&core->lifecycle,
                                                  __ATOMIC_ACQUIRE);
    status->lifecycle = lifecycle;
    if (lifecycle != FIDO_SERVICE_READY &&
        lifecycle != FIDO_SERVICE_STORAGE_ERROR) {
        return;
    }
    status->enabled =
        __atomic_load_n(&core->snap_enabled, __ATOMIC_ACQUIRE);
    status->storage_ok =
        lifecycle == FIDO_SERVICE_READY &&
        __atomic_load_n(&core->snap_storage_ok, __ATOMIC_ACQUIRE);
    status->signature_counter =
        __atomic_load_n(&core->snap_counter, __ATOMIC_ACQUIRE);
}

bool fido_service_core_reset_completed(const fido_service_core_t *core,
                                       uint32_t seq, int *result)
{
    if (core == NULL || seq == 0u ||
        __atomic_load_n(&core->reset_done_seq, __ATOMIC_ACQUIRE) != seq) {
        return false;
    }
    if (result != NULL) {
        *result = __atomic_load_n(&core->reset_result, __ATOMIC_ACQUIRE);
    }
    return true;
}

bool fido_service_core_enable_completed(const fido_service_core_t *core,
                                        uint32_t seq, int *result)
{
    if (core == NULL || seq == 0u ||
        __atomic_load_n(&core->enable_done_seq, __ATOMIC_ACQUIRE) != seq) {
        return false;
    }
    if (result != NULL) {
        *result = __atomic_load_n(&core->enable_result, __ATOMIC_ACQUIRE);
    }
    return true;
}

uint32_t fido_service_core_epoch(const fido_service_core_t *core)
{
    return core != NULL
               ? __atomic_load_n(&core->state_epoch, __ATOMIC_ACQUIRE)
               : 0u;
}
