/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * FIDO/U2F security-key UI backend registry, status access and formatting
 * helpers. No LVGL or backend crypto lives here.
 */

#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "fido_ui.h"

static const char *TAG = "fido_ui";

static fido_ui_backend_ops_t s_backend_ops;
static bool s_backend_registered = false;

esp_err_t fido_ui_register_backend(const fido_ui_backend_ops_t *ops)
{
    if (!ops) {
        __atomic_store_n(&s_backend_registered, false, __ATOMIC_RELEASE);
        memset(&s_backend_ops, 0, sizeof(s_backend_ops));
        ESP_LOGI(TAG, "FIDO UI backend cleared (state unsupported)");
        return ESP_OK;
    }
    if (!ops->get_status || !ops->set_enabled || !ops->reset_credentials) {
        ESP_LOGE(TAG, "FIDO UI backend registration missing required ops");
        return ESP_ERR_INVALID_ARG;
    }
    s_backend_ops = *ops;
    __atomic_store_n(&s_backend_registered, true, __ATOMIC_RELEASE);
    ESP_LOGI(TAG, "FIDO UI backend registered");
    return ESP_OK;
}

bool fido_ui_backend_registered(void)
{
    return __atomic_load_n(&s_backend_registered, __ATOMIC_ACQUIRE);
}

esp_err_t fido_ui_get_status(fido_ui_status_t *status)
{
    if (!status) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(status, 0, sizeof(*status));
    if (!__atomic_load_n(&s_backend_registered, __ATOMIC_ACQUIRE) ||
        !s_backend_ops.get_status) {
        return ESP_ERR_INVALID_STATE;
    }

    fido_ui_status_t snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    esp_err_t err = s_backend_ops.get_status(&snapshot);
    if (err != ESP_OK) {
        return err;
    }
    snapshot.available = true;
    *status = snapshot;
    return ESP_OK;
}

bool fido_ui_pin_settings_available(void)
{
    fido_ui_status_t status;
    if (fido_ui_get_status(&status) != ESP_OK) {
        return false;
    }
    return status.available && status.ctap2_supported && status.pin_supported;
}

esp_err_t fido_ui_set_enabled(bool enabled)
{
    if (!__atomic_load_n(&s_backend_registered, __ATOMIC_ACQUIRE) ||
        !s_backend_ops.set_enabled) {
        return ESP_ERR_INVALID_STATE;
    }
    return s_backend_ops.set_enabled(enabled);
}

esp_err_t fido_ui_reset_credentials(void)
{
    if (!__atomic_load_n(&s_backend_registered, __ATOMIC_ACQUIRE) ||
        !s_backend_ops.reset_credentials) {
        return ESP_ERR_INVALID_STATE;
    }
    return s_backend_ops.reset_credentials();
}

void fido_ui_format_app_identity(
    const uint8_t app_hash[FIDO_UI_APP_HASH_SIZE],
    char out[FIDO_UI_APP_LINE_MAX_LEN])
{
    static const char hex[] = "0123456789abcdef";

    if (!out) {
        return;
    }
    out[0] = 'A';
    out[1] = 'p';
    out[2] = 'p';
    out[3] = ' ';
    for (uint32_t i = 0; i < FIDO_UI_APP_HASH_DISPLAY_BYTES; i++) {
        uint8_t byte = app_hash ? app_hash[i] : 0u;
        out[4u + 2u * i] = hex[(byte >> 4) & 0x0Fu];
        out[4u + 2u * i + 1u] = hex[byte & 0x0Fu];
    }
    out[4u + 2u * FIDO_UI_APP_HASH_DISPLAY_BYTES] = '\0';
}
