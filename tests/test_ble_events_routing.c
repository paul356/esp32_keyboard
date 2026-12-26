#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ble_device.h"
#include "ble_events.h"
#include "ble_events_prv.h"
#include "drv_loop.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_hidd.h"
#include "hal_ble.h"
#include "hid_desc.h"
#include "report.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/* Production ble_events.c handlers, reached through drv_loop_* stubs. */
enum {
    TEST_EVENT_BATTERY = 0,
    TEST_EVENT_KEYBOARD = 1,
    TEST_EVENT_MOUSE = 2,
    TEST_EVENT_CLEAR_BONDS = 3,
    TEST_EVENT_COUNT = 4,
};

static esp_event_handler_t handlers[TEST_EVENT_COUNT];
static esp_hidd_dev_t *fake_hid_dev = (esp_hidd_dev_t *)(uintptr_t)0x1234;
static bool ble_ready = true;
static bool ble_connected = true;
static int lock_depth;
static uint32_t current_generation;

typedef struct {
    int count;
    esp_hidd_dev_t *dev;
    size_t map_index;
    size_t report_id;
    size_t length;
    uint8_t data[32];
} input_capture_t;

static input_capture_t input_capture;
static int battery_calls;
static uint8_t battery_level;

static void clear_input_capture(void)
{
    memset(&input_capture, 0, sizeof(input_capture));
}

esp_err_t drv_loop_register_handler(esp_event_base_t event_base, int32_t event_id,
                                    esp_event_handler_t event_handler, void *event_handler_arg)
{
    (void)event_base;
    (void)event_handler_arg;
    if (event_id >= 0 && event_id < TEST_EVENT_COUNT) {
        handlers[event_id] = event_handler;
    }
    return ESP_OK;
}

esp_err_t drv_loop_post_event(esp_event_base_t event_base, int32_t event_id,
                              const void *event_data, size_t event_data_size,
                              TickType_t ticks_to_wait)
{
    (void)event_data_size;
    (void)ticks_to_wait;
    if (event_id >= 0 && event_id < TEST_EVENT_COUNT && handlers[event_id] != NULL) {
        handlers[event_id](NULL, event_base, event_id, (void *)event_data);
    }
    return ESP_OK;
}

void ble_hid_lock_init(void)
{
}

bool ble_hid_lock(void)
{
    lock_depth++;
    return true;
}

void ble_hid_unlock(void)
{
    lock_depth--;
}

esp_hidd_dev_t *ble_get_hid_dev(void)
{
    return fake_hid_dev;
}

bool is_ble_ready(void)
{
    return ble_ready;
}

bool esp_hidd_dev_connected(esp_hidd_dev_t *dev)
{
    return dev == fake_hid_dev && ble_connected;
}

esp_err_t esp_hidd_dev_input_set(esp_hidd_dev_t *dev, size_t map_index, size_t report_id,
                                 uint8_t *data, size_t length)
{
    input_capture.count++;
    input_capture.dev = dev;
    input_capture.map_index = map_index;
    input_capture.report_id = report_id;
    input_capture.length = length;
    memset(input_capture.data, 0, sizeof(input_capture.data));
    if (data != NULL && length <= sizeof(input_capture.data)) {
        memcpy(input_capture.data, data, length);
    }
    return ESP_OK;
}

esp_err_t esp_hidd_dev_battery_set(esp_hidd_dev_t *dev, uint8_t level)
{
    (void)dev;
    battery_calls++;
    battery_level = level;
    return ESP_OK;
}

bool keyboard_mouse_generation_is_current(uint32_t generation)
{
    return generation == current_generation;
}

esp_err_t ble_clear_all_bonds(void)
{
    return ESP_OK;
}

static void test_event_registration(void)
{
    CHECK(ble_events_init() == ESP_OK);
    for (int i = 0; i < TEST_EVENT_COUNT; i++) {
        CHECK(handlers[i] != NULL);
    }
}

