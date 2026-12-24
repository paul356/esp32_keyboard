#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "host.h"
#include "debug.h"
#include "mousekey.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/* Minimal host/timer/debug stubs for driving the real mousekey state machine. */
static report_mouse_t captured_report;
static int send_count;
static uint16_t now_ms;

debug_config_t debug_config = {0};

void host_mouse_send(report_mouse_t *report)
{
    captured_report = *report;
    send_count++;
}

uint16_t timer_read(void) { return now_ms; }

uint16_t timer_elapsed(uint16_t last) { return (uint16_t)(now_ms - last); }

static void reset_send_capture(void)
{
    send_count = 0;
    memset(&captured_report, 0, sizeof(captured_report));
}

static void test_button_press_and_release(void)
{
    mousekey_clear();
    reset_send_capture();

    mousekey_on(KC_MS_BTN1);
    mousekey_send();
    CHECK(send_count == 1);
    CHECK(captured_report.buttons == MOUSE_BTN1);
    CHECK(captured_report.x == 0 && captured_report.y == 0);

    mousekey_off(KC_MS_BTN1);
    mousekey_send();
    CHECK(send_count == 2);
    CHECK(captured_report.buttons == 0);
    CHECK(captured_report.x == 0 && captured_report.y == 0);

    reset_send_capture();
    mousekey_on(KC_MS_BTN2);
    mousekey_send();
    CHECK(captured_report.buttons == MOUSE_BTN2);
    mousekey_off(KC_MS_BTN2);
    mousekey_send();
    CHECK(captured_report.buttons == 0);
}

static void test_movement_acceleration_and_stop(void)
{
    mousekey_clear();
    reset_send_capture();
    now_ms = 100;

    mousekey_on(KC_MS_RIGHT);
    mousekey_send();
    CHECK(send_count == 1);
    CHECK(captured_report.x == 1);
    CHECK(captured_report.y == 0);

    int prev = 1;
    for (int i = 0; i < 60; i++) {
        now_ms += 11; /* slightly above the ~10 ms repeat interval */
        reset_send_capture();
        mousekey_task();
        if (send_count) {
            CHECK(captured_report.x >= 1);
            CHECK(captured_report.x <= MOUSEKEY_MAX_SPEED);
            CHECK(captured_report.x <= 127);
            CHECK(captured_report.x >= prev);
            prev = captured_report.x;
        }
    }
    CHECK(prev == MOUSEKEY_MAX_SPEED);
    CHECK(MOUSEKEY_MAX_SPEED <= 20 && MOUSEKEY_MAX_SPEED >= 15);

    /* Release stops immediately and no further reports drift out. */
    mousekey_off(KC_MS_RIGHT);
    mousekey_send();
    CHECK(captured_report.x == 0);
    CHECK(captured_report.y == 0);

    reset_send_capture();
    for (int i = 0; i < 5; i++) {
        now_ms += 11;
        mousekey_task();
    }
    CHECK(send_count == 0);
}

static void test_diagonal_and_mode_exit(void)
{
    mousekey_clear();
    reset_send_capture();
    now_ms = 500;

    mousekey_on(KC_MS_UP);
    mousekey_on(KC_MS_RIGHT);
    mousekey_send();
    CHECK(captured_report.x == 1);
    CHECK(captured_report.y == -1);

    for (int i = 0; i < 60; i++) {
        now_ms += 11;
        mousekey_task();
    }
    CHECK(captured_report.x > 0 && captured_report.x <= MOUSEKEY_MAX_SPEED);
    CHECK(captured_report.y < 0 && captured_report.y >= -MOUSEKEY_MAX_SPEED);

    mousekey_off(KC_MS_UP);
    mousekey_off(KC_MS_RIGHT);
    mousekey_send();
    CHECK(captured_report.x == 0);
    CHECK(captured_report.y == 0);

    /* Mode exit clears held buttons/motion and acceleration state. */
    mousekey_clear();
    now_ms = 900;
    mousekey_on(KC_MS_BTN2);
    mousekey_on(KC_MS_LEFT);
    mousekey_send();
    CHECK(captured_report.buttons == MOUSE_BTN2);
    CHECK(captured_report.x < 0);

    mousekey_clear();
    mousekey_send();
    CHECK(captured_report.buttons == 0);
    CHECK(captured_report.x == 0);
    CHECK(captured_report.y == 0);
    CHECK(captured_report.v == 0);
    CHECK(captured_report.h == 0);

    /* After reset the next press starts at 1 px, not the previous accelerated speed. */
    mousekey_on(KC_MS_RIGHT);
    mousekey_send();
    CHECK(captured_report.x == 1);
    mousekey_clear();
    mousekey_send();
}

int main(void)
{
    test_button_press_and_release();
    test_movement_acceleration_and_stop();
    test_diagonal_and_mode_exit();
    if (failures) {
        fprintf(stderr, "mousekey tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS mousekey button/movement/acceleration/reset tests\n");
    return 0;
}
