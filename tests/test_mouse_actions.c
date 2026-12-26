#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "action.h"
#include "action_layer.h"
#include "debug.h"
#include "host.h"
#include "keyboard.h"
#include "keymap_const.h"
#include "mousekey.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/* Capture host mouse reports and satisfy action/timer linkages. */
static report_mouse_t captured_report;
static int send_count;
debug_config_t debug_config = {0};

void host_mouse_send(report_mouse_t *report)
{
    captured_report = *report;
    send_count++;
}

uint16_t timer_read(void) { return 0; }
uint16_t timer_elapsed(uint16_t last) { (void)last; return 16; }

/* Minimal keyboard/action stubs from action.c's transitive references. */
void clear_keys(void) {}
void clear_mods(void) {}
void clear_macro_mods(void) {}
void clear_weak_mods(void) {}
void add_key(uint8_t key) { (void)key; }
void del_key(uint8_t key) { (void)key; }
void add_mods(uint8_t mods) { (void)mods; }
void del_mods(uint8_t mods) { (void)mods; }
void add_weak_mods(uint8_t mods) { (void)mods; }
void del_weak_mods(uint8_t mods) { (void)mods; }
bool is_key_pressed(report_keyboard_t *keyboard_report, uint8_t key)
{
    (void)keyboard_report;
    (void)key;
    return false;
}
void send_keyboard_report(void) {}
void wait_ms(uint32_t ms) { (void)ms; }
report_keyboard_t keyboard_report;
uint8_t host_keyboard_leds(void) { return 0; }
void add_key_to_report(report_keyboard_t *report, uint8_t key) { (void)report; (void)key; }
void del_key_from_report(report_keyboard_t *report, uint8_t key) { (void)report; (void)key; }
void host_system_send(uint16_t report) { (void)report; }
void host_consumer_send(uint16_t report) { (void)report; }
void led_set(uint8_t leds) { (void)leds; }
uint8_t biton32(uint32_t bits)
{
    uint8_t layer = 0;
    for (uint8_t i = 0; i < 32; i++) {
        if (bits & ((uint32_t)1 << i)) {
            layer = i;
        }
    }
    return layer;
}

static void reset_capture(void)
{
    send_count = 0;
    memset(&captured_report, 0, sizeof(captured_report));
}

static action_t mouse_action(uint8_t code)
{
    action_t action = {.code = ACTION_MOUSEKEY(code)};
    return action;
}

static void run_action(action_t action, bool pressed)
{
    keyrecord_t record;
    memset(&record, 0, sizeof(record));
    record.event = (keyevent_t){
        .key = (keypos_t){.row = 0, .col = 0},
        .pressed = pressed,
        .time = 1,
    };
    process_action(&record, action);
}

static void select_layer(uint8_t layer)
{
    default_layer_state = 0;
    layer_state_set((layer_state_t)(1UL << layer));
    reset_capture();
}

static void reset_layers_and_mouse(void)
{
    default_layer_state = 0;
    layer_state_set(0);
    mousekey_reset();
    reset_capture();
}

static void check_zero_report(void)
{
    CHECK(captured_report.buttons == 0);
    CHECK(captured_report.x == 0);
    CHECK(captured_report.y == 0);
    CHECK(captured_report.v == 0);
    CHECK(captured_report.h == 0);
}

