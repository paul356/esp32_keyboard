#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "ble_recovery_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

#define CTRL_ACTIONS (BLE_ADV_ACTION_CONFIGURE_ADV_DATA | \
                      BLE_ADV_ACTION_START_ADVERTISING |  \
                      BLE_ADV_ACTION_STOP_ADVERTISING)
#define TIMER_ACTIONS (BLE_ADV_ACTION_ARM_RETRY_TIMER | \
                       BLE_ADV_ACTION_CANCEL_RETRY_TIMER)

static const ble_adv_state_t all_states[] = {
    BLE_ADV_STATE_DISABLED,
    BLE_ADV_STATE_STOPPED,
    BLE_ADV_STATE_CONFIGURING,
    BLE_ADV_STATE_STARTING,
    BLE_ADV_STATE_ADVERTISING,
    BLE_ADV_STATE_RETRY_WAIT,
    BLE_ADV_STATE_STOPPING_FOR_RESTART,
    BLE_ADV_STATE_DEINITING,
};

static const ble_adv_event_t all_events[] = {
    BLE_ADV_EVT_INIT,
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
};

static uint64_t dispatch_event(ble_adv_fsm_t *fsm, ble_adv_event_t event,
                               uint64_t token, bool slow)
{
    ble_adv_event_data_t ev = {
        .event = event,
        .token = token,
        .adv_slow = slow,
    };
    return ble_adv_fsm_dispatch(fsm, &ev);
}

static ble_adv_fsm_t make_fsm(ble_adv_state_t state)
{
    ble_adv_fsm_t fsm;
    ble_adv_fsm_init(&fsm);
    fsm.state = state;
    fsm.generation = 5u;
    fsm.retry_attempt = (state == BLE_ADV_STATE_RETRY_WAIT) ? 2u : 0u;
    fsm.retry_delay_ms = (state == BLE_ADV_STATE_RETRY_WAIT) ? 500u : 0u;
    fsm.desired_adv_slow = false;
    fsm.applied_adv_slow = false;
    return fsm;
}

static bool state_is_active(ble_adv_state_t state)
{
    return state != BLE_ADV_STATE_DISABLED && state != BLE_ADV_STATE_DEINITING;
}

static bool event_is_completion(ble_adv_event_t event)
{
    return event == BLE_ADV_EVT_TIMER_EXPIRED ||
           event == BLE_ADV_EVT_CONFIG_DONE ||
           event == BLE_ADV_EVT_CONFIG_FAIL ||
           event == BLE_ADV_EVT_START_DONE ||
           event == BLE_ADV_EVT_START_FAIL ||
           event == BLE_ADV_EVT_STOP_DONE ||
           event == BLE_ADV_EVT_STOP_FAIL;
}

static ble_adv_fsm_t fsm_to_stopped(void)
{
    ble_adv_fsm_t fsm;
    ble_adv_fsm_init(&fsm);
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false);
    CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPED);
    return fsm;
}

static ble_adv_fsm_t fsm_to_advertising(bool slow)
{
    ble_adv_fsm_t fsm = fsm_to_stopped();
    if (slow) {
        CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) == 0);
    }
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false);
    CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    uint64_t token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, token, false);
    CHECK(actions == BLE_ADV_ACTION_START_ADVERTISING);
    token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, token, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);
    return fsm;
}

