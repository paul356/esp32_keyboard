/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Firmware password manager facade: ESP-IDF adapter wiring mbedTLS,
 * NVS, esp_fill_random and esp_timer into the pure vault core.
 */

#include "password_manager.h"

#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "password_crypto.h"

#define PM_OUTPUT_TASK_STACK 6144u
#define PM_OUTPUT_TASK_PRIO  (tskIDLE_PRIORITY + 2)

#define TAG "password_manager"

static pm_vault_t s_vault;
static bool s_initialized = false;
static password_manager_output_fn s_output_fn = NULL;
static void *s_output_ctx = NULL;
static password_manager_output_ready_fn s_output_ready_fn = NULL;
static void *s_output_ready_ctx = NULL;

static bool s_output_initialized = false;
static TaskHandle_t s_output_task = NULL;
static SemaphoreHandle_t s_output_lock = NULL;
static pm_output_job_t s_output_job;

/* Serializes vault state/lockout/operations between LCD and BLE admin. */
static SemaphoreHandle_t s_vault_mutex = NULL;
/* Non-blocking claim for admin commands so a second concurrent command is
 * rejected with BUSY instead of interleaving. */
static SemaphoreHandle_t s_admin_mutex = NULL;
static uint8_t s_admin_result[PM_ADMIN_RESULT_LEN];


static void esp_random_bytes(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;
    if (buf && len > 0) {
        esp_fill_random(buf, len);
    }
}

static uint64_t esp_now_ms(void *ctx)
{
    (void)ctx;
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static int esp_kv_read(void *ctx, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    (void)ctx;
    if (!key || !out_len) {
        return -1;
    }
    *out_len = 0;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(PM_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return 1;
    }
    if (err != ESP_OK) {
        return -1;
    }

    size_t required = 0;
    err = nvs_get_blob(handle, key, NULL, &required);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return 1;
    }
    if (err != ESP_OK) {
        nvs_close(handle);
        return -1;
    }
    *out_len = required;
    if (!out || required > cap) {
        nvs_close(handle);
        return out ? 0 : -1;
    }

    size_t actual = cap;
    err = nvs_get_blob(handle, key, out, &actual);
    nvs_close(handle);
    if (err != ESP_OK) {
        *out_len = 0;
        return -1;
    }
    *out_len = actual;
    return 0;
}

static int esp_kv_write(void *ctx, const char *key, const uint8_t *data, size_t len)
{
    (void)ctx;
    if (!key || !data || len == 0) {
        return -1;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PM_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return -1;
    }
    err = nvs_set_blob(handle, key, data, len);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err == ESP_OK) {
        return 0;
    }
    return (err == ESP_ERR_NVS_NOT_ENOUGH_SPACE) ? PM_KV_ERR_FULL : -1;
}

static int esp_kv_erase(void *ctx, const char *key)
{
    (void)ctx;
    if (!key) {
        return -1;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PM_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return -1;
    }
    err = nvs_erase_key(handle, key);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    nvs_close(handle);
    return err == ESP_OK ? 0 : -1;
}

static int esp_kv_exists(void *ctx, const char *key)
{
    (void)ctx;
    if (!key) {
        return -1;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PM_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return 0;
    }
    if (err != ESP_OK) {
        return -1;
    }
    size_t size = 0;
    err = nvs_get_blob(handle, key, NULL, &size);
    nvs_close(handle);
    if (err == ESP_OK) {
        return 1;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return 0;
    }
    return -1;
}

