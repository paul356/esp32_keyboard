#ifndef TEST_STUB_ESP_EVENT_H
#define TEST_STUB_ESP_EVENT_H

#include <stdint.h>

typedef int esp_err_t;
typedef const char *esp_event_base_t;
typedef void *esp_event_loop_handle_t;
typedef void (*esp_event_handler_t)(void *event_handler_arg,
                                    esp_event_base_t event_base,
                                    int32_t event_id,
                                    void *event_data);

#endif
