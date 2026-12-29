#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>

#include "ble_adv_sequencer.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static uint32_t seq_event(ble_adv_sequencer_t *seq, ble_adv_event_t event,
                          uint64_t token, bool slow)
{
    ble_adv_event_data_t ev = {
        .event = event,
        .token = token,
        .adv_slow = slow,
    };
    return ble_adv_seq_event(seq, &ev);
}

static ble_adv_sequencer_t make_ready(void)
{
    ble_adv_sequencer_t seq;
    ble_adv_seq_init(&seq, 0);
    CHECK(seq_event(&seq, BLE_ADV_EVT_INIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(seq.fsm.state == BLE_ADV_STATE_STOPPED);
    return seq;
}

static void take_expect(ble_adv_sequencer_t *seq, ble_adv_op_t expected,
                        uint64_t *op_id, uint64_t *op_token)
{
    ble_adv_op_t op = BLE_ADV_OP_NONE;
    uint64_t token = 0;
    uint64_t id = 0;
    CHECK(ble_adv_seq_take_deferred_op(seq, &op, &token, &id));
    CHECK(op == expected);
    CHECK(id != 0);
    CHECK(token == seq->fsm.generation);
    CHECK(seq->active_op == expected);
    CHECK(seq->active_op_id == id);
    CHECK(!seq->deferred_pending);
    if (op_id != NULL) {
        *op_id = id;
    }
    if (op_token != NULL) {
        *op_token = token;
    }
}

static void complete_ok(ble_adv_sequencer_t *seq, ble_adv_op_t op)
{
    uint32_t actions = 0xFFFFFFFFu;
    CHECK(ble_adv_seq_async_done(seq, op, true, &actions));
    CHECK(seq->active_op == BLE_ADV_OP_NONE);
}

static void drive_to_advertising(ble_adv_sequencer_t *seq, bool slow)
{
    if (slow) {
        (void)seq_event(seq, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true);
    }
    CHECK(seq_event(seq, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    take_expect(seq, BLE_ADV_OP_CONFIG, NULL, NULL);
    complete_ok(seq, BLE_ADV_OP_CONFIG);
    CHECK(seq->fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(seq->deferred_pending);
    take_expect(seq, BLE_ADV_OP_START, NULL, NULL);
    if (seq->fsm.desired_adv_slow != seq->fsm.applied_adv_slow) {
        /* Not expected: START_DONE applies the desired speed. */
        CHECK(seq->fsm.desired_adv_slow == seq->fsm.applied_adv_slow);
    }
    complete_ok(seq, BLE_ADV_OP_START);
    CHECK(seq->fsm.state == BLE_ADV_STATE_ADVERTISING);
}

static void test_sync_failure_after_connected_rebind(void)
{
    /* CONFIG sync failure after CONNECTED rebound the generation token. */
    ble_adv_sequencer_t seq = make_ready();
    CHECK(seq_event(&seq, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    uint64_t op_id = 0;
    uint64_t launch_token = 0;
    take_expect(&seq, BLE_ADV_OP_CONFIG, &op_id, &launch_token);

    CHECK(seq_event(&seq, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_CONFIGURING);
    uint64_t rebound_token = seq.fsm.generation;
    CHECK(rebound_token != launch_token);
    CHECK(seq.active_op == BLE_ADV_OP_CONFIG);
    CHECK(seq.active_op_id == op_id);
    CHECK(seq.active_op_token == rebound_token);

    uint32_t actions = 0;
    CHECK(ble_adv_seq_sync_fail(&seq, BLE_ADV_OP_CONFIG, op_id, &actions));
    CHECK(actions == BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(seq.fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    CHECK(seq.fsm.retry_attempt == 1);
    CHECK(seq.fsm.retry_delay_ms == 250);
    CHECK(seq.active_op == BLE_ADV_OP_NONE);
    CHECK(!seq.deferred_pending);

    /* Duplicate/old failure identity is ignored and cannot corrupt retry state. */
    actions = 0xFFFFFFFFu;
    CHECK(!ble_adv_seq_sync_fail(&seq, BLE_ADV_OP_CONFIG, op_id, &actions));
    CHECK(actions == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    CHECK(seq.fsm.retry_attempt == 1);

    /* Retrying eventually launches asynchronously (no stuck state). */
    actions = ble_adv_seq_retry_expired(&seq, seq.fsm.generation);
    CHECK(actions == (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
                      BLE_ADV_ACTION_CANCEL_RETRY_TIMER));
    CHECK(seq.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(seq.deferred_pending);
    take_expect(&seq, BLE_ADV_OP_CONFIG, NULL, NULL);
    complete_ok(&seq, BLE_ADV_OP_CONFIG);
    CHECK(seq.fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(seq.deferred_pending);

    /* START sync failure after CONNECTED rebound. */
    take_expect(&seq, BLE_ADV_OP_START, &op_id, &launch_token);
    CHECK(seq_event(&seq, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(seq.active_op == BLE_ADV_OP_START);
    CHECK(seq.active_op_token == seq.fsm.generation);
    CHECK(seq.active_op_token != launch_token);
    actions = 0;
    CHECK(ble_adv_seq_sync_fail(&seq, BLE_ADV_OP_START, op_id, &actions));
    CHECK(actions == BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(seq.fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    CHECK(seq.active_op == BLE_ADV_OP_NONE);

    /* STOP sync failure after CONNECTED rebind reconfigure instead of sticking. */
    ble_adv_sequencer_t adv = make_ready();
    drive_to_advertising(&adv, false);
    CHECK(seq_event(&adv, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) ==
          BLE_ADV_ACTION_STOP_ADVERTISING);
    CHECK(adv.fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(adv.deferred_pending);
    take_expect(&adv, BLE_ADV_OP_STOP, &op_id, &launch_token);
    CHECK(seq_event(&adv, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(adv.fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(adv.active_op == BLE_ADV_OP_STOP);
    CHECK(adv.active_op_token == adv.fsm.generation);
    CHECK(adv.active_op_token != launch_token);
    actions = 0;
    CHECK(ble_adv_seq_sync_fail(&adv, BLE_ADV_OP_STOP, op_id, &actions));
    CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(adv.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(adv.deferred_pending);
    CHECK(adv.active_op == BLE_ADV_OP_NONE);
    take_expect(&adv, BLE_ADV_OP_CONFIG, NULL, NULL);
    complete_ok(&adv, BLE_ADV_OP_CONFIG);
    take_expect(&adv, BLE_ADV_OP_START, NULL, NULL);
    complete_ok(&adv, BLE_ADV_OP_START);
    CHECK(adv.fsm.state == BLE_ADV_STATE_ADVERTISING);
    CHECK(adv.fsm.applied_adv_slow);

    printf("PASS sync failure after CONNECTED token rebind (CONFIG/START/STOP)\n");
}

static void test_sync_failure_stale_and_terminal_guards(void)
{
    ble_adv_sequencer_t seq = make_ready();
    CHECK(seq_event(&seq, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    uint64_t config_id = 0;
    take_expect(&seq, BLE_ADV_OP_CONFIG, &config_id, NULL);

    /* Complete CONFIG and launch START (new operation identity). */
    complete_ok(&seq, BLE_ADV_OP_CONFIG);
    take_expect(&seq, BLE_ADV_OP_START, NULL, NULL);

    /* Delayed failure for the earlier CONFIG op must not corrupt STARTING. */
    uint32_t actions = 0xFFFFFFFFu;
    CHECK(!ble_adv_seq_sync_fail(&seq, BLE_ADV_OP_CONFIG, config_id, &actions));
    CHECK(actions == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(seq.active_op == BLE_ADV_OP_START);

    /* Terminal deinit clears active/pending; stale completions ignored. */
    CHECK(seq_event(&seq, BLE_ADV_EVT_DEINIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(seq.fsm.state == BLE_ADV_STATE_DEINITING);
    CHECK(seq.active_op == BLE_ADV_OP_NONE);
    CHECK(!seq.deferred_pending);

    actions = 0xFFFFFFFFu;
    CHECK(!ble_adv_seq_sync_fail(&seq, BLE_ADV_OP_START, seq.active_op_id, &actions));
    CHECK(actions == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_DEINITING);
    actions = 0xFFFFFFFFu;
    CHECK(!ble_adv_seq_async_done(&seq, BLE_ADV_OP_START, true, &actions));
    CHECK(actions == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_DEINITING);

    /* Deinit while deferred action pending: cannot be claimed/launched. */
    ble_adv_sequencer_t pending = make_ready();
    CHECK(seq_event(&pending, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(pending.deferred_pending);
    CHECK(seq_event(&pending, BLE_ADV_EVT_DEINIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(!pending.deferred_pending);
    ble_adv_op_t op = BLE_ADV_OP_CONFIG;
    uint64_t token = 0;
    uint64_t id = 0;
    CHECK(!ble_adv_seq_take_deferred_op(&pending, &op, &token, &id));
    CHECK(pending.fsm.state == BLE_ADV_STATE_DEINITING);

    /* User-disable behaves like a terminal cancel too. */
    ble_adv_sequencer_t disabled = make_ready();
    CHECK(seq_event(&disabled, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) ==
          BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(seq_event(&disabled, BLE_ADV_EVT_USER_DISABLE, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(disabled.fsm.state == BLE_ADV_STATE_DISABLED);
    CHECK(ble_adv_seq_retry_expired(&disabled, disabled.fsm.generation) == 0);

    printf("PASS stale sync failure and terminal deinit/user-disable guards\n");
}

static void test_retry_timer_vs_connected_orderings(void)
{
    /* Ordering A: CONNECTED wins the lock before retry callback; retry is stale. */
    ble_adv_sequencer_t seq = make_ready();
    CHECK(seq_event(&seq, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) ==
          BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(seq.fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    uint64_t retry_token = seq.fsm.generation;

    CHECK(seq_event(&seq, BLE_ADV_EVT_CONNECTED, 0, false) ==
          (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
           BLE_ADV_ACTION_CANCEL_RETRY_TIMER));
    CHECK(seq.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(seq.deferred_pending);
    CHECK(!seq.active_op);

    /* Retry callback now runs with the old captured token: no-op. */
    CHECK(ble_adv_seq_retry_expired(&seq, retry_token) == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(seq.fsm.retry_attempt == 0);

    /* Exactly one CONFIG launch despite both connect and retry callback race. */
    take_expect(&seq, BLE_ADV_OP_CONFIG, NULL, NULL);
    ble_adv_op_t op = BLE_ADV_OP_CONFIG;
    uint64_t token = 0;
    uint64_t id = 0;
    CHECK(!ble_adv_seq_take_deferred_op(&seq, &op, &token, &id));
    complete_ok(&seq, BLE_ADV_OP_CONFIG);
    take_expect(&seq, BLE_ADV_OP_START, NULL, NULL);
    complete_ok(&seq, BLE_ADV_OP_START);
    CHECK(seq.fsm.state == BLE_ADV_STATE_ADVERTISING);

    /* Ordering B: retry callback wins lock; CONNECTED then rebinds pending op. */
    ble_adv_sequencer_t seq2 = make_ready();
    CHECK(seq_event(&seq2, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) ==
          BLE_ADV_ACTION_ARM_RETRY_TIMER);
    retry_token = seq2.fsm.generation;
    uint32_t actions = ble_adv_seq_retry_expired(&seq2, retry_token);
    CHECK(actions == (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
                      BLE_ADV_ACTION_CANCEL_RETRY_TIMER));
    CHECK(seq2.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(seq2.deferred_pending);
    CHECK(!seq2.active_op);
    uint64_t before_connect_gen = seq2.fsm.generation;

    CHECK(seq_event(&seq2, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(seq2.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(seq2.fsm.generation > before_connect_gen);
    CHECK(seq2.deferred_pending);
    CHECK(!seq2.active_op);
    /* Duplicate timer expiry after success is also ignored. */
    CHECK(ble_adv_seq_retry_expired(&seq2, retry_token) == 0);
    CHECK(ble_adv_seq_retry_expired(&seq2, seq2.fsm.generation) == 0);

    /* Exactly one CONFIG launch for the rebound generation. */
    uint64_t config_token = 0;
    take_expect(&seq2, BLE_ADV_OP_CONFIG, NULL, &config_token);
    CHECK(config_token == seq2.fsm.generation);
    CHECK(!ble_adv_seq_take_deferred_op(&seq2, &op, &token, &id));
    complete_ok(&seq2, BLE_ADV_OP_CONFIG);
    take_expect(&seq2, BLE_ADV_OP_START, NULL, NULL);
    complete_ok(&seq2, BLE_ADV_OP_START);
    CHECK(seq2.fsm.state == BLE_ADV_STATE_ADVERTISING);

    printf("PASS retry-timer vs CONNECTED races launch exactly one operation\n");
}

static void test_connected_while_pending_or_active(void)
{
    /* CONNECTED while CONFIG is pending (not yet claimed) keeps one pending op. */
    ble_adv_sequencer_t seq = make_ready();
    CHECK(seq_event(&seq, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(seq.deferred_pending);
    uint64_t old_gen = seq.fsm.generation;
    CHECK(seq_event(&seq, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(seq.fsm.generation > old_gen);
    CHECK(seq.deferred_pending);
    CHECK(!seq.active_op);
    take_expect(&seq, BLE_ADV_OP_CONFIG, NULL, NULL);
    ble_adv_op_t op;
    uint64_t token;
    uint64_t id;
    CHECK(!ble_adv_seq_take_deferred_op(&seq, &op, &token, &id));
    complete_ok(&seq, BLE_ADV_OP_CONFIG);

    /* CONNECTED while START is pending (not yet claimed) keeps one pending op. */
    CHECK(seq.fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(seq.deferred_pending);
    uint64_t start_gen = seq.fsm.generation;
    CHECK(seq_event(&seq, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(seq.fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(seq.fsm.generation > start_gen);
    CHECK(seq.deferred_pending);
    take_expect(&seq, BLE_ADV_OP_START, NULL, NULL);
    CHECK(!ble_adv_seq_take_deferred_op(&seq, &op, &token, &id));
    complete_ok(&seq, BLE_ADV_OP_START);
    CHECK(seq.fsm.state == BLE_ADV_STATE_ADVERTISING);

    /* CONNECTED while START is active rebinds token; old token is rejected. */
    ble_adv_sequencer_t active = make_ready();
    CHECK(seq_event(&active, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    take_expect(&active, BLE_ADV_OP_CONFIG, NULL, NULL);
    complete_ok(&active, BLE_ADV_OP_CONFIG);
    uint64_t launch_token = 0;
    take_expect(&active, BLE_ADV_OP_START, NULL, &launch_token);
    CHECK(seq_event(&active, BLE_ADV_EVT_CONNECTED, 0, false) == 0);
    CHECK(active.active_op == BLE_ADV_OP_START);
    CHECK(active.active_op_token == active.fsm.generation);
    CHECK(active.active_op_token != launch_token);
    /* A stale direct FSM completion with the old token is rejected. */
    uint32_t actions = seq_event(&active, BLE_ADV_EVT_START_DONE,
                                 launch_token, false);
    CHECK(actions == 0);
    CHECK(active.fsm.state == BLE_ADV_STATE_STARTING);
    complete_ok(&active, BLE_ADV_OP_START);
    CHECK(active.fsm.state == BLE_ADV_STATE_ADVERTISING);

    /* CONNECTED while advertising requests restart for additional hosts. */
    CHECK(seq_event(&active, BLE_ADV_EVT_CONNECTED, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(active.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(active.deferred_pending);
    take_expect(&active, BLE_ADV_OP_CONFIG, NULL, NULL);
    complete_ok(&active, BLE_ADV_OP_CONFIG);
    take_expect(&active, BLE_ADV_OP_START, NULL, NULL);
    complete_ok(&active, BLE_ADV_OP_START);
    CHECK(active.fsm.state == BLE_ADV_STATE_ADVERTISING);

    printf("PASS CONNECTED pending/active operation preservation and restart\n");
}

static void test_stop_restart_and_deinit_during_pending(void)
{
    ble_adv_sequencer_t seq = make_ready();
    drive_to_advertising(&seq, false);

    /* Speed change starts STOPPING_FOR_RESTART with one deferred STOP. */
    CHECK(seq_event(&seq, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) ==
          BLE_ADV_ACTION_STOP_ADVERTISING);
    CHECK(seq.fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(seq.fsm.desired_adv_slow);
    CHECK(seq.deferred_pending);
    take_expect(&seq, BLE_ADV_OP_STOP, NULL, NULL);
    complete_ok(&seq, BLE_ADV_OP_STOP);
    CHECK(seq.fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(seq.deferred_pending);
    take_expect(&seq, BLE_ADV_OP_CONFIG, NULL, NULL);
    complete_ok(&seq, BLE_ADV_OP_CONFIG);
    take_expect(&seq, BLE_ADV_OP_START, NULL, NULL);
    complete_ok(&seq, BLE_ADV_OP_START);
    CHECK(seq.fsm.state == BLE_ADV_STATE_ADVERTISING);
    CHECK(seq.fsm.applied_adv_slow);

    /* Deinit while deferred STOP pending prevents launch. */
    CHECK(seq_event(&seq, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, false) ==
          BLE_ADV_ACTION_STOP_ADVERTISING);
    CHECK(seq.deferred_pending);
    CHECK(seq_event(&seq, BLE_ADV_EVT_DEINIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(!seq.deferred_pending);
    ble_adv_op_t op = BLE_ADV_OP_STOP;
    uint64_t token = 0;
    uint64_t id = 0;
    CHECK(!ble_adv_seq_take_deferred_op(&seq, &op, &token, &id));
    CHECK(seq.fsm.state == BLE_ADV_STATE_DEINITING);

    printf("PASS STOP restart and deinit-during-pending cancellation\n");
}

int main(void)
{
    test_sync_failure_after_connected_rebind();
    test_sync_failure_stale_and_terminal_guards();
    test_retry_timer_vs_connected_orderings();
    test_connected_while_pending_or_active();
    test_stop_restart_and_deinit_during_pending();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All BLE advertising sequencer race tests passed\n");
    return 0;
}
