/*
 * Pure-C BLE advertising/connection sequencer.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ble_adv_sequencer.h"

#include <string.h>

#define BLE_ADV_CTRL_ACTIONS (BLE_ADV_ACTION_CONFIGURE_ADV_DATA | \
                              BLE_ADV_ACTION_START_ADVERTISING |  \
                              BLE_ADV_ACTION_STOP_ADVERTISING)

static bool ble_adv_state_has_controller_op(ble_adv_state_t state)
{
    return state == BLE_ADV_STATE_CONFIGURING ||
           state == BLE_ADV_STATE_STARTING ||
           state == BLE_ADV_STATE_STOPPING_FOR_RESTART;
}

static ble_adv_state_t ble_adv_state_for_op(ble_adv_op_t op)
{
    switch (op) {
    case BLE_ADV_OP_CONFIG:
        return BLE_ADV_STATE_CONFIGURING;
    case BLE_ADV_OP_START:
        return BLE_ADV_STATE_STARTING;
    case BLE_ADV_OP_STOP:
        return BLE_ADV_STATE_STOPPING_FOR_RESTART;
    case BLE_ADV_OP_NONE:
    default:
        return BLE_ADV_STATE_DISABLED;
    }
}

static void ble_adv_seq_clear_op(ble_adv_sequencer_t *seq)
{
    seq->deferred_pending = false;
    seq->deferred_op = BLE_ADV_OP_NONE;
    seq->active_op = BLE_ADV_OP_NONE;
    seq->active_op_token = 0;
    seq->active_op_id = 0;
}

static void ble_adv_seq_record_actions(ble_adv_sequencer_t *seq,
                                       uint32_t actions)
{
    uint32_t ctrl = actions & BLE_ADV_CTRL_ACTIONS;
    if (ctrl == BLE_ADV_ACTION_CONFIGURE_ADV_DATA) {
        seq->deferred_pending = true;
        seq->deferred_op = BLE_ADV_OP_CONFIG;
    } else if (ctrl == BLE_ADV_ACTION_START_ADVERTISING) {
        seq->deferred_pending = true;
        seq->deferred_op = BLE_ADV_OP_START;
    } else if (ctrl == BLE_ADV_ACTION_STOP_ADVERTISING) {
        seq->deferred_pending = true;
        seq->deferred_op = BLE_ADV_OP_STOP;
    }
}

static void ble_adv_seq_finish_lifecycle(ble_adv_sequencer_t *seq,
                                         ble_adv_event_t event)
{
    if (event == BLE_ADV_EVT_INIT ||
        event == BLE_ADV_EVT_DEINIT ||
        event == BLE_ADV_EVT_USER_DISABLE) {
        ble_adv_seq_clear_op(seq);
    }
}

void ble_adv_seq_init(ble_adv_sequencer_t *seq, uint64_t generation_seed)
{
    if (seq == NULL) {
        return;
    }
    memset(seq, 0, sizeof(*seq));
    ble_adv_fsm_init_seeded(&seq->fsm, generation_seed);
    seq->next_op_id = generation_seed;
}

uint32_t ble_adv_seq_event(ble_adv_sequencer_t *seq,
                           const ble_adv_event_data_t *event)
{
    if (seq == NULL || event == NULL) {
        return BLE_ADV_ACTION_NONE;
    }

    uint32_t actions = ble_adv_fsm_dispatch(&seq->fsm, event);
    ble_adv_seq_finish_lifecycle(seq, event->event);
    ble_adv_seq_record_actions(seq, actions);

    if (event->event == BLE_ADV_EVT_CONNECTED &&
        seq->active_op != BLE_ADV_OP_NONE &&
        ble_adv_state_has_controller_op(seq->fsm.state)) {
        /* CONNECTED rebinds the in-flight completion token. */
        seq->active_op_token = seq->fsm.generation;
    }

    return actions;
}

uint32_t ble_adv_seq_retry_expired(ble_adv_sequencer_t *seq,
                                   uint64_t retry_token)
{
    if (seq == NULL || retry_token == 0u) {
        return BLE_ADV_ACTION_NONE;
    }
    if (seq->fsm.state != BLE_ADV_STATE_RETRY_WAIT ||
        retry_token != seq->fsm.generation) {
        return BLE_ADV_ACTION_NONE;
    }

    ble_adv_event_data_t ev = {
        .event = BLE_ADV_EVT_TIMER_EXPIRED,
        .token = retry_token,
        .adv_slow = false,
    };
    uint32_t actions = ble_adv_fsm_dispatch(&seq->fsm, &ev);
    ble_adv_seq_record_actions(seq, actions);
    return actions;
}

