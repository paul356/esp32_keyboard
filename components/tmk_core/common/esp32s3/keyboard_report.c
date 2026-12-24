#include "host.h"
#include "keyboard_report.h"
#include "wait.h"
#include "tinyusb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "hal_ble.h"
#include "ble_events.h"  // Include BLE-specific events
#include "keyboard_gui.h"
#include "hid_desc.h"
#include "keycode_config.h"
#include "report.h"
#include "function_control.h"
#include "mousekey.h"
#include "mouse_report.h"
#include "mouse_session.h"

#define USB_MOUSE_SEND_RETRIES 5

static uint32_t s_mouse_route_generation = 1;
static bool s_mouse_force_direct_send = false;
static volatile void *s_output_owner = NULL;
static volatile bool s_output_failed = false;

static void send_keyboard_to_queue(report_keyboard_t*);
static void send_mouse_to_queue(report_mouse_t*);
static uint8_t keyboard_leds_status(void);
static host_driver_t keyboard_driver = {
    .keyboard_leds = keyboard_leds_status,
    .send_keyboard = send_keyboard_to_queue,
    .send_mouse = send_mouse_to_queue,
};

int register_keyboard_reporter(void)
{
    mouse_session_lock_init();
    host_set_driver(&keyboard_driver);
    return 0;
}

bool keyboard_report_target_ready(target_conn_e target)
{
    return report_target_is_ready(target, tud_ready(),
                                  is_ble_enabled(), ble_hid_host_connected());
}

bool keyboard_report_output_ready(void)
{
    return keyboard_report_target_ready(get_report_target());
}

static bool keyboard_output_on_current_task(void)
{
    return s_output_owner != NULL &&
           s_output_owner == (void *)xTaskGetCurrentTaskHandle();
}

void keyboard_report_output_begin(void)
{
    s_output_failed = false;
    s_output_owner = (void *)xTaskGetCurrentTaskHandle();
}

bool keyboard_report_output_end(void)
{
    bool ok = !s_output_failed;
    s_output_owner = NULL;
    s_output_failed = false;
    return ok;
}

static bool send_usb_output_report(int intf_num, int report_id,
                                   const uint8_t *report, uint8_t report_len)
{
    uint64_t start_us = (uint64_t)esp_timer_get_time();
    for (;;) {
        uint64_t now_us = (uint64_t)esp_timer_get_time();
        uint64_t elapsed_us = now_us >= start_us ? now_us - start_us : 0u;
        uint32_t elapsed_ms = (uint32_t)(elapsed_us / 1000u);
        bool usb_ready = tud_ready();
        bool hid_ready = usb_ready && tud_hid_n_ready(0);
        report_output_usb_wait_t decision =
            report_output_usb_wait_step(usb_ready, hid_ready, elapsed_ms);
        if (decision == REPORT_OUTPUT_USB_WAIT_READY) {
            if (tud_hid_n_report(intf_num, report_id, report, report_len)) {
                return true;
            }
        } else if (decision == REPORT_OUTPUT_USB_WAIT_ABORT) {
            return false;
        }
        wait_ms(1);
    }
}

static uint8_t keyboard_leds_status(void)
{
    return is_caps_on() ? 0x2 : 0;
}

void keyboard_mouse_lock(void)
{
    mouse_session_lock();
}

void keyboard_mouse_unlock(void)
{
    mouse_session_unlock();
}

bool keyboard_mouse_generation_is_current(uint32_t generation)
{
    return generation == __atomic_load_n(&s_mouse_route_generation, __ATOMIC_SEQ_CST);
}

void keyboard_mouse_release_locked(void)
{
    // Caller holds the mouse session/route lock. Invalidate queued async mouse
    // reports and synchronously send the zero report through the old route
    // before any route/connection mutation.
    __atomic_add_fetch(&s_mouse_route_generation, 1, __ATOMIC_SEQ_CST);
    s_mouse_force_direct_send = true;
    mousekey_reset();
    s_mouse_force_direct_send = false;
}

void keyboard_mouse_reset(void)
{
    mouse_session_lock();
    keyboard_mouse_release_locked();
    mouse_session_unlock();
}

static bool send_usb_composite_report(int report_id, const uint8_t* report, uint8_t report_len)
{
    for (uint8_t attempt = 0; attempt < USB_MOUSE_SEND_RETRIES; attempt++) {
        if (tud_hid_n_ready(ITF_NUM_COMPOSITE) &&
            tud_hid_n_report(ITF_NUM_COMPOSITE, report_id, report, report_len)) {
            return true;
        }
        wait_ms(1);
    }
    return false;
}

