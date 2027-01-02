/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Thin ESP-IDF/FreeRTOS glue for the pure U2F service core:
 *   - NVS namespace adapter (opened on the worker task)
 *   - FreeRTOS worker task (12 KiB stack) that exclusively owns store
 *     init/validation, reset, enable and counter persistence
 *   - UI prompt bridge, CTAPHID deferred handler and rng/platform seams
 *
 * No store, attestation, P-256 or X.509 work runs on the main or GUI task:
 * fido_service_init() only creates the worker/control primitives, waits for
 * the worker's bounded init completion via a binary semaphore, and registers
 * the UI backend; reset credentials enqueues a worker job and waits on a
 * completion semaphore while the UI shows "Resetting...".
 */

#include "fido_service.h"

#include <stdint.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "fido_ctaphid.h"
#include "fido_service_core.h"
#include "fido_ui.h"
#include "fido_usb.h"

static const char *TAG = "fido_service";

#define FIDO_SERVICE_INIT_WAIT_MS 10000u
#define FIDO_SERVICE_INIT_WAIT_SLICE_MS 100u
#define FIDO_SERVICE_JOB_WAIT_SLICE_MS 10u
#define FIDO_SERVICE_JOB_WAIT_SLICES 1000u

typedef struct {
    nvs_handle_t handle;
    bool valid;
} fido_nvs_ctx_t;

static fido_service_core_t s_core;
static fido_nvs_ctx_t s_nvs_ctx;
static fido_store_ops_t s_nvs_ops;
static fido_rng_t s_rng;
static SemaphoreHandle_t s_control_mutex;
static SemaphoreHandle_t s_init_sem;
static SemaphoreHandle_t s_job_sem;
static TaskHandle_t s_worker_task;
static bool s_initialized;

/* The UI callback context carries the 32-bit prompt token as an immutable
 * value, so a late callback from an old prompt can never observe a newer
 * request's token through a reused bridge slot. The core callback/context
 * pair is constant across all requests and protected by a tiny critical
 * section; the core additionally validates the token. */
static portMUX_TYPE s_prompt_bridge_lock = portMUX_INITIALIZER_UNLOCKED;
static fido_service_prompt_done_fn s_prompt_done;
static void *s_prompt_done_ctx;

static int esp_rng_cb(void *ctx, uint8_t *out, size_t len)
{
    (void)ctx;
    if (len > 0u) {
        esp_fill_random(out, len);
    }
    return 0;
}

static int map_nvs_err(esp_err_t err)
{
    if (err == ESP_OK) {
        return FIDO_OK;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return FIDO_ERR_NOT_FOUND;
    }
    if (err == ESP_ERR_NVS_NOT_ENOUGH_SPACE) {
        return FIDO_ERR_FULL;
    }
    return FIDO_ERR_IO;
}

static int nvs_get_blob_op(void *ctx, const char *key, uint8_t *buf,
                           size_t cap, size_t *len)
{
    fido_nvs_ctx_t *nvs = (fido_nvs_ctx_t *)ctx;
    if (nvs == NULL || !nvs->valid || key == NULL || len == NULL) {
        return FIDO_ERR_IO;
    }
    size_t required = 0u;
    esp_err_t err = nvs_get_blob(nvs->handle, key, NULL, &required);
    if (err != ESP_OK) {
        return map_nvs_err(err);
    }
    if (buf == NULL || required > cap) {
        return FIDO_ERR_CORRUPT;
    }
    size_t got = required;
    err = nvs_get_blob(nvs->handle, key, buf, &got);
    if (err != ESP_OK) {
        return map_nvs_err(err);
    }
    *len = got;
    return FIDO_OK;
}

static int nvs_set_blob_op(void *ctx, const char *key, const uint8_t *data,
                           size_t len)
{
    fido_nvs_ctx_t *nvs = (fido_nvs_ctx_t *)ctx;
    if (nvs == NULL || !nvs->valid || key == NULL ||
        (data == NULL && len > 0u)) {
        return FIDO_ERR_IO;
    }
    return map_nvs_err(nvs_set_blob(nvs->handle, key, data, len));
}

static int nvs_erase_all_op(void *ctx)
{
    fido_nvs_ctx_t *nvs = (fido_nvs_ctx_t *)ctx;
    if (nvs == NULL || !nvs->valid) {
        return FIDO_ERR_IO;
    }
    return map_nvs_err(nvs_erase_all(nvs->handle));
}