static int esp_kv_iterate(void *ctx,
                          int (*cb)(void *cb_ctx, const char *key),
                          void *cb_ctx)
{
    (void)ctx;
    if (!cb) {
        return -1;
    }
    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find("nvs", PM_NVS_NAMESPACE, NVS_TYPE_BLOB, &it);
    if (err == ESP_ERR_NVS_NOT_FOUND ||
        err == ESP_ERR_NVS_PART_NOT_FOUND ||
        err == ESP_ERR_NVS_NOT_INITIALIZED) {
        return 0;
    }
    if (err != ESP_OK) {
        return -1;
    }

    int ret = 0;
    while (it != NULL) {
        nvs_entry_info_t info;
        err = nvs_entry_info(it, &info);
        if (err != ESP_OK) {
            ret = -1;
            break;
        }
        if (info.type == NVS_TYPE_BLOB &&
            strcmp(info.namespace_name, PM_NVS_NAMESPACE) == 0) {
            char key[PM_NVS_KEY_SIZE];
            size_t klen = 0;
            while (klen < sizeof(key) - 1u && info.key[klen] != '\0') {
                klen++;
            }
            if (klen > 0u && klen <= PM_NVS_KEY_MAX_LEN && info.key[klen] == '\0') {
                memcpy(key, info.key, klen);
                key[klen] = '\0';
                int cbret = cb(cb_ctx, key);
                pm_secure_zero(key, sizeof(key));
                if (cbret != 0) {
                    ret = (cbret < 0) ? -1 : 0;
                    break;
                }
            }
        }
        err = nvs_entry_next(&it);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            break;
        }
        if (err != ESP_OK) {
            ret = -1;
            break;
        }
    }
    nvs_release_iterator(it);
    return ret;
}

static void vault_state_lock(void)
{
    if (s_vault_mutex) {
        (void)xSemaphoreTakeRecursive(s_vault_mutex, portMAX_DELAY);
    }
}

static void vault_state_unlock(void)
{
    if (s_vault_mutex) {
        (void)xSemaphoreGiveRecursive(s_vault_mutex);
    }
}

static bool ensure_locks(void)
{
    if (!s_vault_mutex) {
        s_vault_mutex = xSemaphoreCreateRecursiveMutex();
    }
    if (!s_admin_mutex) {
        s_admin_mutex = xSemaphoreCreateMutex();
    }
    return s_vault_mutex != NULL && s_admin_mutex != NULL;
}

static void ensure_initialized(void)
{
    (void)ensure_locks();
    if (s_initialized) {
        return;
    }
    pm_vault_ops_t ops = {
        .ctx = NULL,
        .pbkdf2_sha256 = pm_crypto_pbkdf2_sha256,
        .aes_gcm_encrypt = pm_crypto_aes_gcm_encrypt,
        .aes_gcm_decrypt = pm_crypto_aes_gcm_decrypt,
        .random_bytes = esp_random_bytes,
        .now_ms = esp_now_ms,
        .kv_read = esp_kv_read,
        .kv_write = esp_kv_write,
        .kv_erase = esp_kv_erase,
        .kv_exists = esp_kv_exists,
        .kv_iterate = esp_kv_iterate,
    };
    if (pm_vault_init(&s_vault, &ops) == PM_OK) {
        s_initialized = true;
    }
}

static void password_output_worker(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        char password[PM_PASSWORD_MAX_LEN + 1];
        memset(password, 0, sizeof(password));
        size_t password_len = 0;
        password_manager_output_fn fn = NULL;
        void *fn_ctx = NULL;
        bool have_job = false;

        if (!s_output_lock) {
            pm_secure_zero(password, sizeof(password));
            continue;
        }

        if (xSemaphoreTake(s_output_lock, portMAX_DELAY) == pdTRUE) {
            if (pm_output_job_is_typing(&s_output_job)) {
                fn = s_output_fn;
                fn_ctx = s_output_ctx;
                have_job = pm_output_job_take_payload(&s_output_job,
                                                      password, sizeof(password),
                                                      &password_len);
                if (!have_job) {
                    (void)pm_output_job_complete(&s_output_job, PM_ERR_OUTPUT);
                }
            }
            xSemaphoreGive(s_output_lock);
        }

        if (!have_job) {
            pm_secure_zero(password, sizeof(password));
            continue;
        }

        bool success = fn ? fn(password, fn_ctx) : false;
        pm_secure_zero(password, sizeof(password));

        if (xSemaphoreTake(s_output_lock, portMAX_DELAY) == pdTRUE) {
            (void)pm_output_job_complete(&s_output_job,
                                         success ? PM_OK : PM_ERR_OUTPUT);
            xSemaphoreGive(s_output_lock);
        }
    }
}

