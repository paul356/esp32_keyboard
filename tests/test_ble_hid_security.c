#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ble_hid_security.h"
#include "esp_gatt_defs.h"
#include "esp_gatts_api.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

#define MAX_ATTRS 32

typedef struct {
    esp_gatts_attr_db_t attrs[MAX_ATTRS];
    uint16_t uuids[MAX_ATTRS];
    uint8_t values[MAX_ATTRS][2];
    uint16_t count;
} test_db_t;

static void db_add(test_db_t *db, uint16_t uuid, uint16_t perm)
{
    CHECK(db->count < MAX_ATTRS);
    uint16_t i = db->count++;
    db->uuids[i] = uuid;
    db->attrs[i].attr_control.auto_rsp = 1;
    db->attrs[i].att_desc.uuid_length = ESP_UUID_LEN_16;
    db->attrs[i].att_desc.uuid_p = (uint8_t *)&db->uuids[i];
    db->attrs[i].att_desc.perm = perm;
    db->attrs[i].att_desc.max_length = 0;
    db->attrs[i].att_desc.length = 0;
    db->attrs[i].att_desc.value = NULL;
}

static void db_add_service(test_db_t *db, uint16_t service_uuid, uint16_t perm)
{
    db_add(db, ESP_GATT_UUID_PRI_SERVICE, perm);
    uint16_t i = (uint16_t)(db->count - 1);
    db->values[i][0] = (uint8_t)(service_uuid & 0xFF);
    db->values[i][1] = (uint8_t)(service_uuid >> 8);
    db->attrs[i].att_desc.length = 2;
    db->attrs[i].att_desc.value = db->values[i];
}

static esp_gatt_if_t captured_if;
static uint16_t captured_count;
static uint8_t captured_inst;
static const esp_gatts_attr_db_t *captured_ptr;
static esp_gatts_attr_db_t captured[MAX_ATTRS];
static esp_err_t fake_result = ESP_OK;

esp_err_t __real_esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *gatts_attr_db,
                                               esp_gatt_if_t gatts_if,
                                               uint16_t max_nb_attr,
                                               uint8_t srvc_inst_id)
{
    captured_if = gatts_if;
    captured_count = max_nb_attr;
    captured_inst = srvc_inst_id;
    captured_ptr = gatts_attr_db;
    if (gatts_attr_db != NULL && max_nb_attr <= MAX_ATTRS) {
        memcpy(captured, gatts_attr_db, sizeof(esp_gatts_attr_db_t) * max_nb_attr);
    }
    return fake_result;
}

extern esp_err_t __wrap_esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *gatts_attr_db,
                                                      esp_gatt_if_t gatts_if,
                                                      uint16_t max_nb_attr,
                                                      uint8_t srvc_inst_id);

static void reset_capture(void)
{
    captured_if = 0;
    captured_count = 0;
    captured_inst = 0;
    captured_ptr = NULL;
    memset(captured, 0, sizeof(captured));
    fake_result = ESP_OK;
}

