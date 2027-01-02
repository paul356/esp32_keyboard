/*
 *  This program is a keyboard firmware for ESP family boards inspired by
 *  MK32 and qmk_firmware.
 *
 *  Copyright (C) 2024 panhao356@gmail.com
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "tinyusb.h"
#include "hid_desc.h"
#include "report.h"
#include "esp_log.h"
#include "keycode_config.h"
#include "fido_usb.h"

#define TAG "HID_DESC"
#define EPNUM_HID1 0x3
#define EPNUM_HID2 0x4
#define EPNUM_FIDO_OUT 0x01
#define EPNUM_FIDO_IN 0x81

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
    STRID_HID
};

enum {
    TUSB_DESC_TOTAL_LEN = TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN * 2 + TUD_HID_INOUT_DESC_LEN
};

_Static_assert(TUSB_DESC_TOTAL_LEN == 91, "USB configuration descriptor must be 91 bytes");
_Static_assert(ITF_NUM_FIDO == FIDO_USB_HID_INTERFACE, "FIDO interface index mismatch");
_Static_assert(FIDO_EPSIZE == 64, "FIDO endpoint size must be 64 bytes");

#ifdef NKRO_ENABLE
#define TUD_HID_REPORT_DESC_NKRO_KEYBOARD(...) \
  HID_USAGE_PAGE ( HID_USAGE_PAGE_DESKTOP     )                    ,\
  HID_USAGE      ( HID_USAGE_DESKTOP_KEYBOARD )                    ,\
  HID_COLLECTION ( HID_COLLECTION_APPLICATION )                    ,\
    /* Report ID if any */\
    __VA_ARGS__ \
    /* 8 bits Modifier Keys (Shift, Control, Alt) */ \
    HID_USAGE_PAGE ( HID_USAGE_PAGE_KEYBOARD )                     ,\
      HID_USAGE_MIN    ( 224                                    )  ,\
      HID_USAGE_MAX    ( 231                                    )  ,\
      HID_LOGICAL_MIN  ( 0                                      )  ,\
      HID_LOGICAL_MAX  ( 1                                      )  ,\
      HID_REPORT_COUNT ( 8                                      )  ,\
      HID_REPORT_SIZE  ( 1                                      )  ,\
      HID_INPUT        ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE )  ,\
    /* 6-byte Keycodes */ \
    HID_USAGE_PAGE ( HID_USAGE_PAGE_KEYBOARD )                     ,\
      HID_USAGE_MIN    ( 0                                   )     ,\
      HID_USAGE_MAX    ( (KEYBOARD_REPORT_BITS * 8 - 1)      )     ,\
      HID_LOGICAL_MIN  ( 0                                   )     ,\
      HID_LOGICAL_MAX  ( 1                                   )     ,\
      HID_REPORT_COUNT ( (KEYBOARD_REPORT_BITS * 8)          )     ,\
      HID_REPORT_SIZE  ( 1                                   )     ,\
      HID_INPUT        ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE )     ,\
    /* Output 5-bit LED Indicator Kana | Compose | ScrollLock | CapsLock | NumLock */ \
    HID_USAGE_PAGE  ( HID_USAGE_PAGE_LED                   )       ,\
      HID_USAGE_MIN    ( 1                                       ) ,\
      HID_USAGE_MAX    ( 5                                       ) ,\
      HID_REPORT_COUNT ( 5                                       ) ,\
      HID_REPORT_SIZE  ( 1                                       ) ,\
      HID_OUTPUT       ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE  ) ,\
      /* led padding */ \
      HID_REPORT_COUNT ( 1                                       ) ,\
      HID_REPORT_SIZE  ( 3                                       ) ,\
      HID_OUTPUT       ( HID_CONSTANT                            ) ,\
  HID_COLLECTION_END \

  #endif