static int nvs_commit_op(void *ctx)
{
    fido_nvs_ctx_t *nvs = (fido_nvs_ctx_t *)ctx;
    if (nvs == NULL || !nvs->valid) {
        return FIDO_ERR_IO;
    }
    return map_nvs_err(nvs_commit(nvs->handle));
}

static fido_service_prompt_result_t map_ui_prompt_result(
    fido_ui_prompt_result_t result)
{
    switch (result) {
    case FIDO_UI_PROMPT_CONFIRMED:
        return FIDO_SERVICE_PROMPT_CONFIRMED;
    case FIDO_UI_PROMPT_CANCELLED:
        return FIDO_SERVICE_PROMPT_CANCELLED;
    case FIDO_UI_PROMPT_TIMED_OUT:
        return FIDO_SERVICE_PROMPT_TIMED_OUT;
    case FIDO_UI_PROMPT_BUSY:
        return FIDO_SERVICE_PROMPT_BUSY;
    case FIDO_UI_PROMPT_ERROR:
    default:
        return FIDO_SERVICE_PROMPT_ERROR;
    }
}

static void service_prompt_ui_cb(fido_ui_action_t action,
                                 fido_ui_prompt_result_t result, void *ctx)
{
    (void)action;
    uint32_t token = (uint32_t)(uintptr_t)ctx;
    fido_service_prompt_done_fn done = NULL;
    void *done_ctx = NULL;
    portENTER_CRITICAL(&s_prompt_bridge_lock);
    done = s_prompt_done;
    done_ctx = s_prompt_done_ctx;
    portEXIT_CRITICAL(&s_prompt_bridge_lock);
    if (done != NULL && token != 0u) {
        done(done_ctx, token, map_ui_prompt_result(result));
    }
}

static uint64_t service_now_us(void *ctx)
{
    (void)ctx;
    return (uint64_t)esp_timer_get_time();
}

static bool service_deferred_cancelled(void *ctx)
{
    (void)ctx;
    return fido_usb_deferred_cancelled();
}

static bool service_deferred_respond(void *ctx, uint32_t cid, int rc,
                                     const uint8_t *resp, uint16_t len)
{
    (void)ctx;
    return fido_usb_deferred_respond(cid, rc, resp, len);
}

static bool service_send_keepalive(void *ctx, uint32_t cid, uint8_t status)
{
    (void)ctx;
    return fido_usb_send_keepalive(cid, status);
}

static void service_usb_reset(void *ctx)
{
    (void)ctx;
    fido_usb_reset();
}

static void service_wake_worker(void *ctx)
{
    (void)ctx;
    if (s_worker_task != NULL) {
        (void)xTaskNotifyGive(s_worker_task);
    }
}

static void service_wait_for_event(void *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms));
}

static void service_prompt_cancel(void *ctx)
{
    (void)ctx;
    (void)fido_ui_prompt_cancel();
}

static void service_report_outcome(void *ctx, bool success)
{
    (void)ctx;
    fido_ui_prompt_report_outcome(success);
}

static void service_job_done(void *ctx)
{
    (void)ctx;
    if (s_job_sem != NULL) {
        (void)xSemaphoreGive(s_job_sem);
    }
}

static int service_prompt_request(void *ctx, uint32_t token,
                                  fido_service_action_t action,
                                  const uint8_t app_hash[FIDO_APP_HASH_SIZE],
                                  fido_service_prompt_done_fn done,
                                  void *done_ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&s_prompt_bridge_lock);
    s_prompt_done = done;
    s_prompt_done_ctx = done_ctx;
    portEXIT_CRITICAL(&s_prompt_bridge_lock);

    fido_ui_action_t ui_action;
    switch (action) {
    case FIDO_SERVICE_ACTION_REGISTER:
        ui_action = FIDO_UI_ACTION_REGISTER;
        break;
    case FIDO_SERVICE_ACTION_LOGIN:
        ui_action = FIDO_UI_ACTION_LOGIN;
        break;
    case FIDO_SERVICE_ACTION_CTAP2_REGISTER:
        ui_action = FIDO_UI_ACTION_CTAP2_REGISTER;
        break;
    case FIDO_SERVICE_ACTION_CTAP2_LOGIN:
        ui_action = FIDO_UI_ACTION_CTAP2_LOGIN;
        break;
    case FIDO_SERVICE_ACTION_CTAP2_RESET:
        ui_action = FIDO_UI_ACTION_CTAP2_RESET;
        break;
    default:
        return -1;
    }
    esp_err_t err =
        fido_ui_prompt_request(ui_action, app_hash, service_prompt_ui_cb,
                               (void *)(uintptr_t)token);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s_prompt_bridge_lock);
        s_prompt_done = NULL;
        s_prompt_done_ctx = NULL;
        portEXIT_CRITICAL(&s_prompt_bridge_lock);
        return -1;
    }
    return 0;
}