bool ble_adv_seq_take_deferred_op(ble_adv_sequencer_t *seq,
                                  ble_adv_op_t *op,
                                  uint64_t *op_token,
                                  uint64_t *op_id)
{
    if (seq == NULL || op == NULL || op_token == NULL || op_id == NULL) {
        return false;
    }
    *op = BLE_ADV_OP_NONE;
    *op_token = 0;
    *op_id = 0;

    if (!seq->deferred_pending || seq->deferred_op == BLE_ADV_OP_NONE) {
        return false;
    }
    if (seq->active_op != BLE_ADV_OP_NONE) {
        /* At most one in-flight controller op may exist. */
        return false;
    }
    if (ble_adv_state_for_op(seq->deferred_op) != seq->fsm.state) {
        seq->deferred_pending = false;
        seq->deferred_op = BLE_ADV_OP_NONE;
        return false;
    }

    ble_adv_op_t claimed = seq->deferred_op;
    seq->deferred_pending = false;
    seq->deferred_op = BLE_ADV_OP_NONE;
    seq->active_op = claimed;
    seq->active_op_token = seq->fsm.generation;
    seq->next_op_id = ble_adv_next_generation(seq->next_op_id);
    seq->active_op_id = seq->next_op_id;

    *op = claimed;
    *op_token = seq->active_op_token;
    *op_id = seq->active_op_id;
    return true;
}

bool ble_adv_seq_sync_fail(ble_adv_sequencer_t *seq,
                           ble_adv_op_t op,
                           uint64_t op_id,
                           uint32_t *actions)
{
    if (actions != NULL) {
        *actions = BLE_ADV_ACTION_NONE;
    }
    if (seq == NULL || op == BLE_ADV_OP_NONE || op_id == 0u) {
        return false;
    }
    if (seq->active_op != op || seq->active_op_id != op_id) {
        return false;
    }
    if (ble_adv_state_for_op(op) != seq->fsm.state) {
        return false;
    }

    ble_adv_event_t fail_event;
    switch (op) {
    case BLE_ADV_OP_CONFIG:
        fail_event = BLE_ADV_EVT_CONFIG_FAIL;
        break;
    case BLE_ADV_OP_START:
        fail_event = BLE_ADV_EVT_START_FAIL;
        break;
    case BLE_ADV_OP_STOP:
        fail_event = BLE_ADV_EVT_STOP_FAIL;
        break;
    case BLE_ADV_OP_NONE:
    default:
        return false;
    }

    /* Use the current (possibly CONNECTED-rebound) generation token. */
    ble_adv_event_data_t ev = {
        .event = fail_event,
        .token = seq->fsm.generation,
        .adv_slow = false,
    };
    uint32_t result = ble_adv_fsm_dispatch(&seq->fsm, &ev);
    seq->active_op = BLE_ADV_OP_NONE;
    seq->active_op_token = 0;
    seq->active_op_id = 0;
    ble_adv_seq_record_actions(seq, result);

    if (actions != NULL) {
        *actions = result;
    }
    return true;
}

bool ble_adv_seq_async_done(ble_adv_sequencer_t *seq,
                            ble_adv_op_t op,
                            bool ok,
                            uint32_t *actions)
{
    if (actions != NULL) {
        *actions = BLE_ADV_ACTION_NONE;
    }
    if (seq == NULL || op == BLE_ADV_OP_NONE) {
        return false;
    }
    if (seq->active_op != op) {
        return false;
    }
    if (ble_adv_state_for_op(op) != seq->fsm.state) {
        return false;
    }
    if (seq->active_op_token == 0u ||
        seq->active_op_token != seq->fsm.generation) {
        return false;
    }

    ble_adv_event_t done_event;
    switch (op) {
    case BLE_ADV_OP_CONFIG:
        done_event = ok ? BLE_ADV_EVT_CONFIG_DONE : BLE_ADV_EVT_CONFIG_FAIL;
        break;
    case BLE_ADV_OP_START:
        done_event = ok ? BLE_ADV_EVT_START_DONE : BLE_ADV_EVT_START_FAIL;
        break;
    case BLE_ADV_OP_STOP:
        done_event = ok ? BLE_ADV_EVT_STOP_DONE : BLE_ADV_EVT_STOP_FAIL;
        break;
    case BLE_ADV_OP_NONE:
    default:
        return false;
    }

    ble_adv_event_data_t ev = {
        .event = done_event,
        .token = seq->active_op_token,
        .adv_slow = false,
    };
    uint32_t result = ble_adv_fsm_dispatch(&seq->fsm, &ev);
    seq->active_op = BLE_ADV_OP_NONE;
    seq->active_op_token = 0;
    seq->active_op_id = 0;
    ble_adv_seq_record_actions(seq, result);

    if (actions != NULL) {
        *actions = result;
    }
    return true;
}

bool ble_adv_seq_deferred_pending(const ble_adv_sequencer_t *seq)
{
    return seq != NULL && seq->deferred_pending;
}

bool ble_adv_seq_has_active_op(const ble_adv_sequencer_t *seq)
{
    return seq != NULL && seq->active_op != BLE_ADV_OP_NONE;
}