static bool expected_transition(ble_adv_state_t from, ble_adv_event_t event,
                                bool adv_slow, ble_adv_state_t *next,
                                uint32_t *ctrl_actions, bool *next_desired,
                                bool *next_applied, uint32_t *gen_delta)
{
    *next = from;
    *ctrl_actions = 0;
    *next_desired = false;
    *next_applied = false;
    *gen_delta = 0;

    if (event == BLE_ADV_EVT_INIT) {
        *next = BLE_ADV_STATE_STOPPED;
        *gen_delta = 1;
        return true;
    }
    if (!state_is_active(from)) {
        return false;
    }
    if (event == BLE_ADV_EVT_DEINIT) {
        *next = BLE_ADV_STATE_DEINITING;
        *gen_delta = 1;
        return true;
    }
    if (event == BLE_ADV_EVT_USER_DISABLE) {
        *next = BLE_ADV_STATE_DISABLED;
        *gen_delta = 1;
        return true;
    }
    if (event == BLE_ADV_EVT_ADV_SPEED_CHANGED) {
        *next_desired = adv_slow;
        if (adv_slow && from == BLE_ADV_STATE_ADVERTISING) {
            *next = BLE_ADV_STATE_STOPPING_FOR_RESTART;
            *ctrl_actions = BLE_ADV_ACTION_STOP_ADVERTISING;
            *gen_delta = 1;
        }
        return true;
    }

    switch (from) {
    case BLE_ADV_STATE_STOPPED:
        if (event == BLE_ADV_EVT_REQUEST_START ||
            event == BLE_ADV_EVT_CONNECTED) {
            *next = BLE_ADV_STATE_CONFIGURING;
            *ctrl_actions = BLE_ADV_ACTION_CONFIGURE_ADV_DATA;
            *gen_delta = 1;
            return true;
        }
        if (event == BLE_ADV_EVT_UNEXPECTED_DISCONNECT) {
            *next = BLE_ADV_STATE_RETRY_WAIT;
            *gen_delta = 1;
            return true;
        }
        break;
    case BLE_ADV_STATE_CONFIGURING:
        if (event == BLE_ADV_EVT_CONNECTED) {
            *next = BLE_ADV_STATE_CONFIGURING;
            *gen_delta = 1;
            return true;
        }
        if (event == BLE_ADV_EVT_CONFIG_DONE) {
            *next = BLE_ADV_STATE_STARTING;
            *ctrl_actions = BLE_ADV_ACTION_START_ADVERTISING;
            *gen_delta = 1;
            return true;
        }
        if (event == BLE_ADV_EVT_CONFIG_FAIL) {
            *next = BLE_ADV_STATE_RETRY_WAIT;
            *gen_delta = 1;
            return true;
        }
        break;
    case BLE_ADV_STATE_STARTING:
        if (event == BLE_ADV_EVT_CONNECTED) {
            *next = BLE_ADV_STATE_STARTING;
            *gen_delta = 1;
            return true;
        }
        if (event == BLE_ADV_EVT_START_DONE) {
            *next = BLE_ADV_STATE_ADVERTISING;
            return true;
        }
        if (event == BLE_ADV_EVT_START_FAIL) {
            *next = BLE_ADV_STATE_RETRY_WAIT;
            *gen_delta = 1;
            return true;
        }
        break;
    case BLE_ADV_STATE_ADVERTISING:
        if (event == BLE_ADV_EVT_CONNECTED) {
            *next = BLE_ADV_STATE_CONFIGURING;
            *ctrl_actions = BLE_ADV_ACTION_CONFIGURE_ADV_DATA;
            *gen_delta = 1;
            return true;
        }
        break;
    case BLE_ADV_STATE_RETRY_WAIT:
        if (event == BLE_ADV_EVT_TIMER_EXPIRED ||
            event == BLE_ADV_EVT_CONNECTED) {
            *next = BLE_ADV_STATE_CONFIGURING;
            *ctrl_actions = BLE_ADV_ACTION_CONFIGURE_ADV_DATA;
            *gen_delta = 1;
            return true;
        }
        break;
    case BLE_ADV_STATE_STOPPING_FOR_RESTART:
        if (event == BLE_ADV_EVT_CONNECTED) {
            *next = BLE_ADV_STATE_STOPPING_FOR_RESTART;
            *gen_delta = 1;
            return true;
        }
        if (event == BLE_ADV_EVT_STOP_DONE ||
            event == BLE_ADV_EVT_STOP_FAIL) {
            *next = BLE_ADV_STATE_CONFIGURING;
            *ctrl_actions = BLE_ADV_ACTION_CONFIGURE_ADV_DATA;
            *gen_delta = 1;
            return true;
        }
        break;
    case BLE_ADV_STATE_DISABLED:
    case BLE_ADV_STATE_DEINITING:
        break;
    }
    return false;
}

