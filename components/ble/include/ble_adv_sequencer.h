/*
 * Pure-C BLE advertising/connection sequencer.
 *
 * Wraps the recovery FSM with single-operation launch/completion bookkeeping
 * so the ESP-IDF GAP adapter and host race tests share identical ordering
 * rules for deferred controller actions and synchronous API failures.
 *
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef BLE_ADV_SEQUENCER_H
#define BLE_ADV_SEQUENCER_H

#include <stdbool.h>
#include <stdint.h>

#include "ble_recovery_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BLE_ADV_OP_NONE = 0,
    BLE_ADV_OP_CONFIG,
    BLE_ADV_OP_START,
    BLE_ADV_OP_STOP,
} ble_adv_op_t;

typedef struct {
    ble_adv_fsm_t fsm;

    /* At most one controller operation is pending or in flight. */
    bool deferred_pending;
    ble_adv_op_t deferred_op;
    ble_adv_op_t active_op;
    uint64_t active_op_token; /* Expected FSM token; rebound by CONNECTED. */
    uint64_t active_op_id;    /* Launch identity; not changed by CONNECTED. */
    uint64_t next_op_id;      /* Monotonic seed-derived operation identity. */
} ble_adv_sequencer_t;

/*
 * Reset sequencer/FSM state using a monotonic generation seed. Callers keep
 * the previous session's last generation across deinit/wake and pass it here.
 */
void ble_adv_seq_init(ble_adv_sequencer_t *seq, uint64_t generation_seed);

/*
 * Dispatch a non-completion lifecycle/control event through the FSM and record
 * any controller action as one deferred pending operation. Returns the FSM
 * action bitmask. CONNECTED rebinds a pending in-flight op token internally.
 */
uint32_t ble_adv_seq_event(ble_adv_sequencer_t *seq,
                           const ble_adv_event_data_t *event);

/*
 * Retry timer expiry: accepted only while RETRY_WAIT and when retry_token
 * matches the current generation. Returns actions (zero when stale).
 */
uint32_t ble_adv_seq_retry_expired(ble_adv_sequencer_t *seq,
                                   uint64_t retry_token);

/*
 * Atomically claim the pending deferred controller operation. Returns false
 * when nothing is pending, another operation is already active, or the FSM is
 * not in the matching operation state. A second claim is always a no-op.
 */
bool ble_adv_seq_take_deferred_op(ble_adv_sequencer_t *seq,
                                  ble_adv_op_t *op,
                                  uint64_t *op_token,
                                  uint64_t *op_id);

/*
 * Synchronous controller API failure after a deferred op was launched. The
 * launch identity (op_id) must still belong to the active operation, but the
 * failure is dispatched with the FSM's *current* generation token so a
 * CONNECTED event that rebound the token during the API call is accepted.
 * Returns false and no actions for stale/terminal/mismatched operations.
 */
bool ble_adv_seq_sync_fail(ble_adv_sequencer_t *seq,
                           ble_adv_op_t op,
                           uint64_t op_id,
                           uint32_t *actions);

/*
 * Completion event from the GAP callback for the active operation. Accepted
 * only when the active op and rebind token still match the FSM state; stale
 * completions are ignored with no actions.
 */
bool ble_adv_seq_async_done(ble_adv_sequencer_t *seq,
                            ble_adv_op_t op,
                            bool ok,
                            uint32_t *actions);

bool ble_adv_seq_deferred_pending(const ble_adv_sequencer_t *seq);
bool ble_adv_seq_has_active_op(const ble_adv_sequencer_t *seq);

#ifdef __cplusplus
}
#endif

#endif /* BLE_ADV_SEQUENCER_H */