static const fido_service_core_platform_t s_platform = {
    .ctx = NULL,
    .now_us = service_now_us,
    .deferred_cancelled = service_deferred_cancelled,
    .deferred_respond = service_deferred_respond,
    .send_keepalive = service_send_keepalive,
    .usb_reset = service_usb_reset,
    .wake_worker = service_wake_worker,
    .prompt_request = service_prompt_request,
    .prompt_cancel = service_prompt_cancel,
    .report_outcome = service_report_outcome,
    .wait_for_event = service_wait_for_event,
    .job_done = service_job_done,
};

static void fido_service_worker_task(void *arg)
{
    (void)arg;
    esp_err_t nerr =
        nvs_open(FIDO_NVS_NAMESPACE, NVS_READWRITE, &s_nvs_ctx.handle);
    if (nerr == ESP_OK) {
        s_nvs_ctx.valid = true;
    } else {
        s_nvs_ctx.valid = false;
        ESP_LOGW(TAG, "FIDO NVS namespace open failed (storage error)");
    }

    int rc = fido_service_core_worker_store_init(&s_core);
    if (rc != FIDO_OK) {
        ESP_LOGW(TAG, "FIDO storage initialization failed; fail closed until reset");
    }
    if (s_init_sem != NULL) {
        (void)xSemaphoreGive(s_init_sem);
    }

    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        (void)fido_service_core_worker_run_pending(&s_core);
    }
}

static esp_err_t backend_get_status(fido_ui_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(status, 0, sizeof(*status));
    fido_service_status_t snap;
    fido_service_core_get_status(&s_core, &snap);

    status->enabled = snap.enabled;
    status->initializing = snap.lifecycle == FIDO_SERVICE_INITIALIZING ||
                           snap.lifecycle == FIDO_SERVICE_RESETTING;
    status->storage_ok = snap.storage_ok;
    status->ctap2_supported = true;
    status->ctap2_enabled = snap.enabled;
    status->pin_supported = false;
    status->pin_set = false;
    status->pin_locked = false;
    status->keys_non_resident = true;
    status->resident_key_count = 0u;
    status->signature_counter = snap.signature_counter;
    return ESP_OK;
}

static bool wait_for_control_job(uint32_t seq, bool reset, int *result)
{
    if (seq == 0u) {
        return false;
    }
    for (uint32_t i = 0; i < FIDO_SERVICE_JOB_WAIT_SLICES; i++) {
        bool done = reset ? fido_service_core_reset_completed(&s_core, seq,
                                                               result)
                          : fido_service_core_enable_completed(&s_core, seq,
                                                               result);
        if (done) {
            return true;
        }
        if (s_job_sem == NULL) {
            return false;
        }
        (void)xSemaphoreTake(s_job_sem,
                             pdMS_TO_TICKS(FIDO_SERVICE_JOB_WAIT_SLICE_MS));
    }
    return reset ? fido_service_core_reset_completed(&s_core, seq, result)
                 : fido_service_core_enable_completed(&s_core, seq, result);
}

