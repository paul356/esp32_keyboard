#include <stdio.h>
#include <stdint.h>

#include "ble_recovery_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static void test_power_profiles(void)
{
    ble_power_policy_plan_t plan;

    /* USB-powered active/idle profiles keep BLE enabled. */
    ble_power_policy_input_t usb = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = true,
        .adv_slow = false,
        .conn_params_fast = true,
        .connections_known = true,
        .active_connections = 1,
    };
    ble_power_policy_evaluate(&usb, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(plan.apply_adv_speed);
    CHECK(!plan.adv_slow);
    CHECK(plan.apply_conn_params);
    CHECK(plan.conn_params_fast);

    /* Battery long idle with active connection: no deinit, slow keep-alive. */
    ble_power_policy_input_t battery_active = {
        .user_ble_enabled = true,
        .ble_enabled = false,
        .ble_ready = true,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = true,
        .active_connections = 2,
    };
    ble_power_policy_evaluate(&battery_active, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(plan.keep_alive_for_connections);
    CHECK(plan.apply_adv_speed);
    CHECK(plan.adv_slow);
    CHECK(plan.apply_conn_params);
    CHECK(!plan.conn_params_fast);

    /* Battery long idle without connections: deinit allowed. */
    ble_power_policy_input_t battery_idle = {
        .user_ble_enabled = true,
        .ble_enabled = false,
        .ble_ready = true,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = true,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&battery_idle, &plan);
    CHECK(!plan.enable_ble);
    CHECK(plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(!plan.apply_adv_speed);
    CHECK(!plan.apply_conn_params);

    /* Failed connection query must fail safe: keep BLE alive, never deinit. */
    ble_power_policy_input_t battery_query_error = {
        .user_ble_enabled = true,
        .ble_enabled = false,
        .ble_ready = true,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = false,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&battery_query_error, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(plan.keep_alive_for_connections);
    CHECK(plan.apply_adv_speed);
    CHECK(plan.adv_slow);
    CHECK(plan.apply_conn_params);
    CHECK(!plan.conn_params_fast);

    /* Already disabled battery long idle is a no-op. */
    ble_power_policy_input_t battery_off = {
        .user_ble_enabled = true,
        .ble_enabled = false,
        .ble_ready = false,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = false,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&battery_off, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);

    /* Wake/activity after disabled BLE: reinit and advertise again. */
    ble_power_policy_input_t wake = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = false,
        .adv_slow = false,
        .conn_params_fast = true,
        .connections_known = true,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&wake, &plan);
    CHECK(plan.enable_ble);
    CHECK(plan.restart_advertising_on_enable);
    CHECK(!plan.adv_slow);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);

    /* User-disabled BLE: no profile may re-enable, advertise, or deinit. */
    static const ble_power_policy_input_t user_disabled_profiles[] = {
        { .ble_enabled = true,  .adv_slow = false, .conn_params_fast = true  },  /* USB ACTIVE/SHORT/LONG */
        { .ble_enabled = true,  .adv_slow = false, .conn_params_fast = true  },  /* battery ACTIVE */
        { .ble_enabled = true,  .adv_slow = true,  .conn_params_fast = false },  /* battery SHORT */
        { .ble_enabled = false, .adv_slow = true,  .conn_params_fast = false },  /* battery LONG */
    };
    for (size_t i = 0; i < sizeof(user_disabled_profiles) / sizeof(user_disabled_profiles[0]); i++) {
        ble_power_policy_input_t disabled = user_disabled_profiles[i];
        disabled.user_ble_enabled = false;
        disabled.ble_ready = false;
        disabled.connections_known = false;
        disabled.active_connections = 0;
        ble_power_policy_evaluate(&disabled, &plan);
        CHECK(!plan.enable_ble);
        CHECK(!plan.disable_ble);
        CHECK(!plan.keep_alive_for_connections);
        CHECK(!plan.restart_advertising_on_enable);
        CHECK(!plan.apply_adv_speed);
        CHECK(!plan.apply_conn_params);
    }

    /* Even if BLE state is inconsistent, user-disabled remains a no-op. */
    ble_power_policy_input_t disabled_ready = {
        .user_ble_enabled = false,
        .ble_enabled = false,
        .ble_ready = true,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = true,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&disabled_ready, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(!plan.restart_advertising_on_enable);

    printf("PASS power profiles (USB, battery keep-alive/deinit, wake, user-disable)\n");
}

static void test_adv_start_dedup(void)
{
    ble_adv_recovery_state_t state;
    ble_adv_recovery_init(&state);

    CHECK(ble_adv_recovery_request_start(&state));
    CHECK(state.start_pending);
    CHECK(!ble_adv_recovery_request_start(&state));
    CHECK(!ble_adv_recovery_request_retry(&state, NULL));

    ble_adv_recovery_note_active(&state);
    CHECK(state.adv_active);
    CHECK(!state.start_pending);
    CHECK(!ble_adv_recovery_request_start(&state));
    CHECK(!ble_adv_recovery_request_retry(&state, NULL));

    /* Connection cancels retry state and allows one fresh restart. */
    ble_adv_recovery_on_connect(&state);
    CHECK(!state.adv_active);
    CHECK(!state.start_pending);
    CHECK(!state.retry_scheduled);
    CHECK(state.retry_attempt == 0);
    CHECK(ble_adv_recovery_request_start(&state));
    CHECK(!ble_adv_recovery_request_start(&state));

    ble_adv_recovery_cancel(&state);
    CHECK(!state.start_pending);
    CHECK(!ble_adv_recovery_timer_expired(&state));

    printf("PASS advertising start dedup and cancel\n");
}

static void test_generation_tokens(void)
{
    ble_adv_recovery_state_t state;
    ble_adv_recovery_init(&state);
    CHECK(state.generation == 0);

    CHECK(ble_adv_recovery_request_start(&state));
    uint32_t gen = state.generation;
    CHECK(gen == 1);
    CHECK(!ble_adv_recovery_request_start(&state));
    CHECK(state.generation == gen);

    /* Failed start schedules a retry and invalidates the old operation. */
    uint32_t delay = 0;
    CHECK(ble_adv_recovery_start_failed(&state, &delay));
    CHECK(state.retry_scheduled);
    CHECK(state.generation == gen + 1);

    /* Retry timer starts a new operation with a fresh generation token. */
    gen = state.generation;
    CHECK(ble_adv_recovery_timer_expired(&state));
    CHECK(state.start_pending);
    CHECK(state.generation == gen + 1);

    /* Connect preserves a pending start but invalidates older completions. */
    gen = state.generation;
    ble_adv_recovery_on_connect(&state);
    CHECK(state.start_pending);
    CHECK(state.generation == gen + 1);
    CHECK(state.retry_attempt == 0);

    ble_adv_recovery_note_active(&state);
    CHECK(state.adv_active);
    CHECK(!state.start_pending);

    ble_adv_recovery_note_stopped(&state);
    CHECK(!state.adv_active);
    gen = state.generation;

    /* Cancel clears pending work and advances the generation again. */
    CHECK(ble_adv_recovery_request_start(&state));
    uint32_t before_cancel = state.generation;
    CHECK(before_cancel > gen);
    ble_adv_recovery_cancel(&state);
    CHECK(!state.start_pending);
    CHECK(!state.retry_scheduled);
    CHECK(state.generation == before_cancel + 1);

    printf("PASS advertising operation generation tokens\n");
}

static void test_disconnect_backoff(void)
{
    static const uint32_t expected_delays[] = {
        250, 500, 1000, 2000, 4000, 8000, 16000, 30000
    };
    const size_t expected_count = sizeof(expected_delays) / sizeof(expected_delays[0]);

    ble_adv_recovery_state_t state;
    ble_adv_recovery_init(&state);

    uint32_t delay = 0;
    CHECK(ble_adv_recovery_request_retry(&state, &delay));
    CHECK(delay == expected_delays[0]);
    CHECK(state.retry_attempt == 1);
    CHECK(state.retry_scheduled);

    /* Duplicate disconnect while a retry is armed must not add another timer. */
    uint32_t duplicate_delay = 0;
    CHECK(!ble_adv_recovery_request_retry(&state, &duplicate_delay));
    CHECK(!ble_adv_recovery_request_start(&state));
    CHECK(state.retry_attempt == 1);

    for (size_t i = 0; i < expected_count; i++) {
        if (i > 0) {
            CHECK(state.retry_scheduled);
            CHECK(ble_adv_recovery_timer_expired(&state));
            CHECK(state.start_pending);
            CHECK(!state.retry_scheduled);
            CHECK(!ble_adv_recovery_timer_expired(&state));
            CHECK(!ble_adv_recovery_request_start(&state));

            CHECK(ble_adv_recovery_start_failed(&state, &delay));
            CHECK(delay == expected_delays[i]);
            CHECK(state.retry_attempt == i + 1);
            CHECK(state.retry_scheduled);
        }
    }

    /* Attempts are bounded; additional failures stay at the capped delay. */
    for (int i = 0; i < 5; i++) {
        CHECK(state.retry_scheduled);
        CHECK(ble_adv_recovery_timer_expired(&state));
        CHECK(ble_adv_recovery_start_failed(&state, &delay));
        CHECK(delay == BLE_ADV_RETRY_MAX_MS);
        CHECK(state.retry_attempt == BLE_ADV_RETRY_MAX_ATTEMPTS);
        CHECK(!state.adv_active);
    }

    /* Successful connect cancels pending retry and resets backoff. */
    ble_adv_recovery_on_connect(&state);
    CHECK(!state.retry_scheduled);
    CHECK(state.retry_attempt == 0);
    CHECK(!ble_adv_recovery_timer_expired(&state));

    /* Retry cancellation on deinit/restart leaves no stale timer. */
    CHECK(ble_adv_recovery_request_retry(&state, &delay));
    CHECK(state.retry_scheduled);
    ble_adv_recovery_cancel(&state);
    CHECK(!state.retry_scheduled);
    CHECK(!ble_adv_recovery_timer_expired(&state));

    printf("PASS disconnect recovery backoff bounded and idempotent\n");
}

int main(void)
{
    test_power_profiles();
    test_adv_start_dedup();
    test_disconnect_backoff();
    test_generation_tokens();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All BLE recovery policy tests passed\n");
    return 0;
}