static void test_mouse_actions_execute_on_layers_0_1_2(void)
{
    CHECK(LAYERS == 3);

    for (uint8_t layer = 0; layer < LAYERS; layer++) {
        reset_layers_and_mouse();
        select_layer(layer);

        /* Button press and release execute directly on every default layer. */
        run_action(mouse_action(KC_MS_BTN1), true);
        CHECK(send_count == 1);
        CHECK(captured_report.buttons == MOUSE_BTN1);
        CHECK(captured_report.x == 0 && captured_report.y == 0);

        run_action(mouse_action(KC_MS_BTN1), false);
        CHECK(send_count == 2);
        CHECK(captured_report.buttons == 0);

        /* Relative cursor movement press and release. */
        run_action(mouse_action(KC_MS_RIGHT), true);
        CHECK(captured_report.x == 1 && captured_report.y == 0);
        run_action(mouse_action(KC_MS_RIGHT), false);
        CHECK(captured_report.x == 0 && captured_report.y == 0);

        /* Wheel and horizontal pan press and release. */
        run_action(mouse_action(KC_MS_WH_UP), true);
        CHECK(captured_report.v == 1 && captured_report.h == 0);
        run_action(mouse_action(KC_MS_WH_UP), false);
        CHECK(captured_report.v == 0);

        run_action(mouse_action(KC_MS_WH_RIGHT), true);
        CHECK(captured_report.h == 1 && captured_report.v == 0);
        run_action(mouse_action(KC_MS_WH_RIGHT), false);
        CHECK(captured_report.h == 0);

        /* Plain register/unregister paths are not gated by a mouse mode. */
        reset_capture();
        register_code(KC_MS_BTN2);
        CHECK(send_count == 1);
        CHECK(captured_report.buttons == MOUSE_BTN2);
        unregister_code(KC_MS_BTN2);
        CHECK(send_count == 2);
        CHECK(captured_report.buttons == 0);
    }
}

static void test_hold_diagonal_and_acceleration(void)
{
    reset_layers_and_mouse();
    select_layer(2);

    /* Holding two buttons keeps both pressed; releasing one leaves the other. */
    run_action(mouse_action(KC_MS_BTN1), true);
    run_action(mouse_action(KC_MS_BTN2), true);
    CHECK(captured_report.buttons == (MOUSE_BTN1 | MOUSE_BTN2));
    run_action(mouse_action(KC_MS_BTN1), false);
    CHECK(captured_report.buttons == MOUSE_BTN2);
    run_action(mouse_action(KC_MS_BTN2), false);
    CHECK(captured_report.buttons == 0);

    /* Adjacent directions held together produce diagonal movement. */
    run_action(mouse_action(KC_MS_UP), true);
    run_action(mouse_action(KC_MS_RIGHT), true);
    CHECK(captured_report.y == -1 && captured_report.x == 1);
    run_action(mouse_action(KC_MS_UP), false);
    CHECK(captured_report.y == 0 && captured_report.x == 1);
    run_action(mouse_action(KC_MS_RIGHT), false);
    CHECK(captured_report.x == 0 && captured_report.y == 0);

    /* Acceleration keycodes scale movement while held. */
    reset_capture();
    run_action(mouse_action(KC_MS_ACCEL1), true);
    run_action(mouse_action(KC_MS_RIGHT), true);
    CHECK(captured_report.x == 10);
    run_action(mouse_action(KC_MS_RIGHT), false);
    run_action(mouse_action(KC_MS_ACCEL1), false);
}

static void test_layer_switch_clears_held_mouse_state(void)
{
    reset_layers_and_mouse();
    select_layer(0);

    run_action(mouse_action(KC_MS_BTN1), true);
    run_action(mouse_action(KC_MS_RIGHT), true);
    CHECK(captured_report.buttons == MOUSE_BTN1);
    CHECK(captured_report.x == 1);

    /* Switching layers clears and emits a zero report before the new layer. */
    reset_capture();
    layer_state_set((layer_state_t)(1UL << 1));
    CHECK(send_count >= 1);
    check_zero_report();

    /* Releasing the old key after the switch cannot resurrect mouse state. */
    reset_capture();
    run_action(mouse_action(KC_MS_BTN1), false);
    CHECK(captured_report.buttons == 0);
    check_zero_report();

    /* Default layer changes use the same clear-and-zero path. */
    run_action(mouse_action(KC_MS_BTN2), true);
    CHECK(captured_report.buttons == MOUSE_BTN2);
    reset_capture();
    default_layer_set((layer_state_t)(1UL << 2));
    CHECK(send_count >= 1);
    check_zero_report();
}

int main(void)
{
    test_mouse_actions_execute_on_layers_0_1_2();
    test_hold_diagonal_and_acceleration();
    test_layer_switch_clears_held_mouse_state();

    if (failures) {
        fprintf(stderr, "mouse action tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS mouse action layer/route-independent execution and clear tests\n");
    return 0;
}
