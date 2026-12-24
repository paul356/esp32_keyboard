#include <stdio.h>
#include <stdint.h>

#include "boot_gate_policy.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static boot_gate_input_t usb_input(bool ready, uint64_t elapsed_ms)
{
    boot_gate_input_t input = {
        .usb_powered = true,
        .usb_ready = ready,
        .elapsed_ms = elapsed_ms,
        .timeout_ms = 2000u,
    };
    return input;
}

static boot_gate_input_t battery_input(bool ready, uint64_t elapsed_ms)
{
    boot_gate_input_t input = {
        .usb_powered = false,
        .usb_ready = ready,
        .elapsed_ms = elapsed_ms,
        .timeout_ms = 2000u,
    };
    return input;
}

static void test_usb_wait_before_ready_or_timeout(void)
{
    boot_gate_state_t state = {0};

    boot_gate_input_t not_ready_zero = usb_input(false, 0);
    CHECK(boot_gate_evaluate(&state, &not_ready_zero) == BOOT_GATE_WAIT);
    CHECK(!state.initialized);

    boot_gate_input_t not_ready_before_timeout = usb_input(false, 1999);
    CHECK(boot_gate_evaluate(&state, &not_ready_before_timeout) == BOOT_GATE_WAIT);
    CHECK(!state.initialized);

    printf("PASS USB powered waits before ready or timeout\n");
}

static void test_usb_ready_initializes_once(void)
{
    boot_gate_state_t state = {0};

    /* Both TinyUSB conditions (tud_ready && tud_mounted) are combined into usb_ready. */
    boot_gate_input_t ready = usb_input(true, 100);
    CHECK(boot_gate_evaluate(&state, &ready) == BOOT_GATE_INITIALIZE);
    CHECK(state.initialized);

    /* Repeated polling must not trigger a second initialization. */
    CHECK(boot_gate_evaluate(&state, &ready) == BOOT_GATE_ALREADY);
    boot_gate_input_t ready_later = usb_input(true, 500);
    CHECK(boot_gate_evaluate(&state, &ready_later) == BOOT_GATE_ALREADY);

    printf("PASS USB ready before timeout initializes once\n");
}

static void test_usb_timeout_fallback(void)
{
    boot_gate_state_t state_at_timeout = {0};
    boot_gate_input_t at_timeout = usb_input(false, 2000);
    CHECK(boot_gate_evaluate(&state_at_timeout, &at_timeout) == BOOT_GATE_INITIALIZE);
    CHECK(state_at_timeout.initialized);
    CHECK(boot_gate_evaluate(&state_at_timeout, &at_timeout) == BOOT_GATE_ALREADY);

    boot_gate_state_t state_after_timeout = {0};
    boot_gate_input_t after_timeout = usb_input(false, 2001);
    CHECK(boot_gate_evaluate(&state_after_timeout, &after_timeout) == BOOT_GATE_INITIALIZE);
    CHECK(state_after_timeout.initialized);
    CHECK(boot_gate_evaluate(&state_after_timeout, &after_timeout) == BOOT_GATE_ALREADY);

    /* Zero timeout also falls back immediately. */
    boot_gate_state_t state_zero_timeout = {0};
    boot_gate_input_t zero_timeout = {
        .usb_powered = true,
        .usb_ready = false,
        .elapsed_ms = 0,
        .timeout_ms = 0,
    };
    CHECK(boot_gate_evaluate(&state_zero_timeout, &zero_timeout) == BOOT_GATE_INITIALIZE);

    printf("PASS USB timeout fallback at and after boundary\n");
}

