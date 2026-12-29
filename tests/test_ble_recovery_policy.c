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

static void check_all_noop(const ble_power_policy_plan_t *plan)
{
    CHECK(!plan->enable_ble);
    CHECK(!plan->disable_ble);
    CHECK(!plan->keep_alive_for_connections);
    CHECK(!plan->restart_advertising_on_enable);
    CHECK(!plan->apply_adv_speed);
    CHECK(!plan->adv_slow);
    CHECK(!plan->apply_conn_params);
    CHECK(!plan->conn_params_fast);
}

static void test_usb_long_idle_stays_enabled(void)
{
    ble_power_policy_plan_t plan;

    /* USB LONG with an active connection stays enabled and applies fast params. */
    ble_power_policy_input_t usb_long = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = true,
        .adv_slow = false,
        .conn_params_fast = true,
        .connections_known = true,
        .active_connections = 2,
    };
    ble_power_policy_evaluate(&usb_long, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(!plan.restart_advertising_on_enable);
    CHECK(plan.apply_adv_speed);
    CHECK(!plan.adv_slow);
    CHECK(plan.apply_conn_params);
    CHECK(plan.conn_params_fast);

    /* USB LONG before BLE is ready enables BLE and restarts advertising. */
    ble_power_policy_input_t usb_wake = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = false,
        .adv_slow = false,
        .conn_params_fast = true,
        .connections_known = true,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&usb_wake, &plan);
    CHECK(plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(plan.restart_advertising_on_enable);
    CHECK(!plan.apply_adv_speed);
    CHECK(!plan.adv_slow);
    CHECK(!plan.apply_conn_params);
    CHECK(!plan.conn_params_fast);

    printf("PASS USB long idle remains BLE-enabled\n");
}

static void test_battery_long_idle_deinitializes_unconditionally(void)
{
    ble_power_policy_plan_t plan;

    /* Battery LONG with active connections still deinitializes BLE. */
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
    CHECK(plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(!plan.restart_advertising_on_enable);
    CHECK(!plan.apply_adv_speed);
    CHECK(!plan.adv_slow);
    CHECK(!plan.apply_conn_params);
    CHECK(!plan.conn_params_fast);

    /* Battery LONG with zero connections also deinitializes BLE. */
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

    /* Unknown connection count must not block battery long-idle deinit. */
    ble_power_policy_input_t battery_unknown = {
        .user_ble_enabled = true,
        .ble_enabled = false,
        .ble_ready = true,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = false,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&battery_unknown, &plan);
    CHECK(!plan.enable_ble);
    CHECK(plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(!plan.apply_adv_speed);
    CHECK(!plan.apply_conn_params);

    /* Already disabled battery LONG is a no-op. */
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
    check_all_noop(&plan);

    printf("PASS battery long idle deinitializes with active/zero/unknown connections\n");
}

static void test_battery_short_and_wake_profiles(void)
{
    ble_power_policy_plan_t plan;

    /* Battery SHORT keeps BLE enabled with slow params. */
    ble_power_policy_input_t battery_short = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = true,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = true,
        .active_connections = 1,
    };
    ble_power_policy_evaluate(&battery_short, &plan);
    CHECK(!plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(!plan.restart_advertising_on_enable);
    CHECK(plan.apply_adv_speed);
    CHECK(plan.adv_slow);
    CHECK(plan.apply_conn_params);
    CHECK(!plan.conn_params_fast);

    /* Battery ACTIVE keeps BLE enabled with fast params. */
    ble_power_policy_input_t battery_active = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = true,
        .adv_slow = false,
        .conn_params_fast = true,
        .connections_known = true,
        .active_connections = 1,
    };
    ble_power_policy_evaluate(&battery_active, &plan);
    CHECK(plan.apply_adv_speed);
    CHECK(!plan.adv_slow);
    CHECK(plan.apply_conn_params);
    CHECK(plan.conn_params_fast);

    /* Wake/activity after battery long-idle shutdown re-enables and advertises. */
    ble_power_policy_input_t battery_wake_fast = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = false,
        .adv_slow = false,
        .conn_params_fast = true,
        .connections_known = false,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&battery_wake_fast, &plan);
    CHECK(plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(plan.restart_advertising_on_enable);
    CHECK(!plan.adv_slow);
    CHECK(!plan.apply_adv_speed);
    CHECK(!plan.apply_conn_params);

    ble_power_policy_input_t battery_wake_slow = {
        .user_ble_enabled = true,
        .ble_enabled = true,
        .ble_ready = false,
        .adv_slow = true,
        .conn_params_fast = false,
        .connections_known = false,
        .active_connections = 0,
    };
    ble_power_policy_evaluate(&battery_wake_slow, &plan);
    CHECK(plan.enable_ble);
    CHECK(!plan.disable_ble);
    CHECK(!plan.keep_alive_for_connections);
    CHECK(plan.restart_advertising_on_enable);
    CHECK(plan.adv_slow);
    CHECK(!plan.apply_adv_speed);
    CHECK(!plan.apply_conn_params);

    printf("PASS battery SHORT/ACTIVE and wake profiles\n");
}

static void test_user_disabled_is_noop(void)
{
    static const ble_power_policy_input_t profiles[] = {
        { .ble_enabled = true,  .adv_slow = false, .conn_params_fast = true  },
        { .ble_enabled = true,  .adv_slow = true,  .conn_params_fast = false },
        { .ble_enabled = false, .adv_slow = true,  .conn_params_fast = false },
    };
    ble_power_policy_plan_t plan;

    for (size_t i = 0; i < sizeof(profiles) / sizeof(profiles[0]); i++) {
        for (int ready = 0; ready <= 1; ready++) {
            for (int active = 0; active <= 2; active++) {
                ble_power_policy_input_t input = profiles[i];
                input.user_ble_enabled = false;
                input.ble_ready = ready != 0;
                input.connections_known = active != 2;
                input.active_connections = (uint32_t)active;
                ble_power_policy_evaluate(&input, &plan);
                check_all_noop(&plan);
            }
        }
    }

    printf("PASS user-disabled BLE remains a total no-op\n");
}

int main(void)
{
    test_usb_long_idle_stays_enabled();
    test_battery_long_idle_deinitializes_unconditionally();
    test_battery_short_and_wake_profiles();
    test_user_disabled_is_noop();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All BLE power policy tests passed\n");
    return 0;
}