static uint32_t expected_timer_actions(ble_adv_state_t from,
                                       ble_adv_state_t to,
                                       ble_adv_event_t event)
{
    if (event == BLE_ADV_EVT_INIT) {
        return BLE_ADV_ACTION_CANCEL_RETRY_TIMER;
    }
    if ((event == BLE_ADV_EVT_DEINIT || event == BLE_ADV_EVT_USER_DISABLE) &&
        state_is_active(from)) {
        return BLE_ADV_ACTION_CANCEL_RETRY_TIMER;
    }
    if (from == BLE_ADV_STATE_RETRY_WAIT && to != BLE_ADV_STATE_RETRY_WAIT) {
        return BLE_ADV_ACTION_CANCEL_RETRY_TIMER;
    }
    if (from != BLE_ADV_STATE_RETRY_WAIT && to == BLE_ADV_STATE_RETRY_WAIT) {
        return BLE_ADV_ACTION_ARM_RETRY_TIMER;
    }
    return 0;
}

static void test_exhaustive_transition_table(void)
{
    for (size_t si = 0; si < sizeof(all_states) / sizeof(all_states[0]); si++) {
        for (size_t ei = 0; ei < sizeof(all_events) / sizeof(all_events[0]); ei++) {
            for (int slow_i = 0; slow_i <= 1; slow_i++) {
                ble_adv_state_t from = all_states[si];
                ble_adv_event_t event = all_events[ei];
                bool adv_slow = slow_i != 0;

                ble_adv_fsm_t fsm = make_fsm(from);
                uint64_t before_gen = fsm.generation;
                ble_adv_state_t expected_state = from;
                uint32_t expected_ctrl = 0;
                bool expected_desired = false;
                bool expected_applied = false;
                uint32_t expected_gen_delta = 0;
                (void)expected_transition(from, event, adv_slow, &expected_state,
                                          &expected_ctrl, &expected_desired,
                                          &expected_applied, &expected_gen_delta);

                uint64_t actions = dispatch_event(&fsm, event, fsm.generation,
                                                  adv_slow);
                uint64_t ctrl = actions & CTRL_ACTIONS;
                uint64_t timer = actions & TIMER_ACTIONS;

                CHECK(fsm.state == expected_state);
                CHECK(ctrl == expected_ctrl);
                CHECK(timer == expected_timer_actions(from, fsm.state, event));
                CHECK(fsm.desired_adv_slow == expected_desired);
                CHECK(fsm.applied_adv_slow == expected_applied);
                CHECK(fsm.generation == before_gen + expected_gen_delta);

                /* At most one controller operation in flight. */
                CHECK((ctrl & (ctrl - 1u)) == 0u);
                if (actions & BLE_ADV_ACTION_CONFIGURE_ADV_DATA) {
                    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
                }
                if (actions & BLE_ADV_ACTION_START_ADVERTISING) {
                    CHECK(fsm.state == BLE_ADV_STATE_STARTING);
                }
                if (actions & BLE_ADV_ACTION_STOP_ADVERTISING) {
                    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
                }
                if (actions & BLE_ADV_ACTION_ARM_RETRY_TIMER) {
                    CHECK(from != BLE_ADV_STATE_RETRY_WAIT);
                    CHECK(fsm.state == BLE_ADV_STATE_RETRY_WAIT);
                    CHECK(fsm.retry_attempt >= 1u);
                    CHECK(fsm.retry_attempt <= BLE_ADV_RETRY_MAX_ATTEMPTS);
                    CHECK(fsm.retry_delay_ms ==
                          ble_adv_retry_delay_ms(fsm.retry_attempt));
                    CHECK((actions & CTRL_ACTIONS) == 0u);
                }
                if (from == BLE_ADV_STATE_RETRY_WAIT &&
                    fsm.state != BLE_ADV_STATE_RETRY_WAIT) {
                    CHECK(actions & BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
                }
                if (from != BLE_ADV_STATE_RETRY_WAIT &&
                    fsm.state != BLE_ADV_STATE_RETRY_WAIT) {
                    CHECK((actions & BLE_ADV_ACTION_ARM_RETRY_TIMER) == 0u);
                }
            }
        }
    }

    /* Invalid/duplicate events in DISABLED/DEINITING leave state untouched. */
    for (size_t si = 0; si < sizeof(all_states) / sizeof(all_states[0]); si++) {
        ble_adv_state_t from = all_states[si];
        if (!state_is_active(from)) {
            for (size_t ei = 0; ei < sizeof(all_events) / sizeof(all_events[0]); ei++) {
                ble_adv_event_t event = all_events[ei];
                if (event == BLE_ADV_EVT_INIT) {
                    continue;
                }
                ble_adv_fsm_t fsm = make_fsm(from);
                ble_adv_fsm_t saved = fsm;
                uint64_t actions = dispatch_event(&fsm, event, fsm.generation, true);
                CHECK(actions == 0);
                CHECK(memcmp(&fsm, &saved, sizeof(fsm)) == 0);
            }
        }
    }

    /* Completion events with stale tokens are ignored without changing state. */
    for (size_t si = 0; si < sizeof(all_states) / sizeof(all_states[0]); si++) {
        for (size_t ei = 0; ei < sizeof(all_events) / sizeof(all_events[0]); ei++) {
            ble_adv_event_t event = all_events[ei];
            if (!event_is_completion(event)) {
                continue;
            }
            ble_adv_fsm_t fsm = make_fsm(all_states[si]);
            ble_adv_fsm_t saved = fsm;
            uint64_t actions = dispatch_event(&fsm, event, fsm.generation - 1u,
                                              false);
            CHECK(actions == 0);
            CHECK(memcmp(&fsm, &saved, sizeof(fsm)) == 0);
        }
    }

    printf("PASS exhaustive FSM transition table and invariants\n");
}

static void test_start_and_config_failure_backoff(void)
{
    ble_adv_fsm_t fsm = fsm_to_stopped();

    /* Unexpected disconnect starts attempt 1 at 250 ms. */
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false);
    CHECK(actions == BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    CHECK(fsm.retry_attempt == 1);
    CHECK(fsm.retry_delay_ms == 250);

    /* Duplicate disconnects/timer expiries are idempotent no-ops. */
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) == 0);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, fsm.generation - 1u, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    CHECK(fsm.retry_attempt == 1);

    /* Timer expiry moves to CONFIGURING and cancels the retry timer. */
    uint64_t timer_token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, timer_token, false);
    CHECK(actions == (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
                      BLE_ADV_ACTION_CANCEL_RETRY_TIMER));
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, timer_token, false) == 0);

    static const uint32_t expected_delays[] = {
        500, 1000, 2000, 4000, 8000, 16000, 30000
    };

    /* Configuration failures advance the same bounded retry schedule. */
    for (size_t i = 0; i < sizeof(expected_delays) / sizeof(expected_delays[0]); i++) {
        actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_FAIL, fsm.generation, false);
        CHECK(actions == BLE_ADV_ACTION_ARM_RETRY_TIMER);
        CHECK(fsm.state == BLE_ADV_STATE_RETRY_WAIT);
        CHECK(fsm.retry_attempt == i + 2);
        CHECK(fsm.retry_delay_ms == expected_delays[i]);

        timer_token = fsm.generation;
        actions = dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, timer_token, false);
        CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
        CHECK(actions & BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
        CHECK(actions & BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    }

    /* Attempts cap at 8 while failures continue retrying every 30 s. */
    for (int i = 0; i < 3; i++) {
        actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_FAIL, fsm.generation, false);
        CHECK(actions == BLE_ADV_ACTION_ARM_RETRY_TIMER);
        CHECK(fsm.retry_attempt == BLE_ADV_RETRY_MAX_ATTEMPTS);
        CHECK(fsm.retry_delay_ms == BLE_ADV_RETRY_MAX_MS);

        timer_token = fsm.generation;
        CHECK(dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, timer_token, false) &
              BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    }

    /* Start failures use the same capped schedule, and success resets attempts. */
    for (int i = 0; i < 2; i++) {
        actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, fsm.generation, false);
        CHECK(actions == BLE_ADV_ACTION_START_ADVERTISING);
        CHECK(fsm.state == BLE_ADV_STATE_STARTING);

        actions = dispatch_event(&fsm, BLE_ADV_EVT_START_FAIL, fsm.generation, false);
        CHECK(actions == BLE_ADV_ACTION_ARM_RETRY_TIMER);
        CHECK(fsm.state == BLE_ADV_STATE_RETRY_WAIT);
        CHECK(fsm.retry_attempt == BLE_ADV_RETRY_MAX_ATTEMPTS);
        CHECK(fsm.retry_delay_ms == BLE_ADV_RETRY_MAX_MS);

        timer_token = fsm.generation;
        CHECK(dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, timer_token, false) &
              BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
        CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    }
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, fsm.generation, false);
    CHECK(actions == BLE_ADV_ACTION_START_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STARTING);
    actions = dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, fsm.generation, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);
    CHECK(fsm.retry_attempt == 0);
    CHECK(fsm.retry_delay_ms == 0);

    printf("PASS config/start failure backoff sequence and attempt cap\n");
}

