#ifndef TEST_STUB_TINYUSB_H
#define TEST_STUB_TINYUSB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

bool tud_ready(void);
bool tud_mounted(void);
bool tud_hid_n_ready(uint8_t instance);
bool tud_hid_n_report(uint8_t instance, uint8_t report_id, const void *report, uint16_t len);

typedef struct {
    const void *device_descriptor;
    const void *configuration_descriptor;
    const void *string_descriptor;
    int string_descriptor_count;
    bool external_phy;
} tinyusb_config_t;

int tinyusb_driver_install(const tinyusb_config_t *cfg);

typedef enum {
    HID_REPORT_TYPE_INVALID = 0,
    HID_REPORT_TYPE_INPUT,
    HID_REPORT_TYPE_OUTPUT,
    HID_REPORT_TYPE_FEATURE
} hid_report_type_t;

typedef enum {
    KEYBOARD_LED_NUMLOCK = (1 << 0),
    KEYBOARD_LED_CAPSLOCK = (1 << 1),
    KEYBOARD_LED_SCROLLLOCK = (1 << 2),
    KEYBOARD_LED_COMPOSE = (1 << 3),
    KEYBOARD_LED_KANA = (1 << 4)
} hid_keyboard_led_bm_t;

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance);
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen);
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize);

/* Minimal TinyUSB HID report-descriptor DSL for host tests. */
#define HID_REPORT_DATA_0(data)
#define HID_REPORT_DATA_1(data) , (uint8_t)(data)
#define HID_REPORT_DATA_2(data) , (uint8_t)((data) & 0xFF), (uint8_t)(((data) >> 8) & 0xFF)
#define HID_REPORT_DATA_3(data) , (uint8_t)((data) & 0xFF), (uint8_t)(((data) >> 8) & 0xFF), \
                                   (uint8_t)(((data) >> 16) & 0xFF)
#define HID_REPORT_ITEM(data, tag, type, size) \
    (((tag) << 4) | ((type) << 2) | (size)) HID_REPORT_DATA_##size(data)

enum {
    RI_TYPE_MAIN = 0,
    RI_TYPE_GLOBAL = 1,
    RI_TYPE_LOCAL = 2
};

enum {
    RI_MAIN_INPUT = 8,
    RI_MAIN_OUTPUT = 9,
    RI_MAIN_COLLECTION = 10,
    RI_MAIN_FEATURE = 11,
    RI_MAIN_COLLECTION_END = 12
};

#define HID_INPUT(x) HID_REPORT_ITEM(x, RI_MAIN_INPUT, RI_TYPE_MAIN, 1)
#define HID_OUTPUT(x) HID_REPORT_ITEM(x, RI_MAIN_OUTPUT, RI_TYPE_MAIN, 1)
#define HID_COLLECTION(x) HID_REPORT_ITEM(x, RI_MAIN_COLLECTION, RI_TYPE_MAIN, 1)
#define HID_COLLECTION_END HID_REPORT_ITEM(0, RI_MAIN_COLLECTION_END, RI_TYPE_MAIN, 0)

#define HID_DATA (0 << 0)
#define HID_CONSTANT (1 << 0)
#define HID_ARRAY (0 << 1)
#define HID_VARIABLE (1 << 1)
#define HID_ABSOLUTE (0 << 2)
#define HID_RELATIVE (1 << 2)

#define HID_COLLECTION_PHYSICAL 0
#define HID_COLLECTION_APPLICATION 1

enum {
    RI_GLOBAL_USAGE_PAGE = 0,
    RI_GLOBAL_LOGICAL_MIN = 1,
    RI_GLOBAL_LOGICAL_MAX = 2,
    RI_GLOBAL_REPORT_SIZE = 7,
    RI_GLOBAL_REPORT_ID = 8,
    RI_GLOBAL_REPORT_COUNT = 9
};

#define HID_USAGE_PAGE(x) HID_REPORT_ITEM(x, RI_GLOBAL_USAGE_PAGE, RI_TYPE_GLOBAL, 1)
#define HID_LOGICAL_MIN(x) HID_REPORT_ITEM(x, RI_GLOBAL_LOGICAL_MIN, RI_TYPE_GLOBAL, 1)
#define HID_LOGICAL_MAX(x) HID_REPORT_ITEM(x, RI_GLOBAL_LOGICAL_MAX, RI_TYPE_GLOBAL, 1)
#define HID_LOGICAL_MAX_N(x, n) HID_REPORT_ITEM(x, RI_GLOBAL_LOGICAL_MAX, RI_TYPE_GLOBAL, n)
#define HID_REPORT_SIZE(x) HID_REPORT_ITEM(x, RI_GLOBAL_REPORT_SIZE, RI_TYPE_GLOBAL, 1)
#define HID_REPORT_ID(x) HID_REPORT_ITEM(x, RI_GLOBAL_REPORT_ID, RI_TYPE_GLOBAL, 1),
#define HID_REPORT_COUNT(x) HID_REPORT_ITEM(x, RI_GLOBAL_REPORT_COUNT, RI_TYPE_GLOBAL, 1)

