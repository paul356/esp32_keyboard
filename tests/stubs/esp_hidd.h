#ifndef TEST_STUB_ESP_HIDD_H
#define TEST_STUB_ESP_HIDD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct esp_hidd_dev_s esp_hidd_dev_t;

typedef struct {
    uint16_t conn_id;
    uint8_t remote_bda[6];
} esp_hidd_conn_info_t;

bool esp_hidd_dev_connected(esp_hidd_dev_t *dev);
esp_err_t esp_hidd_dev_input_set(esp_hidd_dev_t *dev, size_t map_index, size_t report_id,
                                 uint8_t *data, size_t length);
esp_err_t esp_hidd_dev_battery_set(esp_hidd_dev_t *dev, uint8_t level);

#endif
