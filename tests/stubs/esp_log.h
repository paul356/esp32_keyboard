#ifndef TEST_STUB_ESP_LOG_H
#define TEST_STUB_ESP_LOG_H

static inline void test_esp_log_stub(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

#define ESP_LOGE(tag, ...) test_esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) test_esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) test_esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) test_esp_log_stub(tag, __VA_ARGS__)

#endif