static void test_battery_initializes_immediately(void)
{
    boot_gate_state_t state = {0};

    /* Not ready and elapsed 0 must not wait on USB or timeout when battery powered. */
    boot_gate_input_t not_ready = battery_input(false, 0);
    CHECK(boot_gate_evaluate(&state, &not_ready) == BOOT_GATE_INITIALIZE);
    CHECK(state.initialized);
    CHECK(boot_gate_evaluate(&state, &not_ready) == BOOT_GATE_ALREADY);

    boot_gate_state_t ready_state = {0};
    boot_gate_input_t ready = battery_input(true, 0);
    CHECK(boot_gate_evaluate(&ready_state, &ready) == BOOT_GATE_INITIALIZE);
    CHECK(boot_gate_evaluate(&ready_state, &ready) == BOOT_GATE_ALREADY);

    printf("PASS battery powered initializes immediately without USB wait\n");
}

static void test_ready_and_timeout_boundary_race(void)
{
    /* Contract: a ready event at/after the timeout boundary still produces exactly one init. */
    boot_gate_state_t state = {0};
    boot_gate_input_t ready_at_timeout = usb_input(true, 2000);
    CHECK(boot_gate_evaluate(&state, &ready_at_timeout) == BOOT_GATE_INITIALIZE);
    CHECK(state.initialized);
    CHECK(boot_gate_evaluate(&state, &ready_at_timeout) == BOOT_GATE_ALREADY);
    boot_gate_input_t ready_later = usb_input(true, 2001);
    CHECK(boot_gate_evaluate(&state, &ready_later) == BOOT_GATE_ALREADY);

    /* Timeout fallback first, then enumeration becoming ready, must not double init. */
    boot_gate_state_t fallback_state = {0};
    boot_gate_input_t timed_out = usb_input(false, 2000);
    CHECK(boot_gate_evaluate(&fallback_state, &timed_out) == BOOT_GATE_INITIALIZE);
    boot_gate_input_t ready_after = usb_input(true, 2001);
    CHECK(boot_gate_evaluate(&fallback_state, &ready_after) == BOOT_GATE_ALREADY);

    printf("PASS ready/timeout boundary yields exactly one initialization\n");
}

static void test_invalid_arguments(void)
{
    boot_gate_input_t input = usb_input(false, 0);

    CHECK(boot_gate_evaluate(NULL, &input) == BOOT_GATE_ERROR);

    boot_gate_state_t state = {0};
    CHECK(boot_gate_evaluate(&state, NULL) == BOOT_GATE_ERROR);
    CHECK(!state.initialized);

    boot_gate_input_t ready = usb_input(true, 0);
    CHECK(boot_gate_evaluate(&state, &ready) == BOOT_GATE_INITIALIZE);
    CHECK(boot_gate_evaluate(&state, NULL) == BOOT_GATE_ERROR);
    CHECK(boot_gate_evaluate(&state, &ready) == BOOT_GATE_ALREADY);

    printf("PASS invalid arguments return BOOT_GATE_ERROR without changing state\n");
}

static void test_repeated_calls_idempotent(void)
{
    boot_gate_state_t state = {0};
    int initialize_count = 0;

    for (int i = 0; i < 10; i++) {
        boot_gate_input_t input = usb_input(false, 100);
        if (boot_gate_evaluate(&state, &input) == BOOT_GATE_INITIALIZE) {
            initialize_count++;
        }
    }
    CHECK(initialize_count == 0);

    boot_gate_input_t ready = usb_input(true, 200);
    for (int i = 0; i < 10; i++) {
        boot_gate_action_t action = boot_gate_evaluate(&state, &ready);
        if (action == BOOT_GATE_INITIALIZE) {
            initialize_count++;
        } else {
            CHECK(action == BOOT_GATE_ALREADY);
        }
    }
    CHECK(initialize_count == 1);
    CHECK(state.initialized);

    printf("PASS repeated polls after initialization are idempotent\n");
}

int main(void)
{
    test_usb_wait_before_ready_or_timeout();
    test_usb_ready_initializes_once();
    test_usb_timeout_fallback();
    test_battery_initializes_immediately();
    test_ready_and_timeout_boundary_race();
    test_invalid_arguments();
    test_repeated_calls_idempotent();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("All boot gate policy tests passed\n");
    return 0;
}
