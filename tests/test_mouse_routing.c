#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "debug.h"
#include "drv_loop.h"
#include "esp_err.h"
#include "esp_gap_ble_api.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "function_control.h"
#include "hal_ble.h"
#include "hid_desc.h"
#include "host.h"
#include "keyboard.h"
#include "keyboard_report.h"
#include "mousekey.h"
#include "mouse_report.h"
#include "nvs.h"
#include "nvs_io.h"
#include "report.h"
#include "report_target_policy.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/* Host stubs for the real keyboard_report.c / function_control.c path. */
typedef struct {
    int count;
    uint8_t instance;
    uint8_t report_id;
    uint16_t len;
    uint8_t data[MOUSE_REPORT_LEN];
} usb_capture_t;

static usb_capture_t usb_capture;
static int ble_posts;
static int ble_direct;
static uint8_t ble_post_data[MOUSE_REPORT_LEN];
static uint8_t ble_direct_data[MOUSE_REPORT_LEN];
static size_t ble_post_len;
static size_t ble_direct_len;
static uint32_t ble_post_generation;

static bool nvs_ble_enabled = true;
static bool usb_ready_flag = true;
static bool usb_hid_ready_flag = true;
static bool ble_ready_flag = true;
static bool ble_connected_flag = true;

static host_driver_t *registered_driver;
debug_config_t debug_config = {0};

void host_set_driver(host_driver_t *driver) { registered_driver = driver; }

host_driver_t *host_get_driver(void) { return registered_driver; }

void host_mouse_send(report_mouse_t *report)
{
    if (registered_driver && registered_driver->send_mouse) {
        registered_driver->send_mouse(report);
    }
}

bool tud_ready(void) { return usb_ready_flag; }
bool tud_mounted(void) { return usb_ready_flag; }
bool tud_hid_n_ready(uint8_t instance)
{
    (void)instance;
    return usb_hid_ready_flag;
}

bool tud_hid_n_report(uint8_t instance, uint8_t report_id, const void *report, uint16_t len)
{
    if (!usb_ready_flag || !usb_hid_ready_flag || instance != ITF_NUM_COMPOSITE) {
        return false;
    }
    usb_capture.count++;
    usb_capture.instance = instance;
    usb_capture.report_id = report_id;
    usb_capture.len = len;
    memset(usb_capture.data, 0, sizeof(usb_capture.data));
    if (len <= sizeof(usb_capture.data)) {
        memcpy(usb_capture.data, report, len);
    }
    return true;
}

bool is_ble_ready(void) { return ble_ready_flag; }
bool ble_hid_host_connected(void) { return ble_connected_flag; }

esp_err_t ble_hid_send_mouse_report(const uint8_t *report_data, size_t report_len)
{
    ble_direct++;
    ble_direct_len = report_len;
    memset(ble_direct_data, 0, sizeof(ble_direct_data));
    if (report_len <= sizeof(ble_direct_data)) {
        memcpy(ble_direct_data, report_data, report_len);
    }
    return ESP_OK;
}

esp_err_t ble_post_mouse_event(const uint8_t *report_data, size_t report_len, uint32_t generation)
{
    ble_posts++;
    ble_post_len = report_len;
    ble_post_generation = generation;
    memset(ble_post_data, 0, sizeof(ble_post_data));
    if (report_len <= sizeof(ble_post_data)) {
        memcpy(ble_post_data, report_data, report_len);
    }
    return ESP_OK;
}

esp_err_t ble_post_keyboard_event(const uint8_t *report_data, size_t report_len, bool nkro_bits)
{
    (void)report_data;
    (void)report_len;
    (void)nkro_bits;
    return ESP_OK;
}

/* Production function_control.c persistence/lifecycle stubs. */
static const uint8_t zero_irk[ESP_BT_OCTET16_LEN] = {0};

