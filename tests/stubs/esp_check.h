#ifndef TEST_STUB_ESP_CHECK_H
#define TEST_STUB_ESP_CHECK_H

#include "esp_err.h"
#include "esp_log.h"

#define ESP_RETURN_ON_ERROR(x, tag, msg)            \
    do {                                            \
        esp_err_t _err = (x);                       \
        if (_err != ESP_OK) {                       \
            ESP_LOGE((tag), "%s", (msg));           \
            return _err;                            \
        }                                           \
    } while (0)

#endif