static bool password_output_initialize(void)
{
    if (s_output_initialized) {
        return true;
    }
    if (!s_output_lock) {
        s_output_lock = xSemaphoreCreateMutex();
        if (!s_output_lock) {
            return false;
        }
    }
    pm_output_job_init(&s_output_job);

    if (!s_output_task) {
        BaseType_t created = xTaskCreate(password_output_worker, "pw_output",
                                         PM_OUTPUT_TASK_STACK, NULL,
                                         PM_OUTPUT_TASK_PRIO, &s_output_task);
        if (created != pdPASS) {
            s_output_task = NULL;
            return false;
        }
    }
    s_output_initialized = true;
    return true;
}

void password_manager_init(void)
{
    ensure_initialized();
    (void)password_output_initialize();
}

void password_manager_set_output_callback(password_manager_output_fn fn, void *ctx)
{
    s_output_fn = fn;
    s_output_ctx = ctx;
}

void password_manager_set_output_ready_callback(password_manager_output_ready_fn fn, void *ctx)
{
    s_output_ready_fn = fn;
    s_output_ready_ctx = ctx;
}

bool password_manager_has_output_callback(void)
{
    return s_output_fn != NULL;
}

pm_status_t password_manager_vault_probe(bool *initialized)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_probe(&s_vault, initialized);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_setup_local(const char *local_password, size_t local_len)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_setup(&s_vault, local_password, local_len);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_unlock(const char *local_password, size_t local_len)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_unlock(&s_vault, local_password, local_len);
    vault_state_unlock();
    return st;
}

void password_manager_lock(void)
{
    ensure_initialized();
    vault_state_lock();
    pm_vault_lock(&s_vault);
    vault_state_unlock();
}

bool password_manager_is_unlocked(void)
{
    ensure_initialized();
    vault_state_lock();
    bool unlocked = pm_vault_is_unlocked(&s_vault);
    vault_state_unlock();
    return unlocked;
}

uint32_t password_manager_lockout_remaining_s(void)
{
    ensure_initialized();
    vault_state_lock();
    uint32_t remaining = s_initialized ? pm_vault_lockout_remaining_s(&s_vault) : 0;
    vault_state_unlock();
    return remaining;
}

pm_status_t password_manager_exists(const char *name, size_t name_len, bool *exists)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_exists(&s_vault, name, name_len, exists);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_add(const char *name, size_t name_len,
                                 const char *password, size_t password_len)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_add(&s_vault, name, name_len, password, password_len);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_list(pm_entry_t *entries, size_t max_entries, size_t *count_out)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_list(&s_vault, entries, max_entries, count_out);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_count(size_t *count_out)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_count(&s_vault, count_out);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_get_password(const char *name, size_t name_len,
                                          char *out, size_t out_cap, size_t *out_len)
{
    ensure_initialized();
    if (!out || out_cap == 0) {
        return PM_ERR_INVALID_ARG;
    }
    vault_state_lock();
    pm_status_t st = pm_vault_decrypt(&s_vault, name, name_len, out, out_cap, out_len);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_delete(const char *name, size_t name_len)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_vault_delete(&s_vault, name, name_len);
    vault_state_unlock();
    return st;
}

pm_status_t password_manager_backup_select(pm_backup_session_t *session,
                                           uint8_t kind, uint16_t offset,
                                           const char *name, size_t name_len)
{
    ensure_initialized();
    vault_state_lock();
    pm_status_t st = pm_backup_select(&s_vault, session, kind, offset,
                                      name, name_len);
    vault_state_unlock();
    return st;
}