enum {
    RI_LOCAL_USAGE = 0,
    RI_LOCAL_USAGE_MIN = 1,
    RI_LOCAL_USAGE_MAX = 2
};

#define HID_USAGE(x) HID_REPORT_ITEM(x, RI_LOCAL_USAGE, RI_TYPE_LOCAL, 1)
#define HID_USAGE_MIN(x) HID_REPORT_ITEM(x, RI_LOCAL_USAGE_MIN, RI_TYPE_LOCAL, 1)
#define HID_USAGE_MAX(x) HID_REPORT_ITEM(x, RI_LOCAL_USAGE_MAX, RI_TYPE_LOCAL, 1)
#define HID_USAGE_MAX_N(x, n) HID_REPORT_ITEM(x, RI_LOCAL_USAGE_MAX, RI_TYPE_LOCAL, n)

enum {
    HID_USAGE_PAGE_DESKTOP = 0x01,
    HID_USAGE_PAGE_KEYBOARD = 0x07,
    HID_USAGE_PAGE_LED = 0x08,
    HID_USAGE_PAGE_BUTTON = 0x09,
    HID_USAGE_PAGE_CONSUMER = 0x0C
};

enum {
    HID_USAGE_DESKTOP_MOUSE = 0x02,
    HID_USAGE_DESKTOP_KEYBOARD = 0x06,
    HID_USAGE_DESKTOP_X = 0x30,
    HID_USAGE_DESKTOP_Y = 0x31,
    HID_USAGE_DESKTOP_WHEEL = 0x38
};

#define HID_USAGE_CONSUMER_AC_PAN 0x0238

#define TUD_HID_REPORT_DESC_KEYBOARD(...) \
    HID_USAGE_PAGE ( HID_USAGE_PAGE_DESKTOP     )                    ,\
    HID_USAGE      ( HID_USAGE_DESKTOP_KEYBOARD )                    ,\
    HID_COLLECTION ( HID_COLLECTION_APPLICATION )                    ,\
        __VA_ARGS__ \
        HID_USAGE_PAGE ( HID_USAGE_PAGE_KEYBOARD )                     ,\
        HID_USAGE_MIN    ( 224                                    )  ,\
        HID_USAGE_MAX    ( 231                                    )  ,\
        HID_LOGICAL_MIN  ( 0                                      )  ,\
        HID_LOGICAL_MAX  ( 1                                      )  ,\
        HID_REPORT_COUNT ( 8                                      )  ,\
        HID_REPORT_SIZE  ( 1                                      )  ,\
        HID_INPUT        ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE )  ,\
        HID_REPORT_COUNT ( 1                                      )  ,\
        HID_REPORT_SIZE  ( 8                                      )  ,\
        HID_INPUT        ( HID_CONSTANT                           )  ,\
        HID_USAGE_PAGE  ( HID_USAGE_PAGE_LED                   )       ,\
        HID_USAGE_MIN    ( 1                                       ) ,\
        HID_USAGE_MAX    ( 5                                       ) ,\
        HID_REPORT_COUNT ( 5                                       ) ,\
        HID_REPORT_SIZE  ( 1                                       ) ,\
        HID_OUTPUT       ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE  ) ,\
        HID_REPORT_COUNT ( 1                                       ) ,\
        HID_REPORT_SIZE  ( 3                                       ) ,\
        HID_OUTPUT       ( HID_CONSTANT                            ) ,\
        HID_USAGE_PAGE ( HID_USAGE_PAGE_KEYBOARD )                     ,\
        HID_USAGE_MIN    ( 0                                   )     ,\
        HID_USAGE_MAX_N  ( 255, 2                              )     ,\
        HID_LOGICAL_MIN  ( 0                                   )     ,\
        HID_LOGICAL_MAX_N( 255, 2                              )     ,\
        HID_REPORT_COUNT ( 6                                   )     ,\
        HID_REPORT_SIZE  ( 8                                   )     ,\
        HID_INPUT        ( HID_DATA | HID_ARRAY | HID_ABSOLUTE )     ,\
    HID_COLLECTION_END \

#define TUD_CONFIG_DESC_LEN 9
#define TUD_HID_DESC_LEN 9
#define TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP 0xA0
#define TUD_CONFIG_DESCRIPTOR(...) 9, 2, 0, 0, 0, 0, 0, 0, 0
#define TUD_HID_DESCRIPTOR(...) 9, 0x21, 0x11, 0x01, 0, 1, 0x22, 0, 0
#define CONFIG_TINYUSB_DESC_MANUFACTURER_STRING "Test Manufacturer"
#define CONFIG_TINYUSB_DESC_PRODUCT_STRING "Test Product"
#define CONFIG_TINYUSB_DESC_SERIAL_STRING "123456"

#endif
