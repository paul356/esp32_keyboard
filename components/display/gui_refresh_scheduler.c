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

#include <stddef.h>
#include "gui_refresh_scheduler.h"

static uint32_t gui_refresh_scheduler_effective(const gui_refresh_scheduler_t *scheduler)
{
    if (!scheduler || scheduler->base_period_ms == 0) {
        return 0;
    }
    if (scheduler->fast_active &&
        scheduler->fast_period_ms > 0 &&
        scheduler->fast_period_ms < scheduler->base_period_ms) {
        return scheduler->fast_period_ms;
    }
    return scheduler->base_period_ms;
}

static esp_err_t gui_refresh_scheduler_apply(gui_refresh_scheduler_t *scheduler,
                                             uint32_t period_ms)
{
    if (!scheduler) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!scheduler->apply) {
        scheduler->applied_period_ms = period_ms;
        return ESP_OK;
    }
    esp_err_t err = scheduler->apply(scheduler->ctx, period_ms);
    if (err == ESP_OK) {
        scheduler->applied_period_ms = period_ms;
    }
    return err;
}

static esp_err_t gui_refresh_scheduler_transition(gui_refresh_scheduler_t *scheduler,
                                                  uint32_t base_period_ms,
                                                  bool fast_active)
{
    uint32_t old_base = scheduler->base_period_ms;
    bool old_fast = scheduler->fast_active;
    uint32_t old_applied = scheduler->applied_period_ms;

    scheduler->base_period_ms = base_period_ms;
    scheduler->fast_active = fast_active;
    uint32_t new_period = gui_refresh_scheduler_effective(scheduler);
    esp_err_t err = gui_refresh_scheduler_apply(scheduler, new_period);
    if (err == ESP_OK) {
        return ESP_OK;
    }

    /* Restore logical state first, then put the hardware timer back on the
     * last applied period (0 means stopped/suspended). */
    scheduler->base_period_ms = old_base;
    scheduler->fast_active = old_fast;
    esp_err_t rollback_err = gui_refresh_scheduler_apply(scheduler, old_applied);
    if (rollback_err != ESP_OK) {
        /* Hardware state is no longer known to be running. Never claim the
         * new or previous period was applied, and do not claim a pulse is
         * active when the timer may be stopped. */
        scheduler->applied_period_ms = 0;
        scheduler->fast_active = false;
    }
    return err;
}

void gui_refresh_scheduler_init(gui_refresh_scheduler_t *scheduler,
                                gui_refresh_timer_apply_fn apply,
                                void *ctx,
                                uint32_t base_period_ms,
                                uint32_t fast_period_ms)
{
    if (!scheduler) {
        return;
    }
    scheduler->apply = apply;
    scheduler->ctx = ctx;
    scheduler->base_period_ms = base_period_ms;
    scheduler->fast_period_ms = fast_period_ms;
    scheduler->fast_active = false;
    scheduler->applied_period_ms = 0;
}

uint32_t gui_refresh_scheduler_base_period(const gui_refresh_scheduler_t *scheduler)
{
    return scheduler ? scheduler->base_period_ms : 0;
}

uint32_t gui_refresh_scheduler_effective_period(const gui_refresh_scheduler_t *scheduler)
{
    return gui_refresh_scheduler_effective(scheduler);
}

uint32_t gui_refresh_scheduler_applied_period(const gui_refresh_scheduler_t *scheduler)
{
    return scheduler ? scheduler->applied_period_ms : 0;
}

bool gui_refresh_scheduler_fast_active(const gui_refresh_scheduler_t *scheduler)
{
    return scheduler && scheduler->fast_active;
}

esp_err_t gui_refresh_scheduler_set_base(gui_refresh_scheduler_t *scheduler,
                                         uint32_t base_period_ms)
{
    if (!scheduler) {
        return ESP_ERR_INVALID_ARG;
    }
    bool new_fast = base_period_ms == 0 ? false : scheduler->fast_active;
    return gui_refresh_scheduler_transition(scheduler, base_period_ms, new_fast);
}

esp_err_t gui_refresh_scheduler_begin_fast(gui_refresh_scheduler_t *scheduler)
{
    if (!scheduler) {
        return ESP_ERR_INVALID_ARG;
    }
    if (scheduler->base_period_ms == 0) {
        scheduler->fast_active = false;
        return ESP_ERR_INVALID_STATE;
    }
    return gui_refresh_scheduler_transition(scheduler,
                                            scheduler->base_period_ms, true);
}

esp_err_t gui_refresh_scheduler_end_fast(gui_refresh_scheduler_t *scheduler)
{
    if (!scheduler) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!scheduler->fast_active) {
        return ESP_OK;
    }
    return gui_refresh_scheduler_transition(scheduler,
                                            scheduler->base_period_ms, false);
}