void password_manager_admin_command(const uint8_t *frame, size_t frame_len,
                                    uint8_t result[PM_ADMIN_RESULT_LEN])
{
    uint8_t scratch[PM_ADMIN_RESULT_LEN];
    if (!result) {
        result = scratch;
    }
    memset(result, 0, PM_ADMIN_RESULT_LEN);
    ensure_initialized();
    bool busy = false;
    if (!s_admin_mutex || xSemaphoreTake(s_admin_mutex, 0) != pdTRUE) {
        busy = true;
    }
    int64_t start_us = esp_timer_get_time();
    vault_state_lock();
    pm_admin_execute(&s_vault, frame, frame_len, busy, result);
    memcpy(s_admin_result, result, PM_ADMIN_RESULT_LEN);
    vault_state_unlock();
    int64_t elapsed_us = esp_timer_get_time() - start_us;
    ESP_LOGI(TAG, "admin command: %llu ms status=%u",
             (unsigned long long)(elapsed_us > 0 ? elapsed_us / 1000 : 0),
             (unsigned)result[2]);
    if (!busy) {
        (void)xSemaphoreGive(s_admin_mutex);
    }
    if (result == scratch) {
        pm_secure_zero(scratch, sizeof(scratch));
    }
}

void password_manager_admin_result(uint8_t result[PM_ADMIN_RESULT_LEN])
{
    if (!result) {
        return;
    }
    ensure_initialized();
    vault_state_lock();
    memcpy(result, s_admin_result, PM_ADMIN_RESULT_LEN);
    vault_state_unlock();
}

pm_status_t password_manager_backup_read_chunk(const pm_backup_session_t *session,
                                               size_t max_chunk,
                                               uint8_t *out, size_t out_cap,
                                               size_t *out_len)
{
    return pm_backup_read_chunk(session, max_chunk, out, out_cap, out_len);
}

bool password_manager_generate_password(char *out, size_t out_size, size_t length,
                                        uint8_t enabled_mask)
{
    return pm_generate_password(out, out_size, length, enabled_mask,
                                esp_random_bytes, NULL) == PM_OK;
}

pm_status_t password_manager_type_password_async(const char *password, size_t password_len)
{
    if (!password) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t st = pm_validate_password(password, password_len);
    if (st != PM_OK) {
        return st;
    }
    if (!password_output_initialize()) {
        return PM_ERR_OUTPUT;
    }
    if (!s_output_lock) {
        return PM_ERR_OUTPUT;
    }

    if (xSemaphoreTake(s_output_lock, portMAX_DELAY) != pdTRUE) {
        return PM_ERR_OUTPUT;
    }
    password_manager_output_fn fn = s_output_fn;
    password_manager_output_ready_fn ready = s_output_ready_fn;
    bool callbacks_available = fn != NULL && ready != NULL;
    bool target_ready = callbacks_available && ready(s_output_ready_ctx);
    st = pm_output_job_try_start(&s_output_job, password, password_len,
                                 callbacks_available, target_ready);
    xSemaphoreGive(s_output_lock);
    if (st != PM_OK) {
        return st;
    }

    xTaskNotifyGive(s_output_task);
    return PM_OK;
}

pm_output_state_t password_manager_output_state(pm_status_t *result_out)
{
    if (result_out) {
        *result_out = PM_ERR_OUTPUT;
    }
    if (!s_output_initialized || !s_output_lock) {
        return PM_OUTPUT_IDLE;
    }
    pm_output_state_t state = PM_OUTPUT_IDLE;
    pm_status_t result = PM_ERR_OUTPUT;
    if (xSemaphoreTake(s_output_lock, portMAX_DELAY) == pdTRUE) {
        state = s_output_job.state;
        result = s_output_job.result;
        xSemaphoreGive(s_output_lock);
    }
    if (result_out && (state == PM_OUTPUT_SUCCESS || state == PM_OUTPUT_FAILED)) {
        *result_out = result;
    }
    return state;
}

bool password_manager_output_is_typing(void)
{
    if (!s_output_initialized || !s_output_lock) {
        return false;
    }
    bool typing = false;
    if (xSemaphoreTake(s_output_lock, portMAX_DELAY) == pdTRUE) {
        typing = pm_output_job_is_typing(&s_output_job);
        xSemaphoreGive(s_output_lock);
    }
    return typing;
}
