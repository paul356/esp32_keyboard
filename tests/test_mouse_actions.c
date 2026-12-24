#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "action.h"
#include "action_layer.h"
#include "debug.h"
#include "host.h"
#include "keyboard.h"
#include "keymap_const.h"
#include "mouse_mode.h"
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

static void reset_layers_and_mouse(void)
{
    default_layer_state = 0;
    layer_state_set(0);
    mousekey_reset();
    reset_capture();
}

static void test_pure_mode_decision(void)
{
    CHECK(!mouse_mode_active(0, 0));
    CHECK(!mouse_mode_active(1UL << 1, 0));
    CHECK(mouse_mode_active(1UL << MOUSE_LAYER, 0));
    CHECK(mouse_mode_active(0, 1UL << MOUSE_LAYER));
    CHECK(mouse_mode_active(1UL << MOUSE_LAYER, 1UL << MOUSE_LAYER));
}

static void test_mouse_actions_ignored_outside_mode(void)
{
    reset_layers_and_mouse();
    CHECK(!mouse_mode_active(layer_state, default_layer_state));

    run_action(mouse_action(KC_MS_BTN1), true);
    CHECK(send_count == 0);
    CHECK(captured_report.buttons == 0);

    run_action(mouse_action(KC_MS_BTN1), false);
    CHECK(send_count == 0);
    CHECK(captured_report.buttons == 0);

    run_action(mouse_action(KC_MS_RIGHT), true);
    CHECK(send_count == 0);
    CHECK(captured_report.x == 0);
}

static void test_default_layer_mouse_mode_guard(void)
{
    reset_layers_and_mouse();
    default_layer_state = (layer_state_t)1 << MOUSE_LAYER;
    CHECK(mouse_mode_active(layer_state, default_layer_state));

    run_action(mouse_action(KC_MS_BTN2), true);
    CHECK(send_count == 1);
    CHECK(captured_report.buttons == MOUSE_BTN2);

    run_action(mouse_action(KC_MS_BTN2), false);
    CHECK(send_count == 2);
    CHECK(captured_report.buttons == 0);
    default_layer_state = 0;
}

static void test_tg3_layer_exit_clears_mouse_state(void)
{
    reset_layers_and_mouse();

    // Real TG(3) action: layer toggles on release via ACTION_LAYER_TOGGLE.
    action_t tg3 = {.code = ACTION_LAYER_TOGGLE(MOUSE_LAYER)};
    run_action(tg3, true);
    CHECK(layer_state == 0); // ON_RELEASE operation
    run_action(tg3, false);
    CHECK(mouse_mode_active(layer_state, default_layer_state));

    // Press and hold left button in Mouse mode.
    run_action(mouse_action(KC_MS_BTN1), true);
    CHECK(captured_report.buttons == MOUSE_BTN1);
    CHECK(send_count > 0);

    // Exit Mouse mode through TG(3): real layer_state_set() must clear and send 0.
    reset_capture();
    run_action(tg3, true);
    run_action(tg3, false);
    CHECK(!mouse_mode_active(layer_state, default_layer_state));
    CHECK(send_count >= 1);
    CHECK(captured_report.buttons == 0);
    CHECK(captured_report.x == 0);
    CHECK(captured_report.y == 0);
    CHECK(captured_report.v == 0);
    CHECK(captured_report.h == 0);

    // Releasing the held mouse key after exit is ignored and emits nothing.
    reset_capture();
    run_action(mouse_action(KC_MS_BTN1), false);
    CHECK(send_count == 0);
    CHECK(captured_report.buttons == 0);
}

int main(void)
{
    test_pure_mode_decision();
    test_mouse_actions_ignored_outside_mode();
    test_default_layer_mouse_mode_guard();
    test_tg3_layer_exit_clears_mouse_state();

    if (failures) {
        fprintf(stderr, "mouse action tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS mouse mode guard and TG(3) layer-exit clear tests\n");
    return 0;
}
