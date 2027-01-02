/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Thin firmware service glue for the pure U2F/CTAP1 engine:
 *   - registers the FIDO UI backend (must run before keyboard_gui_init)
 *   - adapts ESP-IDF NVS namespace `fido` to the pure store ops
 *   - hosts the U2F worker task and async CTAPHID handler
 *
 * Init ordering (both USB-powered and battery boot paths):
 *   1. nvs_flash_init()
 *   2. fido_service_init()            (registers fido_ui backend; no GUI yet)
 *   3. fido_usb_init()
 *   4. fido_service_attach_usb()      (CTAPHID handler, after engine zero-init)
 *   5. enable_usb_hid()
 *   6. keyboard_gui_init() via deferred/battery GUI init
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize storage, worker task and register the FIDO UI backend. Always
 * registers the backend so the UI can report Storage error and recover via
 * Reset Credentials; returns ESP_OK even when NVS/storage init fails. */
esp_err_t fido_service_init(void);

/* Attach the U2F CTAPHID handler to the transport. Must be called after
 * fido_usb_init() (which zero-initializes the engine) and before
 * enable_usb_hid(). */
void fido_service_attach_usb(void);

#ifdef __cplusplus
}
#endif