static void test_connect_races_and_rebind(void)
{
    /* Timer vs connect: retry pending then connect cancels timer and resets attempts. */
    ble_adv_fsm_t fsm = fsm_to_stopped();
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) ==
          BLE_ADV_ACTION_ARM_RETRY_TIMER);
    uint64_t retry_token = fsm.generation;
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_CONNECTED, 0, false);
    CHECK(actions == (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
                      BLE_ADV_ACTION_CANCEL_RETRY_TIMER));
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(fsm.retry_attempt == 0);
    CHECK(fsm.retry_delay_ms == 0);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, retry_token, false) == 0);

    /* Connect while config/start pending preserves acceptance via token rebind. */
    fsm = fsm_to_stopped();
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    uint64_t config_token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONNECTED, 0, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(fsm.generation != config_token);
    uint64_t rebound_token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, config_token, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, rebound_token, false);
    CHECK(actions == BLE_ADV_ACTION_START_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STARTING);

    uint64_t start_token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONNECTED, 0, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(fsm.generation != start_token);
    rebound_token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, start_token, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_STARTING);
    actions = dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, rebound_token, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);

    /* Connect while advertising restarts advertising for additional hosts. */
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONNECTED, 0, false);
    CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);

    /* Connect while stop in flight rebinds the stop token and keeps waiting. */
    fsm = fsm_to_advertising(false);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) ==
          BLE_ADV_ACTION_STOP_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    uint64_t stop_token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONNECTED, 0, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(fsm.generation != stop_token);
    rebound_token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_STOP_DONE, stop_token, false) == 0);
    actions = dispatch_event(&fsm, BLE_ADV_EVT_STOP_DONE, rebound_token, false);
    CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);

    printf("PASS connect/timer race, token rebind and advertising restart\n");
}

