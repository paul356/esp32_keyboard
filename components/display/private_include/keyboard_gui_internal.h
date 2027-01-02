/*
 *  This program is a keyboard firmware for ESP family boards inspired by
 *  MK32 and qmk_firmware.
 *
 *  Copyright (C) 2024 panhao356@gmail.com
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "esp_err.h"
#include "hal_ble.h"
#include "menu_state_machine.h"

esp_err_t keyboard_gui_post_prompt_for_passkey_event(struct menu_item *bt_pair_pc, enum passkey_event_e event, esp_bd_addr_t bd_addr);

/**
 * @brief Register the FIDO prompt event handler and mark the GUI ready.
 */
esp_err_t keyboard_gui_fido_init(void);

/**
 * @brief Reset FIDO prompt/modal state and delete the reusable overlay.
 *
 * GUI/idle-context only: intended for init/re-init and host-test teardown.
 * It snapshots pending/active prompt state WITHOUT holding the prompt
 * reservation and must never run concurrently with a backend or keyboard task
 * calling fido_ui_prompt_request(). If this ever becomes a production re-init
 * path, serialize it onto the GUI loop or acquire the prompt reservation first.
 */
void keyboard_gui_fido_reset(void);

/**
 * @brief Dismiss the brief prompt result banner (GUI context only).
 */
void fido_ui_prompt_dismiss_feedback(void);

/**
 * @brief True while a prompt result banner is visible after the prompt ended.
 */
bool fido_ui_prompt_dismiss_feedback_pending(void);

/**
 * @brief Release held keyboard keys and send a zero report before a modal
 * FIDO prompt captures local input. Uses the current-task input bypass so the
 * zero report reaches the host even while the menu is active.
 */
void keyboard_gui_release_held_keys(void);

/**
 * @brief Start/restart the transient fast LVGL refresh cadence used by the
 * Enter-confirm feedback pulse. Does not change the logical update rate.
 * Fails without waking the display when the base update rate is 0.
 */
esp_err_t keyboard_gui_begin_transient_refresh(void);

/**
 * @brief Restore the configured base LVGL refresh cadence after the pulse.
 */
void keyboard_gui_end_transient_refresh(void);
