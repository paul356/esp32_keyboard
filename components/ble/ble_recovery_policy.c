/*
 * BLE power and advertising recovery policy.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ble_recovery_policy.h"

#include <string.h>

void ble_power_policy_evaluate(const ble_power_policy_input_t *input,
                               ble_power_policy_plan_t *plan)
{
    if (input == NULL || plan == NULL) {
        return;
    }

    memset(plan, 0, sizeof(*plan));

    /* User disabled BLE: power management must not enable it or tear down unrelated state. */
    if (!input->user_ble_enabled) {
        return;
    }

    if (input->ble_enabled) {
        if (!input->ble_ready) {
            plan->enable_ble = true;
            plan->restart_advertising_on_enable = true;
            plan->adv_slow = input->adv_slow;
            return;
        }

        plan->apply_adv_speed = true;
        plan->adv_slow = input->adv_slow;
        plan->apply_conn_params = true;
        plan->conn_params_fast = input->conn_params_fast;
        return;
    }

    /* Profile wants BLE disabled (battery long idle). */
    if (!input->ble_ready) {
        return;
    }

    if (!input->connections_known || input->active_connections > 0) {
        /* Never tear down active/unknown links; keep them alive with slow params. */
        plan->keep_alive_for_connections = true;
        plan->apply_adv_speed = true;
        plan->adv_slow = true;
        plan->apply_conn_params = true;
        plan->conn_params_fast = false;
        return;
    }

    /* No active connection: deinit is allowed to save power. */
    plan->disable_ble = true;
}

void ble_adv_recovery_init(ble_adv_recovery_state_t *state)
{
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
}

uint32_t ble_adv_retry_delay_ms(uint32_t attempt)
{
    uint32_t delay = BLE_ADV_RETRY_BASE_MS;

    if (attempt <= 1u) {
        return delay;
    }

    uint32_t steps = attempt - 1u;
    if (steps > 16u) {
        steps = 16u; /* Avoid shifting far beyond max before clamping. */
    }

    for (uint32_t i = 0; i < steps; i++) {
        if (delay >= BLE_ADV_RETRY_MAX_MS / 2u) {
            return BLE_ADV_RETRY_MAX_MS;
        }
        delay *= 2u;
    }

    return (delay > BLE_ADV_RETRY_MAX_MS) ? BLE_ADV_RETRY_MAX_MS : delay;
}

bool ble_adv_recovery_request_start(ble_adv_recovery_state_t *state)
{
    if (state == NULL) {
        return false;
    }
    if (state->adv_active || state->start_pending || state->retry_scheduled) {
        return false;
    }

    state->start_pending = true;
    state->generation++;
    return true;
}

static bool schedule_retry(ble_adv_recovery_state_t *state, uint32_t *delay_ms)
{
    if (state->adv_active || state->retry_scheduled) {
        return false;
    }

    uint32_t attempt = state->retry_attempt + 1u;
    if (attempt > BLE_ADV_RETRY_MAX_ATTEMPTS) {
        attempt = BLE_ADV_RETRY_MAX_ATTEMPTS;
    }
    state->retry_attempt = attempt;
    state->retry_scheduled = true;

    if (delay_ms != NULL) {
        *delay_ms = ble_adv_retry_delay_ms(attempt);
    }
    return true;
}

bool ble_adv_recovery_request_retry(ble_adv_recovery_state_t *state,
                                    uint32_t *delay_ms)
{
    if (state == NULL) {
        return false;
    }
    if (state->start_pending) {
        return false;
    }
    return schedule_retry(state, delay_ms);
}

bool ble_adv_recovery_start_failed(ble_adv_recovery_state_t *state,
                                   uint32_t *delay_ms)
{
    if (state == NULL) {
        return false;
    }

    state->start_pending = false;
    state->generation++;
    return schedule_retry(state, delay_ms);
}

bool ble_adv_recovery_timer_expired(ble_adv_recovery_state_t *state)
{
    if (state == NULL || !state->retry_scheduled) {
        return false;
    }

    state->retry_scheduled = false;
    if (state->adv_active || state->start_pending) {
        return false;
    }

    state->start_pending = true;
    state->generation++;
    return true;
}

void ble_adv_recovery_note_active(ble_adv_recovery_state_t *state)
{
    if (state == NULL) {
        return;
    }

    state->adv_active = true;
    state->start_pending = false;
    state->retry_scheduled = false;
    state->retry_attempt = 0;
}

void ble_adv_recovery_note_stopped(ble_adv_recovery_state_t *state)
{
    if (state == NULL) {
        return;
    }

    state->adv_active = false;
    state->start_pending = false;
    state->generation++;
}

void ble_adv_recovery_on_connect(ble_adv_recovery_state_t *state)
{
    if (state == NULL) {
        return;
    }

    state->adv_active = false;
    state->retry_scheduled = false;
    state->retry_attempt = 0;
    state->generation++;
}

void ble_adv_recovery_cancel(ble_adv_recovery_state_t *state)
{
    if (state == NULL) {
        return;
    }

    uint32_t next_generation = state->generation + 1u;
    memset(state, 0, sizeof(*state));
    state->generation = next_generation;
}
