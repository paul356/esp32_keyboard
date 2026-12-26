#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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

#define MAX_ATTRS 16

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

/*
 * This is the fake IDF implementation of esp_ble_gatts_create_attr_tab().
 * The test links with -Wl,--wrap=esp_ble_gatts_create_attr_tab and
 * -Wl,-u,__wrap_esp_ble_gatts_create_attr_tab, so calls from submit() below
 * are redirected to the production wrapper, whose __real_ reference resolves
 * back to this function.
 */
static int real_calls;
static esp_gatt_if_t captured_if;
static uint16_t captured_count;
static uint8_t captured_inst;
static const esp_gatts_attr_db_t *captured_ptr;
static esp_gatts_attr_db_t captured[MAX_ATTRS];
static esp_err_t fake_result = ESP_OK;

esp_err_t esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *gatts_attr_db,
                                        esp_gatt_if_t gatts_if,
                                        uint16_t max_nb_attr,
                                        uint8_t srvc_inst_id)
{
    real_calls++;
    captured_if = gatts_if;
    captured_count = max_nb_attr;
    captured_inst = srvc_inst_id;
    captured_ptr = gatts_attr_db;
    if (gatts_attr_db != NULL && max_nb_attr <= MAX_ATTRS) {
        memcpy(captured, gatts_attr_db, sizeof(esp_gatts_attr_db_t) * max_nb_attr);
    }
    return fake_result;
}

/* Defined in a separate translation unit that calls the unwrapped IDF API
 * name; the linker must redirect that call through --wrap. */
extern esp_err_t test_submit_attr_tab(const esp_gatts_attr_db_t *db, esp_gatt_if_t gatts_if,
                                      uint16_t max_nb_attr, uint8_t srvc_inst_id);

static void reset_capture(void)
{
    captured_if = 0;
    captured_count = 0;
    captured_inst = 0;
    captured_ptr = NULL;
    memset(captured, 0, sizeof(captured));
}

static void test_link_wrap_intercepts_hid_and_propagates_result(void)
{
    test_db_t db = { 0 };
    db_add_service(&db, ESP_GATT_UUID_HID_SVC, ESP_GATT_PERM_READ_ENCRYPTED);
    db_add(&db, ESP_GATT_UUID_CHAR_DECLARE, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_INFORMATION, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT_MAP, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_CHAR_CLIENT_CONFIG, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE_ENCRYPTED);
    db_add(&db, ESP_GATT_UUID_CHAR_CLIENT_CONFIG, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);
    db_add(&db, ESP_GATT_UUID_RPT_REF_DESCR, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_EXT_RPT_REF_DESCR, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_BT_KB_INPUT, ESP_GATT_PERM_READ);
    db_add(&db, 0x2A00, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);

    reset_capture();
    fake_result = ESP_ERR_INVALID_SIZE;
    CHECK(test_submit_attr_tab(db.attrs, 0x2A, db.count, 1) == ESP_ERR_INVALID_SIZE);
    CHECK(real_calls == 1);
    CHECK(captured_if == 0x2A);
    CHECK(captured_count == db.count);
    CHECK(captured_inst == 1);
    CHECK(captured_ptr != db.attrs); /* wrap intercepted and passed a patched copy */
    CHECK(captured[0].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[1].att_desc.perm == ESP_GATT_PERM_READ); /* char declaration */
    CHECK(captured[2].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[3].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[4].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[5].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[6].att_desc.perm == (ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
    CHECK(captured[7].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[8].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[9].att_desc.perm == ESP_GATT_PERM_READ_ENCRYPTED);
    CHECK(captured[10].att_desc.perm == (ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE));
    CHECK(db.attrs[3].att_desc.perm == ESP_GATT_PERM_READ); /* caller table untouched */
}

static void test_link_wrap_passes_non_hid_through_and_propagates_failure(void)
{
    test_db_t db = { 0 };
    db_add_service(&db, 0x180F, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_CHAR_DECLARE, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT_MAP, ESP_GATT_PERM_READ);
    db_add(&db, ESP_GATT_UUID_HID_REPORT, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE);

    reset_capture();
    fake_result = ESP_FAIL;
    CHECK(test_submit_attr_tab(db.attrs, 0x55, db.count, 0) == ESP_FAIL);
    CHECK(real_calls == 2);
    CHECK(captured_if == 0x55);
    CHECK(captured_count == db.count);
    CHECK(captured_inst == 0);
    CHECK(captured_ptr == db.attrs); /* non-HID table is not copied or patched */
    CHECK(captured[0].att_desc.perm == ESP_GATT_PERM_READ);
    CHECK(captured[2].att_desc.perm == ESP_GATT_PERM_READ);
    CHECK(captured[3].att_desc.perm == (ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE));
}

int main(void)
{
    test_link_wrap_intercepts_hid_and_propagates_result();
    test_link_wrap_passes_non_hid_through_and_propagates_failure();

    if (failures) {
        fprintf(stderr, "BLE HID security link tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS BLE HID linker --wrap/-u interception and non-HID passthrough tests\n");
    return 0;
}
