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
    /* Deprecated/unused: connection counts must not block battery long-idle deinit. */
    bool connections_known;
    uint32_t active_connections;
} ble_power_policy_input_t;

typedef struct {
    bool enable_ble;
    bool disable_ble;
    bool keep_alive_for_connections; /* Deprecated: always false. */
    bool restart_advertising_on_enable;
    bool apply_adv_speed;
    bool adv_slow;
    bool apply_conn_params;
    bool conn_params_fast;
} ble_power_policy_plan_t;

/*
 * Evaluate the BLE power profile against the current BLE state.
 *
 * Scenarios:
 * - User disabled BLE: no-op; never enables BLE, restarts advertising, applies
 *   advertising/connection parameters, or deinitializes unrelated state.
 * - USB-powered profiles keep ble_enabled=true, so BLE stays enabled at every
 *   idle level and the requested advertising/connection parameters are applied.
 * - Battery long idle (ble_enabled=false, ble_ready=true): disable_ble=true
 *   unconditionally, regardless of known/unknown or active connection count.
 *   Active links may drop as an expected consequence of the idle power policy.
 * - Battery wake/activity (ble_enabled=true, ble_ready=false): enable_ble and
 *   restart_advertising_on_enable with the profile's advertising speed.
 */
void ble_power_policy_evaluate(const ble_power_policy_input_t *input,
                               ble_power_policy_plan_t *plan);

/* Explicit event-driven advertising/connection lifecycle FSM. */
typedef enum {
    BLE_ADV_STATE_DISABLED = 0,         /* Not initialized or user disabled */
    BLE_ADV_STATE_STOPPED,              /* Initialized + enabled, no op in flight */
    BLE_ADV_STATE_CONFIGURING,          /* ADV data configuration in flight */
    BLE_ADV_STATE_STARTING,             /* Start advertising in flight */
    BLE_ADV_STATE_ADVERTISING,          /* Advertising active */
    BLE_ADV_STATE_RETRY_WAIT,           /* Recovery retry timer armed */
    BLE_ADV_STATE_STOPPING_FOR_RESTART, /* Stop in flight before reconfigure */
    BLE_ADV_STATE_DEINITING,            /* Deinitialized/cancelled; only INIT leaves */
} ble_adv_state_t;

typedef enum {
    BLE_ADV_EVT_INIT = 0,
    BLE_ADV_EVT_REQUEST_START,
    BLE_ADV_EVT_UNEXPECTED_DISCONNECT,
    BLE_ADV_EVT_TIMER_EXPIRED,
    BLE_ADV_EVT_CONFIG_DONE,
    BLE_ADV_EVT_CONFIG_FAIL,
    BLE_ADV_EVT_START_DONE,
    BLE_ADV_EVT_START_FAIL,
    BLE_ADV_EVT_STOP_DONE,
    BLE_ADV_EVT_STOP_FAIL,
    BLE_ADV_EVT_CONNECTED,
    BLE_ADV_EVT_USER_DISABLE,
    BLE_ADV_EVT_DEINIT,
    BLE_ADV_EVT_ADV_SPEED_CHANGED,
} ble_adv_event_t;

#define BLE_ADV_ACTION_NONE                 0u
#define BLE_ADV_ACTION_CONFIGURE_ADV_DATA   (1u << 0)
#define BLE_ADV_ACTION_START_ADVERTISING    (1u << 1)
#define BLE_ADV_ACTION_STOP_ADVERTISING     (1u << 2)
#define BLE_ADV_ACTION_ARM_RETRY_TIMER      (1u << 3)
#define BLE_ADV_ACTION_CANCEL_RETRY_TIMER   (1u << 4)

typedef struct {
    ble_adv_event_t event;
    uint64_t token;    /* Monotonic completion/operation token; ignored by non-async events. */
    bool adv_slow;     /* Desired advertising speed for ADV_SPEED_CHANGED. */
} ble_adv_event_data_t;

typedef struct {
    ble_adv_state_t state;
    /* Monotonic 64-bit token: never reset to 0/1 across wake/reinit; wraps skip 0. */
    uint64_t generation;
    uint32_t retry_attempt;   /* Bounded retry counter (0..MAX_ATTEMPTS) */
    uint32_t retry_delay_ms;  /* Delay scheduled for the current retry */
    bool desired_adv_slow;    /* Requested advertising speed */
    bool applied_adv_slow;    /* Speed captured when advertising start began */
} ble_adv_fsm_t;

/*
 * Advance a monotonic operation generation token. Wraparound from UINT64_MAX
 * skips 0 so a zeroed/uninitialized token can never match a live operation.
 */
uint64_t ble_adv_next_generation(uint64_t token);

/* Reset FSM metadata to DISABLED with generation token 0. */
void ble_adv_fsm_init(ble_adv_fsm_t *fsm);

/*
 * Reset FSM metadata to DISABLED while seeding the monotonic generation
 * counter. Callers must pass the previous session's last generation so wake/
 * reinit never reuses an old token; dispatch BLE_ADV_EVT_INIT to enter STOPPED.
 */
void ble_adv_fsm_init_seeded(ble_adv_fsm_t *fsm, uint64_t generation_seed);

/*
 * Single transition entry point for (state, event) -> next state + actions.
 * Returns a bitmask of BLE_ADV_ACTION_*.
 *
 * Async completion events (CONFIG/START/STOP done/fail and TIMER_EXPIRED) are
 * accepted only when event.token equals fsm->generation; stale tokens are
 * ignored with no state or action change. Generation tokens are monotonic
 * across INIT/DEINIT/wake and never restart at 0/1. CONNECTED while a
 * config/start/stop operation is pending rebinds the expected token to the
 * new generation so that the in-flight operation's completion stays accepted
 * while older completions are rejected.
 *
 * ARM_RETRY_TIMER is emitted only on transitions entering RETRY_WAIT, and
 * leaving RETRY_WAIT always emits CANCEL_RETRY_TIMER. DEINIT/USER_DISABLE move
 * to non-restartable states and cancel pending retries; only INIT leaves them.
 */
uint32_t ble_adv_fsm_dispatch(ble_adv_fsm_t *fsm,
                              const ble_adv_event_data_t *event);

/*
 * Delay in milliseconds for a 1-based retry attempt. The delay doubles on
 * each attempt and is capped at BLE_ADV_RETRY_MAX_MS.
 */
uint32_t ble_adv_retry_delay_ms(uint32_t attempt);

#ifdef __cplusplus
}
#endif

#endif /* BLE_RECOVERY_POLICY_H */