// Standard relative mouse report: 5 buttons, X/Y, wheel and horizontal pan.
#define HID_REPORT_DESC_MOUSE_5BTN(...) \
  HID_USAGE_PAGE ( HID_USAGE_PAGE_DESKTOP                 ) ,\
  HID_USAGE      ( 0x02 /* Mouse */                       ) ,\
  HID_COLLECTION ( HID_COLLECTION_APPLICATION             ) ,\
    __VA_ARGS__ \
    /* 5 buttons + 3 bits padding */ \
    HID_USAGE_PAGE ( 0x09 /* Button */                      ) ,\
      HID_USAGE_MIN    ( 1                                    ) ,\
      HID_USAGE_MAX    ( 5                                    ) ,\
      HID_LOGICAL_MIN  ( 0                                    ) ,\
      HID_LOGICAL_MAX  ( 1                                    ) ,\
      HID_REPORT_COUNT ( 5                                    ) ,\
      HID_REPORT_SIZE  ( 1                                    ) ,\
      HID_INPUT        ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ) ,\
      HID_REPORT_COUNT ( 1                                    ) ,\
      HID_REPORT_SIZE  ( 3                                    ) ,\
      HID_INPUT        ( HID_CONSTANT | HID_VARIABLE | HID_ABSOLUTE ) ,\
    /* Relative X, Y and vertical wheel (signed int8) */ \
    HID_USAGE_PAGE ( HID_USAGE_PAGE_DESKTOP                 ) ,\
      HID_USAGE        ( 0x30 /* X */                         ) ,\
      HID_USAGE        ( 0x31 /* Y */                         ) ,\
      HID_USAGE        ( 0x38 /* Wheel */                     ) ,\
      HID_LOGICAL_MIN  ( -127                                 ) ,\
      HID_LOGICAL_MAX  ( 127                                  ) ,\
      HID_REPORT_COUNT ( 3                                    ) ,\
      HID_REPORT_SIZE  ( 8                                    ) ,\
      HID_INPUT        ( HID_DATA | HID_VARIABLE | HID_RELATIVE ) ,\
    /* Relative horizontal pan (signed int8) */ \
    HID_USAGE_PAGE ( 0x0C /* Consumer */                    ) ,\
      HID_USAGE        ( 0x0238 /* AC Pan */                  ) ,\
      HID_LOGICAL_MIN  ( -127                                 ) ,\
      HID_LOGICAL_MAX  ( 127                                  ) ,\
      HID_REPORT_COUNT ( 1                                    ) ,\
      HID_REPORT_SIZE  ( 8                                    ) ,\
      HID_INPUT        ( HID_DATA | HID_VARIABLE | HID_RELATIVE ) ,\
  HID_COLLECTION_END \

uint8_t const desc_hid_report[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(REPORT_ID_KEYBOARD)),
#ifdef NKRO_ENABLE
    TUD_HID_REPORT_DESC_NKRO_KEYBOARD(HID_REPORT_ID(REPORT_ID_NKRO)),
#endif
#ifdef MOUSEKEY_ENABLE
    HID_REPORT_DESC_MOUSE_5BTN(HID_REPORT_ID(REPORT_ID_MOUSE))
#endif
};

// For boot protocol mode the report map should not contain report id.
// Below we should use 0 zero for the report.
uint8_t const desc_boot_report[] ={
    TUD_HID_REPORT_DESC_KEYBOARD()
};

// FIDO/U2F HID report descriptor (Usage Page 0xF1D0, Usage 0x01, no report ID,
// 64-byte IN and OUT reports). Literal bytes avoid a TinyUSB version dependency.
uint8_t const desc_fido_report[] = {
    0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40,
    0x81, 0x02, 0x09, 0x21, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x40, 0x91, 0x02, 0xC0
};
_Static_assert(sizeof(desc_fido_report) == 34, "FIDO report descriptor must be 34 bytes");

static uint8_t const descriptor_hid_default[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, TUSB_DESC_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 500),
    TUD_HID_DESCRIPTOR(ITF_NUM_BOOT_KB, STRID_HID, 1, sizeof(desc_boot_report), 0x80 | EPNUM_HID1, ESP32S3_EPSIZE, 10),
    TUD_HID_DESCRIPTOR(ITF_NUM_COMPOSITE, STRID_HID, 0, sizeof(desc_hid_report), 0x80 | EPNUM_HID2, ESP32S3_EPSIZE, 10),
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_FIDO, STRID_HID, 0, sizeof(desc_fido_report), EPNUM_FIDO_OUT, EPNUM_FIDO_IN, FIDO_EPSIZE, 1)
};

static const char * descriptor_str_default[] = {
    // array of pointer to string descriptors
    (char[]){0x09, 0x04},                // 0: is supported language is English (0x0409)
    CONFIG_TINYUSB_DESC_MANUFACTURER_STRING, // 1: Manufacturer
    CONFIG_TINYUSB_DESC_PRODUCT_STRING,      // 2: Product
    CONFIG_TINYUSB_DESC_SERIAL_STRING,       // 3: Serials, should use chip ID
    "esp32 keyboard",
    NULL
};