static void test_hid_attribute_permissions_encrypted(void)
{
    test_db_t db = { 0 };
    db_add_service(&db, ESP_GATT_UUID_HID_SVC, ESP_GATT_PERM_READ_ENCRYPTED);
    db_add(&db, ESP_GATT_UUID_CHAR_DECLARE, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_INFORMATION, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT_MAP, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_CONTROL_POINT, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
    db_add(&db, ESP_GATT_UUID_HID_PROTO_MODE, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
    db_add(&db, ESP_GATT_UUID_HID_REPORT, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
    db_add(&db, ESP_GATT_UUID_RPT_REF_DESCR, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_EXT_RPT_REF_DESCR, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_CHAR_CLIENT_CONFIG, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE_ENCRYPTED);
    db_add(&db, ESP_GATT_UUID_HID_BT_KB_INPUT, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_BT_KB_OUTPUT, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
    db_add(&db, ESP_GATT_UUID_HID_BT_MOUSE_INPUT, ESP_GATT_PERM_READ);
    db_add(&db, 0x2A00, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);

    CHECK(ble_hid_attr_db_is_hid_service(db.attrs, db.count));

    reset_capture();
    CHECK(__wrap_esp_ble_gatts_create_attr_tab(db.attrs, 0x2A, db.count, 0) == ESP_OK);
    CHECK(captured_if == 0x2A);
    CHECK(captured_count == db.count);
    CHECK(captured_inst == 0);
    CHECK(captured_ptr != db.attrs); /* copied table was used */
    CHECK(captured[0].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[1].att_desc.perm == ESP_GATT_PERM_READ); /* char declaration */
    CHECK(captured[2].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[3].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[4].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[5].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[6].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[7].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[8].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[9].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[10].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[11].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[12].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[13].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[14].att_desc.perm == (ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE));

    /* The caller's attribute table must not be mutated. */
    CHECK(db.attrs[3].att_desc.perm == ESP_GATT_PERM_READ);
    CHECK(db.attrs[7].att_desc.perm == (ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE));

    /* Return status from the wrapped IDF function is propagated. */
    reset_capture();
    fake_result = ESP_FAIL;
    CHECK(__wrap_esp_ble_gatts_create_attr_tab(db.attrs, 0x2B, db.count, 1) == ESP_FAIL);
    CHECK(captured_if == 0x2B);
    CHECK(captured_inst == 1);
}

static void test_non_hid_service_passthrough(void)
{
    test_db_t db = { 0 };
    db_add_service(&db, 0x180F, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_CHAR_DECLARE, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT_MAP, ESP_GATT_PERM_READ); /* only HID service is patched */

    CHECK(!ble_hid_attr_db_is_hid_service(db.attrs, db.count));

    reset_capture();
    CHECK(__wrap_esp_ble_gatts_create_attr_tab(db.attrs, 0x11, db.count, 0) == ESP_OK);
    CHECK(captured_ptr == db.attrs); /* non-HID table passed through unchanged */
    CHECK(captured_count == db.count);
    CHECK(captured[0].att_desc.perm == ESP_GATT_PERM_READ);
    CHECK(captured[2].att_desc.perm == ESP_GATT_PERM_READ);
}

static void test_service_detection_edges(void)
{
    CHECK(!ble_hid_attr_db_is_hid_service(NULL, 1));

    test_db_t db = { 0 };
    CHECK(!ble_hid_attr_db_is_hid_service(db.attrs, 0));

    /* 128-bit/unknown UUID length is never treated as the HID service. */
    db_add_service(&db, ESP_GATT_UUID_HID_SVC, ESP_GATT_PERM_READ);
    db.attrs[0].att_desc.uuid_length = 16;
    CHECK(!ble_hid_attr_db_is_hid_service(db.attrs, db.count));

    /* Missing or short service value must not be dereferenced as a UUID. */
    db.attrs[0].att_desc.uuid_length = ESP_UUID_LEN_16;
    db.attrs[0].att_desc.length = 1;
    CHECK(!ble_hid_attr_db_is_hid_service(db.attrs, db.count));
    db.attrs[0].att_desc.length = 2;
    db.attrs[0].att_desc.value = NULL;
    CHECK(!ble_hid_attr_db_is_hid_service(db.attrs, db.count));

    db.attrs[0].att_desc.value = db.values[0];
    CHECK(ble_hid_attr_db_is_hid_service(db.attrs, db.count));

    /* null permission table is a safe no-op */
    ble_hid_attr_db_encrypt_permissions(NULL, 4);
}

int main(void)
{
    test_hid_attribute_permissions_encrypted();
    test_non_hid_service_passthrough();
    test_service_detection_edges();

    if (failures) {
        fprintf(stderr, "BLE HID security tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS BLE HID encrypted GATT permission wrapper tests\n");
    return 0;
}