esp_err_t nvs_read_blob(const char *ns, const char *key, void *buffer, size_t *buf_size)
{
    (void)ns;
    if (strcmp(key, "BLE_enabled") == 0 && buffer != NULL && buf_size != NULL &&
        *buf_size >= sizeof(nvs_ble_enabled)) {
        memcpy(buffer, &nvs_ble_enabled, sizeof(nvs_ble_enabled));
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_write_blob(const char *ns, const char *key, const void *buffer, size_t buf_size)
{
    (void)ns;
    (void)key;
    (void)buffer;
    (void)buf_size;
    return ESP_OK;
}

uint32_t esp_random(void) { return 1; }

esp_err_t drv_loop_register_handler(esp_event_base_t event_base, int32_t event_id,
                                    esp_event_handler_t event_handler, void *event_handler_arg)
{
    (void)event_base;
    (void)event_id;
    (void)event_handler;
    (void)event_handler_arg;
    return ESP_OK;
}

esp_err_t wifi_update(wifi_mode_t mode, const char *ssid, const char *passwd)
{
    (void)mode;
    (void)ssid;
    (void)passwd;
    return ESP_OK;
}

esp_err_t init_ble_device(const char *adv_name)
{
    (void)adv_name;
    return ESP_OK;
}

esp_err_t deinit_ble_device(void) { return ESP_OK; }

esp_err_t led_ctrl_set_pattern(led_pattern_type_e pattern_type, uint32_t param1, uint32_t param2)
{
    (void)pattern_type;
    (void)param1;
    (void)param2;
    return ESP_OK;
}

/* Instrumented BLE switch mutations reached by function_control.c. */
static int set_active_connection_calls;
static uint16_t active_connection_seen_id;
static usb_capture_t usb_at_set_active_connection;
static target_conn_e target_at_set_active_connection;

static bool broadcast_mode_value;
static int broadcast_read_calls;
static int broadcast_write_calls;
static bool broadcast_write_seen_value;
static int ble_direct_at_broadcast_write;
static size_t ble_direct_len_at_broadcast_write;
static uint8_t ble_direct_data_at_broadcast_write[MOUSE_REPORT_LEN];
static bool watch_broadcast_generation;
static uint32_t watched_broadcast_generation;
static bool watched_generation_current_at_broadcast_write;

esp_err_t ble_hid_set_active_connection(uint16_t conn_id)
{
    set_active_connection_calls++;
    active_connection_seen_id = conn_id;
    usb_at_set_active_connection = usb_capture;
    target_at_set_active_connection = get_report_target();
    return ESP_OK;
}

esp_err_t ble_hid_is_broadcast_mode(bool *enabled)
{
    broadcast_read_calls++;
    if (enabled != NULL) {
        *enabled = broadcast_mode_value;
    }
    return ESP_OK;
}

esp_err_t ble_hid_set_broadcast_mode(bool enabled)
{
    broadcast_write_calls++;
    broadcast_write_seen_value = enabled;
    ble_direct_at_broadcast_write = ble_direct;
    ble_direct_len_at_broadcast_write = ble_direct_len;
    memset(ble_direct_data_at_broadcast_write, 0, sizeof(ble_direct_data_at_broadcast_write));
    if (ble_direct_len <= sizeof(ble_direct_data_at_broadcast_write)) {
        memcpy(ble_direct_data_at_broadcast_write, ble_direct_data, ble_direct_len);
    }
    if (watch_broadcast_generation) {
        watched_generation_current_at_broadcast_write =
            keyboard_mouse_generation_is_current(watched_broadcast_generation);
    }
    return ESP_OK;
}

bool keyboard_gui_handle_key_input(uint8_t mods, uint8_t *scan_code, int code_len, bool nkro_bits)
{
    (void)mods;
    (void)scan_code;
    (void)code_len;
    (void)nkro_bits;
    return false;
}

bool is_caps_on(void) { return false; }
bool is_boot_protocol(void) { return false; }

int64_t esp_timer_get_time(void) { return 0; }
void *xTaskGetCurrentTaskHandle(void) { static int task; return &task; }
void wait_ms(uint32_t ms) { (void)ms; }

uint16_t timer_read(void) { return 0; }
uint16_t timer_elapsed(uint16_t last) { (void)last; return 16; }

static void clear_captures(void)
{
    memset(&usb_capture, 0, sizeof(usb_capture));
    ble_posts = 0;
    ble_direct = 0;
    memset(ble_post_data, 0, sizeof(ble_post_data));
    memset(ble_direct_data, 0, sizeof(ble_direct_data));
    ble_post_len = 0;
    ble_direct_len = 0;
    ble_post_generation = 0;
}

static void reset_switch_probes(void)
{
    set_active_connection_calls = 0;
    active_connection_seen_id = 0;
    memset(&usb_at_set_active_connection, 0, sizeof(usb_at_set_active_connection));
    target_at_set_active_connection = TARGET_BUTT;

    broadcast_mode_value = false;
    broadcast_read_calls = 0;
    broadcast_write_calls = 0;
    broadcast_write_seen_value = false;
    ble_direct_at_broadcast_write = 0;
    ble_direct_len_at_broadcast_write = 0;
    memset(ble_direct_data_at_broadcast_write, 0, sizeof(ble_direct_data_at_broadcast_write));
    watch_broadcast_generation = false;
    watched_broadcast_generation = 0;
    watched_generation_current_at_broadcast_write = false;
}

static bool bytes_are_zero(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

static void check_usb_zero_capture(const usb_capture_t *capture)
{
    CHECK(capture->count == 1);
    CHECK(capture->instance == ITF_NUM_COMPOSITE);
    CHECK(capture->report_id == REPORT_ID_MOUSE);
    CHECK(capture->report_id == 2);
    CHECK(capture->len == MOUSE_REPORT_LEN);
    CHECK(bytes_are_zero(capture->data, MOUSE_REPORT_LEN));
}

static void check_usb_zero_report(void)
{
    check_usb_zero_capture(&usb_capture);
}

static void check_ble_direct_zero_report(void)
{
    CHECK(ble_direct == 1);
    CHECK(ble_direct_len == MOUSE_REPORT_LEN);
    CHECK(bytes_are_zero(ble_direct_data, MOUSE_REPORT_LEN));
}

static void set_environment(target_conn_e target, bool usb_ready, bool ble_enabled,
                            bool ble_ready, bool ble_connected)
{
    mousekey_reset();
    clear_captures();
    reset_switch_probes();

    usb_ready_flag = usb_ready;
    usb_hid_ready_flag = true;
    ble_ready_flag = ble_ready;
    ble_connected_flag = ble_connected;
    nvs_ble_enabled = ble_enabled;

    CHECK(restore_saved_state() == ESP_OK);
    CHECK(is_ble_enabled() == ble_enabled);

    if (target != TARGET_USB) {
        const uint8_t *irk = target == TARGET_BLE ? zero_irk : NULL;
        uint32_t irk_len = target == TARGET_BLE ? ESP_BT_OCTET16_LEN : 0;
        CHECK(update_report_target(target, irk, irk_len) == ESP_OK);
    }
    CHECK(get_report_target() == target);

    mousekey_reset();
    clear_captures();
    reset_switch_probes();
}

static void release_locked(void)
{
    keyboard_mouse_lock();
    keyboard_mouse_release_locked();
    keyboard_mouse_unlock();
}

static void test_usb_to_ble_route_switch_releases_old_route(void)
{
    set_environment(TARGET_USB, true, true, true, true);

    mousekey_on(KC_MS_BTN1);
    mousekey_send();
    CHECK(usb_capture.count == 1);
    CHECK(usb_capture.instance == ITF_NUM_COMPOSITE);
    CHECK(usb_capture.report_id == REPORT_ID_MOUSE);
    CHECK(usb_capture.len == MOUSE_REPORT_LEN);
    CHECK(usb_capture.data[0] == MOUSE_BTN1);
    CHECK(ble_posts == 0 && ble_direct == 0);

    /* Production route switch releases through the old route before mutating. */
    clear_captures();
    CHECK(update_report_target(TARGET_BLE, zero_irk, ESP_BT_OCTET16_LEN) == ESP_OK);
    CHECK(get_report_target() == TARGET_BLE);
    CHECK(memcmp(get_ble_irk(), zero_irk, ESP_BT_OCTET16_LEN) == 0);
    check_usb_zero_report();
    CHECK(ble_posts == 0 && ble_direct == 0);

    /* After switching to BLE, new mouse reports go to BLE only. */
    clear_captures();
    mousekey_on(KC_MS_BTN2);
    mousekey_send();
    CHECK(usb_capture.count == 0);
    CHECK(ble_posts == 1 && ble_direct == 0);
    CHECK(ble_post_len == MOUSE_REPORT_LEN);
    CHECK(ble_post_data[0] == MOUSE_BTN2);
    uint32_t stale_generation = ble_post_generation;
    CHECK(keyboard_mouse_generation_is_current(stale_generation));

    /* Releasing before switching BLE back to USB cancels queued reports and
     * sends the zero report synchronously through the old BLE route. */
    clear_captures();
    CHECK(update_report_target(TARGET_USB, NULL, 0) == ESP_OK);
    CHECK(get_report_target() == TARGET_USB);
    CHECK(usb_capture.count == 0);
    CHECK(ble_posts == 0);
    check_ble_direct_zero_report();
    CHECK(!keyboard_mouse_generation_is_current(stale_generation));
}

static void test_update_ble_report_target_conn_releases_first(void)
{
    set_environment(TARGET_USB, true, true, true, true);

    mousekey_on(KC_MS_BTN1);
    mousekey_send();
    CHECK(usb_capture.count == 1);
    CHECK(usb_capture.data[0] == MOUSE_BTN1);
    clear_captures();
    reset_switch_probes();

    CHECK(update_ble_report_target_conn(7, zero_irk, ESP_BT_OCTET16_LEN) == ESP_OK);
    CHECK(get_report_target() == TARGET_BLE);
    CHECK(memcmp(get_ble_irk(), zero_irk, ESP_BT_OCTET16_LEN) == 0);

    /* At the connection mutation the old route already received the zero
     * report and the target was still unchanged. */
    CHECK(set_active_connection_calls == 1);
    CHECK(active_connection_seen_id == 7);
    CHECK(target_at_set_active_connection == TARGET_USB);
    check_usb_zero_capture(&usb_at_set_active_connection);
    CHECK(usb_capture.count == 1);
    check_usb_zero_report();
    CHECK(ble_posts == 0 && ble_direct == 0);
}

static void test_broadcast_mouse_routing_and_release(void)
{
    set_environment(TARGET_BROADCAST, true, true, true, true);

    mousekey_on(KC_MS_RIGHT);
    mousekey_send();
    CHECK(usb_capture.count == 1 && usb_capture.report_id == REPORT_ID_MOUSE);
    CHECK(usb_capture.data[1] == 1);
    CHECK(ble_posts == 1 && ble_direct == 0);
    CHECK(ble_post_len == MOUSE_REPORT_LEN && ble_post_data[1] == 1);

    clear_captures();
    release_locked();
    check_usb_zero_report();
    check_ble_direct_zero_report();
    CHECK(ble_posts == 0);
}

static void test_toggle_ble_broadcast_mode_releases_first(void)
{
    set_environment(TARGET_BLE, true, true, true, true);

    mousekey_on(KC_MS_BTN2);
    mousekey_send();
    CHECK(usb_capture.count == 0);
    CHECK(ble_posts == 1 && ble_post_data[0] == MOUSE_BTN2);
    uint32_t stale_generation = ble_post_generation;
    CHECK(keyboard_mouse_generation_is_current(stale_generation));

    clear_captures();
    reset_switch_probes();
    broadcast_mode_value = false;
    watch_broadcast_generation = true;
    watched_broadcast_generation = stale_generation;

    bool enabled = false;
    CHECK(toggle_ble_broadcast_mode(&enabled) == ESP_OK);
    CHECK(enabled == true);
    CHECK(get_report_target() == TARGET_BLE);
    CHECK(broadcast_read_calls == 1);
    CHECK(broadcast_write_calls == 1);
    CHECK(broadcast_write_seen_value == true);

    /* At the broadcast mutation the held mouse state was already released
     * with a synchronous zero report through the old route. */
    CHECK(ble_direct_at_broadcast_write == 1);
    CHECK(ble_direct_len_at_broadcast_write == MOUSE_REPORT_LEN);
    CHECK(bytes_are_zero(ble_direct_data_at_broadcast_write, MOUSE_REPORT_LEN));
    CHECK(!watched_generation_current_at_broadcast_write);
    CHECK(!keyboard_mouse_generation_is_current(stale_generation));
    CHECK(ble_posts == 0);
    CHECK(usb_capture.count == 0);
}

static void test_ble_deinit_clears_state_without_posting(void)
{
    set_environment(TARGET_BLE, true, true, true, true);

    mousekey_on(KC_MS_BTN3);
    mousekey_send();
    CHECK(usb_capture.count == 0);
    CHECK(ble_posts == 1 && ble_post_data[0] == MOUSE_BTN3);
    uint32_t stale_generation = ble_post_generation;

    /* BLE begins deinit: ready is cleared before state release. */
    clear_captures();
    ble_ready_flag = false;
    ble_connected_flag = false;
    release_locked();

    CHECK(usb_capture.count == 0);
    CHECK(ble_posts == 0);
    CHECK(ble_direct == 0);
    CHECK(!keyboard_mouse_generation_is_current(stale_generation));
}

static void test_usb_target_with_ble_disabled_uses_composite_report_id_2(void)
{
    set_environment(TARGET_USB, true, false, false, false);

    mousekey_on(KC_MS_WH_LEFT);
    mousekey_send();
    CHECK(usb_capture.count == 1);
    CHECK(usb_capture.instance == ITF_NUM_COMPOSITE);
    CHECK(usb_capture.report_id == REPORT_ID_MOUSE);
    CHECK(usb_capture.len == MOUSE_REPORT_LEN);
    CHECK(usb_capture.data[4] == (uint8_t)-1);
    CHECK(ble_posts == 0 && ble_direct == 0);

    clear_captures();
    release_locked();
    check_usb_zero_report();
}

int main(void)
{
    CHECK(REPORT_ID_MOUSE == 2);
    register_keyboard_reporter();

    test_usb_to_ble_route_switch_releases_old_route();
    test_update_ble_report_target_conn_releases_first();
    test_broadcast_mouse_routing_and_release();
    test_toggle_ble_broadcast_mode_releases_first();
    test_ble_deinit_clears_state_without_posting();
    test_usb_target_with_ble_disabled_uses_composite_report_id_2();

    if (failures) {
        fprintf(stderr, "mouse routing tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS mouse report ID 2 routing and production switch-ordering tests\n");
    return 0;
}