static esp_err_t backend_set_enabled(bool enabled)
{
    if (!s_initialized || s_worker_task == NULL ||
        s_control_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_control_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t seq = fido_service_core_request_enable(&s_core, enabled);
    int rc = FIDO_ERR_STATE;
    bool done = wait_for_control_job(seq, false, &rc);
    (void)xSemaphoreGive(s_control_mutex);
    if (!done) {
        return ESP_ERR_TIMEOUT;
    }
    if (rc == FIDO_OK) {
        return ESP_OK;
    }
    return rc == FIDO_ERR_STATE ? ESP_ERR_INVALID_STATE : ESP_FAIL;
}

static esp_err_t backend_reset_credentials(void)
{
    if (!s_initialized || s_worker_task == NULL ||
        s_control_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_control_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Bumps epoch/cancels prompt+transport and enqueues the heavy erase +
     * X.509/P-256 re-init on the worker task. The GUI task only waits on the
     * completion semaphore while the Reset screen already shows Resetting... */
    uint32_t seq = fido_service_core_request_reset(&s_core);
    int rc = FIDO_ERR_STATE;
    bool done = wait_for_control_job(seq, true, &rc);
    (void)xSemaphoreGive(s_control_mutex);
    if (!done) {
        return ESP_ERR_TIMEOUT;
    }
    return rc == FIDO_OK ? ESP_OK : ESP_FAIL;
}

static const fido_ui_backend_ops_t s_backend_ops = {
    .get_status = backend_get_status,
    .set_enabled = backend_set_enabled,
    .reset_credentials = backend_reset_credentials,
};

static void service_deferred_notify(void *ctx)
{
    (void)ctx;
    service_wake_worker(NULL);
}

static int fido_service_ctaphid_handler(void *ctx, uint32_t cid, uint8_t cmd,
                                        const uint8_t *req, uint16_t req_len,
                                        uint8_t *resp, uint16_t resp_cap,
                                        uint16_t *resp_len)
{
    (void)ctx;
    if (s_worker_task == NULL) {
        return FIDO_CTAPHID_ERR_OTHER;
    }
    return fido_service_core_handle_ctaphid(&s_core, cid, cmd, req, req_len,
                                            resp, resp_cap, resp_len);
}

esp_err_t fido_service_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    memset(&s_nvs_ctx, 0, sizeof(s_nvs_ctx));
    s_prompt_done = NULL;
    s_prompt_done_ctx = NULL;

    s_nvs_ops.ctx = &s_nvs_ctx;
    s_nvs_ops.get_blob = nvs_get_blob_op;
    s_nvs_ops.set_blob = nvs_set_blob_op;
    s_nvs_ops.erase_all = nvs_erase_all_op;
    s_nvs_ops.commit = nvs_commit_op;
    s_rng.fn = esp_rng_cb;
    s_rng.ctx = NULL;

    if (s_control_mutex == NULL) {
        s_control_mutex = xSemaphoreCreateMutex();
    }
    if (s_init_sem == NULL) {
        s_init_sem = xSemaphoreCreateBinary();
    }
    if (s_job_sem == NULL) {
        s_job_sem = xSemaphoreCreateBinary();
    }
    if (s_control_mutex == NULL || s_init_sem == NULL || s_job_sem == NULL) {
        ESP_LOGE(TAG, "Failed to create FIDO service primitives");
        return ESP_ERR_NO_MEM;
    }

    fido_service_core_configure(&s_core, &s_nvs_ops, &s_rng, &s_platform);

    s_worker_task = NULL;
    BaseType_t created = xTaskCreate(
        fido_service_worker_task, "fido_u2f", FIDO_SERVICE_WORKER_STACK_SIZE,
        NULL, FIDO_SERVICE_WORKER_PRIORITY, &s_worker_task);
    if (created == pdPASS) {
        /* Bounded wait for worker-owned store init (NVS/X.509/P-256) so the
         * UI/backend sees final status before GUI start; the main stack only
         * calls xSemaphoreTake() here. */
        uint32_t waited_ms = 0u;
        while (waited_ms < FIDO_SERVICE_INIT_WAIT_MS) {
            uint32_t slice = FIDO_SERVICE_INIT_WAIT_SLICE_MS;
            if (slice > FIDO_SERVICE_INIT_WAIT_MS - waited_ms) {
                slice = FIDO_SERVICE_INIT_WAIT_MS - waited_ms;
            }
            if (xSemaphoreTake(s_init_sem, pdMS_TO_TICKS(slice)) == pdTRUE) {
                break;
            }
            waited_ms += slice;
        }
        if (waited_ms >= FIDO_SERVICE_INIT_WAIT_MS) {
            ESP_LOGW(TAG,
                     "FIDO storage initialization pending; status reports storage error");
        }
    } else {
        s_worker_task = NULL;
        ESP_LOGE(TAG, "Failed to create FIDO U2F worker task");
    }

    esp_err_t reg = fido_ui_register_backend(&s_backend_ops);
    if (reg != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register FIDO UI backend: %s",
                 esp_err_to_name(reg));
        return reg;
    }
    s_initialized = true;
    return ESP_OK;
}

void fido_service_attach_usb(void)
{
    fido_usb_set_deferred_notify(service_deferred_notify, NULL);
    fido_usb_set_handler(fido_service_ctaphid_handler, NULL);
}