static void test_speed_change_transitions(void)
{
    /* Speed change while advertising stops, then reconfigures and restarts. */
    ble_adv_fsm_t fsm = fsm_to_advertising(false);
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true);
    CHECK(actions == BLE_ADV_ACTION_STOP_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(fsm.desired_adv_slow);
    CHECK(!fsm.applied_adv_slow);

    /* Speed change while STOPPING_FOR_RESTART (before STOP_DONE) updates the
     * desired speed for the next configure/start with no new action. */
    uint64_t stop_token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(!fsm.desired_adv_slow);
    CHECK(fsm.generation == stop_token);

    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_STOP_DONE, stop_token - 1u, false) == 0);
    actions = dispatch_event(&fsm, BLE_ADV_EVT_STOP_DONE, stop_token, false);
    CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);

    uint64_t token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, token, false);
    CHECK(actions == BLE_ADV_ACTION_START_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(!fsm.applied_adv_slow);

    token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, token, false);
    CHECK(actions == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);
    CHECK(!fsm.applied_adv_slow);

    /* Changing to the already-applied speed is an idempotent no-op. */
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);

    /* Speed change during CONFIGURING takes effect in the pending start. */
    fsm = fsm_to_stopped();
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(fsm.desired_adv_slow);
    token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, token, false);
    CHECK(actions == BLE_ADV_ACTION_START_ADVERTISING);
    CHECK(fsm.applied_adv_slow);
    token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, token, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);

    /* Speed change during STARTING restarts after the in-flight start succeeds. */
    fsm = fsm_to_stopped();
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, token, false) ==
          BLE_ADV_ACTION_START_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STARTING);
    CHECK(!fsm.applied_adv_slow);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) == 0);
    token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, token, false);
    CHECK(actions == BLE_ADV_ACTION_STOP_ADVERTISING);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);
    CHECK(fsm.desired_adv_slow);
    CHECK(!fsm.applied_adv_slow);

    /* Speed change during RETRY_WAIT is applied when the retry configures. */
    fsm = fsm_to_stopped();
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) ==
          BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_RETRY_WAIT);
    CHECK(fsm.desired_adv_slow);
    token = fsm.generation;
    actions = dispatch_event(&fsm, BLE_ADV_EVT_TIMER_EXPIRED, token, false);
    CHECK(actions == (BLE_ADV_ACTION_CONFIGURE_ADV_DATA |
                      BLE_ADV_ACTION_CANCEL_RETRY_TIMER));
    token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, token, false) ==
          BLE_ADV_ACTION_START_ADVERTISING);
    CHECK(fsm.applied_adv_slow);

    printf("PASS advertising speed change transitions\n");
}

