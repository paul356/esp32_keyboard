#ifndef TEST_STUB_ESP_GATTS_API_H
#define TEST_STUB_ESP_GATTS_API_H

#include <stdint.h>
#include "esp_err.h"
#include "esp_gatt_defs.h"

typedef uint8_t esp_gatt_if_t;

esp_err_t esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *gatts_attr_db,
                                        esp_gatt_if_t gatts_if,
                                        uint16_t max_nb_attr,
                                        uint8_t srvc_inst_id);

#endif
