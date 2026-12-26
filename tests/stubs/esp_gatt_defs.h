#ifndef TEST_STUB_ESP_GATT_DEFS_H
#define TEST_STUB_ESP_GATT_DEFS_H

#include <stdint.h>

#define ESP_UUID_LEN_16 2

#define ESP_GATT_PERM_READ                  (1 << 0)
#define ESP_GATT_PERM_READ_ENCRYPTED        (1 << 1)
#define ESP_GATT_PERM_READ_ENC_MITM         (1 << 2)
#define ESP_GATT_PERM_WRITE                 (1 << 4)
#define ESP_GATT_PERM_WRITE_ENCRYPTED       (1 << 5)
#define ESP_GATT_PERM_WRITE_ENC_MITM        (1 << 6)
#define ESP_GATT_PERM_READ_AUTHORIZATION    (1 << 9)
#define ESP_GATT_PERM_WRITE_AUTHORIZATION   (1 << 10)

#define ESP_GATT_UUID_HID_SVC               0x1812
#define ESP_GATT_UUID_PRI_SERVICE           0x2800
#define ESP_GATT_UUID_CHAR_DECLARE          0x2803
#define ESP_GATT_UUID_CHAR_CLIENT_CONFIG    0x2902
#define ESP_GATT_UUID_EXT_RPT_REF_DESCR     0x2907
#define ESP_GATT_UUID_RPT_REF_DESCR         0x2908
#define ESP_GATT_UUID_HID_INFORMATION       0x2A4A
#define ESP_GATT_UUID_HID_REPORT_MAP        0x2A4B
#define ESP_GATT_UUID_HID_CONTROL_POINT     0x2A4C
#define ESP_GATT_UUID_HID_REPORT            0x2A4D
#define ESP_GATT_UUID_HID_PROTO_MODE        0x2A4E
#define ESP_GATT_UUID_HID_BT_KB_INPUT       0x2A22
#define ESP_GATT_UUID_HID_BT_KB_OUTPUT      0x2A32
#define ESP_GATT_UUID_HID_BT_MOUSE_INPUT    0x2A33

typedef struct {
    uint16_t uuid_length;
    uint8_t *uuid_p;
    uint16_t perm;
    uint16_t max_length;
    uint16_t length;
    uint8_t *value;
} esp_attr_desc_t;

typedef struct {
    uint8_t auto_rsp;
} esp_attr_control_t;

typedef struct {
    esp_attr_control_t attr_control;
    esp_attr_desc_t att_desc;
} esp_gatts_attr_db_t;

#endif