static void test_stop_failure_recovery(void)
{
    ble_adv_fsm_t fsm = fsm_to_advertising(false);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_ADV_SPEED_CHANGED, 0, true) ==
          BLE_ADV_ACTION_STOP_ADVERTISING);
    uint64_t token = fsm.generation;

    /* Stale stop failure is ignored. */
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_STOP_FAIL, token - 1u, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPING_FOR_RESTART);

    /* Stop failure deterministically proceeds to reconfigure (no deadlock). */
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_STOP_FAIL, token, false);
    CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);

    token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, token, false) ==
          BLE_ADV_ACTION_START_ADVERTISING);
    token = fsm.generation;
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_START_DONE, token, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_ADVERTISING);
    CHECK(fsm.desired_adv_slow);
    CHECK(fsm.applied_adv_slow);

    printf("PASS stop failure recovery\n");
}

static void test_deinit_user_disable_and_battery_idle(void)
{
    static const ble_adv_event_t noise_events[] = {
        BLE_ADV_EVT_REQUEST_START,
        BLE_ADV_EVT_UNEXPECTED_DISCONNECT,
        BLE_ADV_EVT_CONNECTED,
        BLE_ADV_EVT_TIMER_EXPIRED,
        BLE_ADV_EVT_CONFIG_DONE,
        BLE_ADV_EVT_START_DONE,
        BLE_ADV_EVT_STOP_DONE,
        BLE_ADV_EVT_ADV_SPEED_CHANGED,
    };
    static const ble_adv_event_t cancel_events[] = {
        BLE_ADV_EVT_DEINIT,
        BLE_ADV_EVT_USER_DISABLE,
    };

    for (size_t si = 0; si < sizeof(all_states) / sizeof(all_states[0]); si++) {
        ble_adv_state_t from = all_states[si];
        if (!state_is_active(from)) {
            continue;
        }
        for (size_t ci = 0; ci < sizeof(cancel_events) / sizeof(cancel_events[0]); ci++) {
            ble_adv_event_t cancel_event = cancel_events[ci];
            ble_adv_fsm_t fsm = make_fsm(from);
            uint64_t before_gen = fsm.generation;
            uint64_t actions = dispatch_event(&fsm, cancel_event, 0, false);
            ble_adv_state_t terminal = (cancel_event == BLE_ADV_EVT_DEINIT)
                                           ? BLE_ADV_STATE_DEINITING
                                           : BLE_ADV_STATE_DISABLED;
            CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
            CHECK(fsm.state == terminal);
            CHECK(fsm.generation == before_gen + 1u);
            CHECK(fsm.retry_attempt == 0);
            CHECK(fsm.retry_delay_ms == 0);
            CHECK(!fsm.applied_adv_slow);

            /* No late/stale event may restart advertising from terminal states. */
            for (size_t ni = 0; ni < sizeof(noise_events) / sizeof(noise_events[0]); ni++) {
                ble_adv_fsm_t frozen = fsm;
                uint64_t noise_actions = dispatch_event(&fsm, noise_events[ni],
                                                        frozen.generation - 1u, true);
                CHECK(noise_actions == 0);
                CHECK(memcmp(&fsm, &frozen, sizeof(fsm)) == 0);
            }

            /* Duplicate cancel events are idempotent no-ops. */
            ble_adv_fsm_t frozen = fsm;
            CHECK(dispatch_event(&fsm, cancel_event, 0, false) == 0);
            CHECK(dispatch_event(&fsm, BLE_ADV_EVT_DEINIT, 0, false) == 0);
            CHECK(dispatch_event(&fsm, BLE_ADV_EVT_USER_DISABLE, 0, false) == 0);
            CHECK(memcmp(&fsm, &frozen, sizeof(fsm)) == 0);

            /* Re-init/wake enters STOPPED and request start configures advertising. */
            actions = dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false);
            CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
            CHECK(fsm.state == BLE_ADV_STATE_STOPPED);
            CHECK(fsm.retry_attempt == 0);
            actions = dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false);
            CHECK(actions == BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
            CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
        }
    }

    /* Battery long-idle deinit from ADVERTISING/RETRY_WAIT never schedules retry. */
    ble_adv_fsm_t fsm = fsm_to_advertising(false);
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_DEINIT, 0, false);
    CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK((actions & BLE_ADV_ACTION_ARM_RETRY_TIMER) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_DEINITING);

    /* Subsequent disconnect after idle shutdown is not an unexpected recovery. */
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_DEINITING);
    CHECK(fsm.retry_attempt == 0);
    CHECK(fsm.retry_delay_ms == 0);

    /* Wake path: re-init enters STOPPED and connectable advertising restarts. */
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPED);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_UNEXPECTED_DISCONNECT, 0, false) ==
          BLE_ADV_ACTION_ARM_RETRY_TIMER);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_DEINIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.state == BLE_ADV_STATE_DEINITING);
    CHECK(fsm.retry_attempt == 0);

    printf("PASS deinit/user-disable cancellation, battery idle and wake path\n");
}