static bool caps_on;
// define var keyboard_protocol for tmk_core
uint8_t keyboard_protocol = 1;

bool is_caps_on(void)
{
    return caps_on;
}

void set_caps_state(bool state)
{
    caps_on = state;
}

bool is_boot_protocol(void)
{
    return keyboard_protocol == 0;
}

void set_boot_protocol(bool boot)
{
    keyboard_protocol = boot ? 0 : 1;
}

int get_hid_report_desc(const uint8_t** report_start, size_t* report_len, int arr_len)
{
    if (!report_start || !report_len || arr_len < HID_REPORT_DESC_MAX_NUM) {
        return 0;
    }

    // iOS/iPadOS HOGP expects a single HID service with one composite report
    // map. Keep the composite descriptor identical to the USB composite HID
    // interface (keyboard ID 1, NKRO ID 5, mouse ID 2) instead of splitting it
    // into separate BLE report maps/services.
    report_start[0] = desc_hid_report;
    report_len[0] = sizeof(desc_hid_report);
    return 1;
}

void enable_usb_hid(void)
{
    tinyusb_config_t tusb_cfg = {
        .device_descriptor = NULL,
        .configuration_descriptor = descriptor_hid_default,
        .string_descriptor = descriptor_str_default,
        .string_descriptor_count = 5,
        .external_phy = false
    };

    keymap_config.nkro = 0;

    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));
}

void set_nkro_flag(bool nkro)
{
    keymap_config.nkro = nkro ? 1 : 0;
}

bool get_nkro_flag(void)
{
    return keymap_config.nkro ? true : false;
}

uint8_t const *tud_hid_descriptor_report_cb(uint8_t itf)
{
    switch (itf)
    {
        case ITF_NUM_BOOT_KB:
            return desc_boot_report;
        case ITF_NUM_COMPOSITE:
            return desc_hid_report;
        case ITF_NUM_FIDO:
            return desc_fido_report;
        default:
            return desc_boot_report;
    }
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t* buffer, uint16_t reqlen)
{
    // Not needed
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)reqlen;
    return 0;
}

// Invoked when received SET_REPORT control request or
// received data on OUT endpoint ( Report ID = 0, Type = 0 )
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t const* buffer, uint16_t bufsize)
{
    if (instance == ITF_NUM_FIDO)
    {
        if (report_type == HID_REPORT_TYPE_OUTPUT)
        {
            fido_usb_receive(buffer, bufsize);
        }
        return;
    }

    if (instance != ITF_NUM_BOOT_KB && instance != ITF_NUM_COMPOSITE)
    {
        return;
    }

    if (report_type == HID_REPORT_TYPE_OUTPUT)
    {
        // report_id is 0, it means it is in boot protocol mode
        if (report_id == 0 || report_id == REPORT_ID_KEYBOARD || report_id == REPORT_ID_NKRO)
        {
            // bufsize should be (at least) 1
            if (bufsize < 1)
                return;

            uint8_t const kbd_leds = buffer[0];

            if (kbd_leds & KEYBOARD_LED_CAPSLOCK)
            {
                // Capslock On: disable blink, turn led on
                caps_on = true;
            }
            else
            {
                // Caplocks Off: back to normal blink
                caps_on = false;
            }
        }
    }
}

void tud_hid_set_protocol_cb(uint8_t instance, uint8_t protocol)
{
    if (instance != ITF_NUM_BOOT_KB && instance != ITF_NUM_COMPOSITE)
    {
        return;
    }
    ESP_LOGI(TAG, "Set keyboard protocol from %d to %d", keyboard_protocol, protocol);
    keyboard_protocol = protocol;
}

void tud_hid_report_complete_cb(uint8_t instance, uint8_t const* report, uint16_t len)
{
    (void)report;
    (void)len;
    if (instance == ITF_NUM_FIDO)
    {
        fido_usb_tx_complete();
    }
}

void tud_hid_report_failed_cb(uint8_t instance, hid_report_type_t report_type, uint8_t const* report, uint16_t xferred_bytes)
{
    (void)report;
    (void)xferred_bytes;
    if (instance == ITF_NUM_FIDO && report_type == HID_REPORT_TYPE_INPUT)
    {
        fido_usb_tx_failed();
    }
}

void tud_mount_cb(void)
{
    fido_usb_reset();
}

void tud_umount_cb(void)
{
    fido_usb_reset();
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    fido_usb_reset();
}

void tud_resume_cb(void)
{
    fido_usb_reset();
}
