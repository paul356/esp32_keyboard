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

    /* Profile wants BLE disabled (battery long idle): deinit unconditionally. */
    if (!input->ble_ready) {
        return;
    }

    plan->disable_ble = true;
}

uint64_t ble_adv_next_generation(uint64_t token)
{
    token++;
    if (token == 0u) {
        token = 1u; /* Wrap skips 0 so zeroed/stale tokens never match. */
    }
    return token;
}

void ble_adv_fsm_init_seeded(ble_adv_fsm_t *fsm, uint64_t generation_seed)
{
    if (fsm == NULL) {
        return;
    }
    memset(fsm, 0, sizeof(*fsm));
    fsm->state = BLE_ADV_STATE_DISABLED;
    fsm->generation = generation_seed;
}

void ble_adv_fsm_init(ble_adv_fsm_t *fsm)
{
    ble_adv_fsm_init_seeded(fsm, 0u);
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

static bool ble_adv_state_is_active(ble_adv_state_t state)
{
    return state != BLE_ADV_STATE_DISABLED && state != BLE_ADV_STATE_DEINITING;
}

static void ble_adv_enter_retry(ble_adv_fsm_t *fsm, uint32_t *actions)
{
    uint32_t attempt = fsm->retry_attempt + 1u;
    if (attempt > BLE_ADV_RETRY_MAX_ATTEMPTS) {
        attempt = BLE_ADV_RETRY_MAX_ATTEMPTS;
    }
    fsm->retry_attempt = attempt;
    fsm->retry_delay_ms = ble_adv_retry_delay_ms(attempt);
    fsm->state = BLE_ADV_STATE_RETRY_WAIT;
    fsm->generation = ble_adv_next_generation(fsm->generation);
    *actions |= BLE_ADV_ACTION_ARM_RETRY_TIMER;
}

static void ble_adv_begin_config(ble_adv_fsm_t *fsm, uint32_t *actions)
{
    fsm->state = BLE_ADV_STATE_CONFIGURING;
    fsm->generation = ble_adv_next_generation(fsm->generation);
    *actions |= BLE_ADV_ACTION_CONFIGURE_ADV_DATA;
}

static void ble_adv_begin_start(ble_adv_fsm_t *fsm, uint32_t *actions)
{
    fsm->state = BLE_ADV_STATE_STARTING;
    fsm->applied_adv_slow = fsm->desired_adv_slow;
    fsm->generation = ble_adv_next_generation(fsm->generation);
    *actions |= BLE_ADV_ACTION_START_ADVERTISING;
}

static void ble_adv_reset_cancelled(ble_adv_fsm_t *fsm, uint32_t *actions)
{
    fsm->retry_attempt = 0;
    fsm->retry_delay_ms = 0;
    fsm->desired_adv_slow = false;
    fsm->applied_adv_slow = false;
    fsm->generation = ble_adv_next_generation(fsm->generation);
    *actions |= BLE_ADV_ACTION_CANCEL_RETRY_TIMER;
}

static void ble_adv_clear_retry(ble_adv_fsm_t *fsm)
{
    fsm->retry_attempt = 0;
    fsm->retry_delay_ms = 0;
}

uint32_t ble_adv_fsm_dispatch(ble_adv_fsm_t *fsm,
                              const ble_adv_event_data_t *event)
{
    if (fsm == NULL || event == NULL) {
        return BLE_ADV_ACTION_NONE;
    }

    uint32_t actions = BLE_ADV_ACTION_NONE;
    ble_adv_state_t previous = fsm->state;

    switch (event->event) {
    case BLE_ADV_EVT_INIT:
        fsm->state = BLE_ADV_STATE_STOPPED;
        ble_adv_reset_cancelled(fsm, &actions);
        return actions;
    case BLE_ADV_EVT_DEINIT:
        if (!ble_adv_state_is_active(previous)) {
            return BLE_ADV_ACTION_NONE;
        }
        fsm->state = BLE_ADV_STATE_DEINITING;
        ble_adv_reset_cancelled(fsm, &actions);
        return actions;
    case BLE_ADV_EVT_USER_DISABLE:
        if (!ble_adv_state_is_active(previous)) {
            return BLE_ADV_ACTION_NONE;
        }
        fsm->state = BLE_ADV_STATE_DISABLED;
        ble_adv_reset_cancelled(fsm, &actions);
        return actions;
    case BLE_ADV_EVT_ADV_SPEED_CHANGED:
        if (!ble_adv_state_is_active(previous)) {
            return BLE_ADV_ACTION_NONE;
        }
        if (event->adv_slow == fsm->desired_adv_slow) {
            return BLE_ADV_ACTION_NONE;
        }
        fsm->desired_adv_slow = event->adv_slow;
        if (previous == BLE_ADV_STATE_ADVERTISING) {
            fsm->state = BLE_ADV_STATE_STOPPING_FOR_RESTART;
            fsm->generation = ble_adv_next_generation(fsm->generation);
            return BLE_ADV_ACTION_STOP_ADVERTISING;
        }
        return BLE_ADV_ACTION_NONE;
    default:
        break;
    }

    if (!ble_adv_state_is_active(previous)) {
        return BLE_ADV_ACTION_NONE;
    }

    switch (previous) {
    case BLE_ADV_STATE_STOPPED:
        if (event->event == BLE_ADV_EVT_REQUEST_START) {
            ble_adv_begin_config(fsm, &actions);
        } else if (event->event == BLE_ADV_EVT_UNEXPECTED_DISCONNECT) {
            ble_adv_enter_retry(fsm, &actions);
        } else if (event->event == BLE_ADV_EVT_CONNECTED) {
            ble_adv_clear_retry(fsm);
            ble_adv_begin_config(fsm, &actions);
        }
        break;

    case BLE_ADV_STATE_CONFIGURING:
        if (event->event == BLE_ADV_EVT_CONNECTED) {
            ble_adv_clear_retry(fsm);
            fsm->generation = ble_adv_next_generation(fsm->generation); /* Rebind pending config completion. */
        } else if (event->event == BLE_ADV_EVT_CONFIG_DONE) {
            if (event->token == fsm->generation) {
                ble_adv_begin_start(fsm, &actions);
            }
        } else if (event->event == BLE_ADV_EVT_CONFIG_FAIL) {
            if (event->token == fsm->generation) {
                ble_adv_enter_retry(fsm, &actions);
            }
        }
        break;

    case BLE_ADV_STATE_STARTING:
        if (event->event == BLE_ADV_EVT_CONNECTED) {
            ble_adv_clear_retry(fsm);
            fsm->generation = ble_adv_next_generation(fsm->generation); /* Rebind pending start completion. */
        } else if (event->event == BLE_ADV_EVT_START_DONE) {
            if (event->token == fsm->generation) {
                ble_adv_clear_retry(fsm);
                if (fsm->desired_adv_slow != fsm->applied_adv_slow) {
                    fsm->state = BLE_ADV_STATE_STOPPING_FOR_RESTART;
                    fsm->generation = ble_adv_next_generation(fsm->generation);
                    actions |= BLE_ADV_ACTION_STOP_ADVERTISING;
                } else {
                    fsm->state = BLE_ADV_STATE_ADVERTISING;
                }
            }
        } else if (event->event == BLE_ADV_EVT_START_FAIL) {
            if (event->token == fsm->generation) {
                ble_adv_enter_retry(fsm, &actions);
            }
        }
        break;

    case BLE_ADV_STATE_ADVERTISING:
        if (event->event == BLE_ADV_EVT_CONNECTED) {
            ble_adv_clear_retry(fsm);
            ble_adv_begin_config(fsm, &actions);
        }
        break;

    case BLE_ADV_STATE_RETRY_WAIT:
        if (event->event == BLE_ADV_EVT_TIMER_EXPIRED) {
            if (event->token == fsm->generation) {
                ble_adv_begin_config(fsm, &actions);
            }
        } else if (event->event == BLE_ADV_EVT_CONNECTED) {
            ble_adv_clear_retry(fsm);
            ble_adv_begin_config(fsm, &actions);
        }
        break;

    case BLE_ADV_STATE_STOPPING_FOR_RESTART:
        if (event->event == BLE_ADV_EVT_CONNECTED) {
            ble_adv_clear_retry(fsm);
            fsm->generation = ble_adv_next_generation(fsm->generation); /* Rebind pending stop completion. */
        } else if (event->event == BLE_ADV_EVT_STOP_DONE ||
                   event->event == BLE_ADV_EVT_STOP_FAIL) {
            if (event->token == fsm->generation) {
                ble_adv_begin_config(fsm, &actions);
            }
        }
        break;

    case BLE_ADV_STATE_DISABLED:
    case BLE_ADV_STATE_DEINITING:
        break;
    }

    if (previous == BLE_ADV_STATE_RETRY_WAIT &&
        fsm->state != BLE_ADV_STATE_RETRY_WAIT) {
        actions |= BLE_ADV_ACTION_CANCEL_RETRY_TIMER;
    }

    return actions;
}