static void test_generation_monotonic_across_wake_and_wrap(void)
{
    ble_adv_fsm_t fsm;
    uint64_t seed = 0;

    ble_adv_fsm_init_seeded(&fsm, seed);
    uint64_t actions = dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false);
    CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    uint64_t first_session_token = fsm.generation;
    CHECK(first_session_token != 0);
    CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);

    actions = dispatch_event(&fsm, BLE_ADV_EVT_DEINIT, 0, false);
    CHECK(actions == BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    uint64_t deinit_token = fsm.generation;
    CHECK(deinit_token > first_session_token);
    seed = deinit_token;

    /* Wake/reinit must continue the token sequence instead of restarting at 1. */
    ble_adv_fsm_init_seeded(&fsm, seed);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.generation > deinit_token);
    uint64_t wake_token = fsm.generation;

    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    uint64_t config_token = fsm.generation;
    CHECK(config_token > wake_token);

    /* Callback captured in a prior session is rejected; current token works. */
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, first_session_token, false) == 0);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, deinit_token, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, config_token, false) ==
          BLE_ADV_ACTION_START_ADVERTISING);

    /* Token next helper skips zero on wraparound. */
    CHECK(ble_adv_next_generation(0u) == 1u);
    CHECK(ble_adv_next_generation(41u) == 42u);
    CHECK(ble_adv_next_generation(UINT64_MAX) == 1u);

    /* Wrap at UINT64_MAX: old max token cannot match the new token. */
    ble_adv_fsm_init_seeded(&fsm, UINT64_MAX);
    CHECK(fsm.generation == UINT64_MAX);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.state == BLE_ADV_STATE_STOPPED);
    CHECK(fsm.generation == 1u);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(fsm.generation == 2u);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, UINT64_MAX, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, 2u, false) ==
          BLE_ADV_ACTION_START_ADVERTISING);

    /* Session crossing the boundary: max -> deinit -> 1 -> wake -> 2. */
    ble_adv_fsm_init_seeded(&fsm, UINT64_MAX - 1u);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.generation == UINT64_MAX);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_DEINIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.generation == 1u);
    seed = fsm.generation;
    ble_adv_fsm_init_seeded(&fsm, seed);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_INIT, 0, false) ==
          BLE_ADV_ACTION_CANCEL_RETRY_TIMER);
    CHECK(fsm.generation == 2u);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_REQUEST_START, 0, false) ==
          BLE_ADV_ACTION_CONFIGURE_ADV_DATA);
    CHECK(dispatch_event(&fsm, BLE_ADV_EVT_CONFIG_DONE, UINT64_MAX, false) == 0);
    CHECK(fsm.state == BLE_ADV_STATE_CONFIGURING);

    printf("PASS monotonic generation across wake/reinit and wrap\n");
}

int main(void)
{
    test_exhaustive_transition_table();
    test_start_and_config_failure_backoff();
    test_connect_races_and_rebind();
    test_speed_change_transitions();
    test_stop_failure_recovery();
    test_deinit_user_disable_and_battery_idle();
    test_generation_monotonic_across_wake_and_wrap();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All BLE advertising FSM tests passed\n");
    return 0;
}