static void send_mouse_to_queue(report_mouse_t *report)
{
    uint8_t report_state[MOUSE_REPORT_LEN];
    mouse_report_pack(report->buttons, report->x, report->y, report->v, report->h, report_state);

    mouse_session_lock();
    target_conn_e target = get_report_target();

    if ((target == TARGET_USB || target == TARGET_BROADCAST || !is_ble_enabled()) && tud_ready()) {
        (void)send_usb_composite_report(REPORT_ID_MOUSE, report_state, sizeof(report_state));
    }

    if ((target == TARGET_BLE || target == TARGET_BROADCAST) && is_ble_ready()) {
        if (s_mouse_force_direct_send) {
            (void)ble_hid_send_mouse_report(report_state, sizeof(report_state));
        } else {
            uint32_t generation = __atomic_load_n(&s_mouse_route_generation, __ATOMIC_SEQ_CST);
            (void)ble_post_mouse_event(report_state, sizeof(report_state), generation);
        }
    }
    mouse_session_unlock();
}

static void send_keyboard_to_queue(report_keyboard_t *report)
{
    bool output_mode = keyboard_output_on_current_task();
    if (output_mode && s_output_failed) {
        return;
    }

    uint8_t report_state[MAX_REPORT_LEN] = {0};
    uint8_t report_len = 0;
    uint8_t report_data_offset = 0;

    int intf_num;
    int report_id;

#ifdef NKRO_ENABLE
    if (!is_boot_protocol() && keymap_config.nkro)
    {
        // Check if the report was modified, if so send it
        report_state[0] = report->nkro.mods;

        memcpy(&report_state[1], report->nkro.bits, KEYBOARD_REPORT_BITS);

        report_len = KEYBOARD_REPORT_BITS + 1;
        report_data_offset = 1;
        intf_num = ITF_NUM_COMPOSITE;
        report_id = REPORT_ID_NKRO;
    }
    else
#endif
    {
        report_state[0] = report->mods;
        report_state[1] = report->reserved;

        int index = 0;
        for (uint16_t i = 0; i < KEYBOARD_REPORT_KEYS; i++)
        {
            if (report->keys[i])
            {
                report_state[index + BOOT_REPORT_OFFSET] = report->keys[i];
                index++;
            }
        }

        report_len = BOOT_REPORT_LEN;
        report_data_offset = BOOT_REPORT_OFFSET;
        if (is_boot_protocol())
        {
            intf_num = ITF_NUM_BOOT_KB;
            report_id = 0; // In boot protocol, report ID is not used
        }
        else
        {
            intf_num = ITF_NUM_COMPOSITE;
            report_id = REPORT_ID_KEYBOARD;
        }
    }

    if (keyboard_gui_handle_key_input(report_state[0], &report_state[report_data_offset], report_len - report_data_offset, report_id == REPORT_ID_NKRO)) {
        // If the GUI handled the key input, we don't need to send it further
        return;
    }

    // Get the target device for sending reports
    target_conn_e target = get_report_target();
    bool ble_enabled = is_ble_enabled();

    // Send to USB if target is USB or broadcast, or BLE is disabled (legacy fallback)
    if (report_target_sends_usb(target, tud_ready(), ble_enabled)) {
        if (output_mode) {
            if (!send_usb_output_report(intf_num, report_id, report_state, report_len)) {
                s_output_failed = true;
                return;
            }
        } else {
            // endpoint may be busy; normal keyboard reporting keeps the original wait
            while (!tud_hid_n_ready(0)) {
                wait_ms(1);
            }
            bool result;
            do {
                // tud_hid_n_report may be busy sometimes. Need to retry transmit again.
                result = tud_hid_n_report(intf_num, report_id, report_state, report_len);
                if (result == false) {
                    wait_ms(1);
                } else {
                    break;
                }
            } while (tud_hid_n_ready(0));
        }
    }

    // Send to BLE if target is BLE or broadcast, BLE is enabled and a host is connected
    if (report_target_sends_ble(target, ble_enabled, ble_hid_host_connected())) {
        ble_post_keyboard_event(report_state, report_len, report_id == REPORT_ID_NKRO);
    }
}