static void test_keyboard_key_and_nkro_routing(void)
{
    uint8_t report_6kro[8] = { 0x02, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00 };
    uint8_t report_nkro[MAX_REPORT_LEN] = { 0x02, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                            0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F };

    CHECK(sizeof(report_nkro) == 16U);

    clear_input_capture();
    CHECK(ble_post_keyboard_event(report_6kro, sizeof(report_6kro), false) == ESP_OK);
    CHECK(lock_depth == 0);
    CHECK(input_capture.count == 1);
    CHECK(input_capture.dev == fake_hid_dev);
    CHECK(input_capture.map_index == BLE_HID_REPORT_MAP_INDEX);
    CHECK(input_capture.map_index == 0);
    CHECK(input_capture.report_id == REPORT_ID_KEYBOARD);
    CHECK(input_capture.report_id == 1);
    CHECK(input_capture.length == sizeof(report_6kro));
    CHECK(memcmp(input_capture.data, report_6kro, sizeof(report_6kro)) == 0);

    clear_input_capture();
    CHECK(ble_post_keyboard_event(report_nkro, sizeof(report_nkro), true) == ESP_OK);
    CHECK(lock_depth == 0);
    CHECK(input_capture.count == 1);
    CHECK(input_capture.map_index == 0);
    CHECK(input_capture.report_id == REPORT_ID_NKRO);
    CHECK(input_capture.report_id == 5);
    CHECK(input_capture.length == sizeof(report_nkro));
    CHECK(memcmp(input_capture.data, report_nkro, sizeof(report_nkro)) == 0);

    /* Zero report releases must use the same keyboard report ID 1. */
    uint8_t zero_report[8] = { 0 };
    clear_input_capture();
    CHECK(ble_post_keyboard_event(zero_report, sizeof(zero_report), false) == ESP_OK);
    CHECK(input_capture.count == 1);
    CHECK(input_capture.map_index == 0);
    CHECK(input_capture.report_id == REPORT_ID_KEYBOARD);
    CHECK(input_capture.length == sizeof(zero_report));
    for (size_t i = 0; i < sizeof(zero_report); i++) {
        CHECK(input_capture.data[i] == 0);
    }
}

static void test_mouse_routing(void)
{
    uint8_t report[MOUSE_REPORT_LEN] = { 0x01, 0xFE, 0x02, 0x00, 0xFF };

    current_generation = 7;
    clear_input_capture();
    CHECK(ble_post_mouse_event(report, sizeof(report), current_generation) == ESP_OK);
    CHECK(lock_depth == 0);
    CHECK(input_capture.count == 1);
    CHECK(input_capture.dev == fake_hid_dev);
    CHECK(input_capture.map_index == BLE_HID_REPORT_MAP_INDEX);
    CHECK(input_capture.map_index == 0);
    CHECK(input_capture.report_id == REPORT_ID_MOUSE);
    CHECK(input_capture.report_id == 2);
    CHECK(input_capture.length == sizeof(report));
    CHECK(memcmp(input_capture.data, report, sizeof(report)) == 0);

    /* A queued mouse report from an older route generation must be dropped. */
    current_generation = 8;
    clear_input_capture();
    CHECK(ble_post_mouse_event(report, sizeof(report), 7) == ESP_OK);
    CHECK(input_capture.count == 0);
    CHECK(lock_depth == 0);

    /* Disconnected host: handler must not touch the HID device. */
    current_generation = 9;
    ble_connected = false;
    clear_input_capture();
    CHECK(ble_post_mouse_event(report, sizeof(report), current_generation) == ESP_OK);
    CHECK(input_capture.count == 0);
    ble_connected = true;

    /* BLE not ready: posting is rejected before the event loop. */
    ble_ready = false;
    clear_input_capture();
    CHECK(ble_post_mouse_event(report, sizeof(report), current_generation) == ESP_ERR_INVALID_STATE);
    CHECK(input_capture.count == 0);
    ble_ready = true;
}

static void test_guards_and_battery(void)
{
    uint8_t report[8] = { 0 };

    CHECK(ble_post_keyboard_event(NULL, sizeof(report), false) == ESP_ERR_INVALID_ARG);
    CHECK(ble_post_keyboard_event(report, 0, false) == ESP_ERR_INVALID_ARG);
    uint8_t oversized[MAX_REPORT_LEN + 1] = { 0 };
    CHECK(ble_post_keyboard_event(oversized, sizeof(oversized), false) == ESP_ERR_INVALID_ARG);

    ble_connected = false;
    clear_input_capture();
    CHECK(ble_post_keyboard_event(report, sizeof(report), false) == ESP_OK);
    CHECK(input_capture.count == 0);
    ble_connected = true;

    ble_ready = false;
    clear_input_capture();
    CHECK(ble_post_keyboard_event(report, sizeof(report), false) == ESP_OK);
    CHECK(input_capture.count == 0);
    ble_ready = true;

    battery_calls = 0;
    CHECK(ble_post_battery_event(73) == ESP_OK);
    CHECK(battery_calls == 1);
    CHECK(battery_level == 73);
}

int main(void)
{
    test_event_registration();
    test_keyboard_key_and_nkro_routing();
    test_mouse_routing();
    test_guards_and_battery();

    if (failures) {
        fprintf(stderr, "BLE event routing tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS BLE event map index 0 and report IDs 1/5/2 routing tests\n");
    return 0;
}
