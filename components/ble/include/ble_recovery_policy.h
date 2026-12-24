/*
 * BLE power and advertising recovery policy.
 *
 * Pure C decision logic shared by the firmware and host unit tests. It has no
 * ESP-IDF dependencies so the policies can be exercised with a system compiler.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef BLE_RECOVERY_POLICY_H
#define BLE_RECOVERY_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bounded exponential backoff for connectable advertising recovery. */
#define BLE_ADV_RETRY_BASE_MS       250u
#define BLE_ADV_RETRY_MAX_MS        30000u
#define BLE_ADV_RETRY_MAX_ATTEMPTS  8u

typedef struct {
    bool user_ble_enabled;      /* Persisted user BLE enable setting */
    bool ble_enabled;           /* Power profile wants BLE enabled */
    bool ble_ready;             /* BLE is currently initialized */
    bool adv_slow;              /* Power profile prefers slow advertising */
    bool conn_params_fast;      /* Power profile prefers fast connection params */
    bool connections_known;     /* active_connections query succeeded */
    uint32_t active_connections;
} ble_power_policy_input_t;

typedef struct {
    bool enable_ble;
    bool disable_ble;
    bool keep_alive_for_connections;
    bool restart_advertising_on_enable;
    bool apply_adv_speed;
    bool adv_slow;
    bool apply_conn_params;
    bool conn_params_fast;
} ble_power_policy_plan_t;

/*
 * Evaluate the BLE power profile against the current BLE state.
 *
 * When the persisted user setting disables BLE, the plan is a no-op: it never
 * enables BLE, restarts advertising, or deinitializes unrelated state.
 *
 * USB profiles keep ble_enabled=true so the plan never deinitializes BLE.
 * On battery long idle, BLE is only disabled once no connection is active and
 * the connection query is valid. If the query failed, the plan fails safe and
 * keeps BLE initialized with the slower advertising/connection parameters.
 */
void ble_power_policy_evaluate(const ble_power_policy_input_t *input,
                               ble_power_policy_plan_t *plan);

typedef struct {
    bool adv_active;          /* Controller confirmed advertising is active */
    bool start_pending;       /* Config/start request is in flight */
    bool retry_scheduled;     /* A retry timer is armed */
    uint32_t retry_attempt;   /* Bounded retry counter (0..MAX_ATTEMPTS) */
    uint32_t generation;      /* Invalidates completions from older operations */
} ble_adv_recovery_state_t;

void ble_adv_recovery_init(ble_adv_recovery_state_t *state);

/*
 * Delay in milliseconds for a 1-based retry attempt. The delay doubles on
 * each attempt and is capped at BLE_ADV_RETRY_MAX_MS.
 */
uint32_t ble_adv_retry_delay_ms(uint32_t attempt);

/*
 * Request an immediate advertising start. Returns false when advertising is
 * already active, already starting, or a retry is already scheduled, so
 * callers cannot issue duplicate esp_ble_gap_start_advertising() calls.
 */
bool ble_adv_recovery_request_start(ble_adv_recovery_state_t *state);

/*
 * Schedule a retry after a disconnect. Returns false if advertising is
 * active/starting or a retry is already scheduled. Attempts are bounded at
 * BLE_ADV_RETRY_MAX_ATTEMPTS and then continue at the capped max delay.
 */
bool ble_adv_recovery_request_retry(ble_adv_recovery_state_t *state,
                                    uint32_t *delay_ms);

/* Advertising start failed after start_pending was set. */
bool ble_adv_recovery_start_failed(ble_adv_recovery_state_t *state,
                                   uint32_t *delay_ms);

/*
 * Retry timer fired. Returns true if the caller should start/config
 * advertising now (state enters start_pending). Returns false for stale or
 * duplicate timer expirations.
 */
bool ble_adv_recovery_timer_expired(ble_adv_recovery_state_t *state);

/* Controller confirmed advertising is active. */
void ble_adv_recovery_note_active(ble_adv_recovery_state_t *state);

/* Controller confirmed advertising stopped. */
void ble_adv_recovery_note_stopped(ble_adv_recovery_state_t *state);

/*
 * A BLE connection completed: cancel retries, reset the backoff counter, and
 * invalidate the advertising generation. An already pending config/start
 * operation remains pending so its completion is not mistaken for a stale one.
 */
void ble_adv_recovery_on_connect(ble_adv_recovery_state_t *state);

/* Cancel all pending work and invalidate the advertising generation, e.g. during BLE deinit. */
void ble_adv_recovery_cancel(ble_adv_recovery_state_t *state);

#ifdef __cplusplus
}
#endif

#endif /* BLE_RECOVERY_POLICY_H */
