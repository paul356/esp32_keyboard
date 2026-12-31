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

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Transient LVGL update cadence used only while the Enter feedback pulse is
 * active (25 ms steps for the 150 ms pulse/fade). */
#define GUI_REFRESH_FAST_PERIOD_MS 25u

typedef esp_err_t (*gui_refresh_timer_apply_fn)(void *ctx, uint32_t period_ms);

typedef struct {
    gui_refresh_timer_apply_fn apply;
    void *ctx;
    uint32_t base_period_ms;
    uint32_t fast_period_ms;
    bool fast_active;
    uint32_t applied_period_ms;
} gui_refresh_scheduler_t;

/**
 * @brief Initialize scheduler state. Caller applies the initial base period
 * with gui_refresh_scheduler_set_base().
 */
void gui_refresh_scheduler_init(gui_refresh_scheduler_t *scheduler,
                                gui_refresh_timer_apply_fn apply,
                                void *ctx,
                                uint32_t base_period_ms,
                                uint32_t fast_period_ms);

uint32_t gui_refresh_scheduler_base_period(const gui_refresh_scheduler_t *scheduler);
uint32_t gui_refresh_scheduler_effective_period(const gui_refresh_scheduler_t *scheduler);
uint32_t gui_refresh_scheduler_applied_period(const gui_refresh_scheduler_t *scheduler);
bool gui_refresh_scheduler_fast_active(const gui_refresh_scheduler_t *scheduler);

/**
 * @brief Update the logical base update period and apply the resulting timer
 * cadence (fast if a pulse is active and base > 0, otherwise base).
 *
 * A base period of 0 suspends updates and clears any transient fast state.
 * Returns ESP_OK only when the timer transition succeeded.
 */
esp_err_t gui_refresh_scheduler_set_base(gui_refresh_scheduler_t *scheduler,
                                         uint32_t base_period_ms);

/**
 * @brief Start/restart transient fast cadence. Fails without waking the
 * display when the base period is 0 (suspended).
 */
esp_err_t gui_refresh_scheduler_begin_fast(gui_refresh_scheduler_t *scheduler);

/**
 * @brief End transient fast cadence and restore the base cadence (or stop the
 * timer when base is 0). No-op when fast cadence is not active.
 */
esp_err_t gui_refresh_scheduler_end_fast(gui_refresh_scheduler_t *scheduler);
