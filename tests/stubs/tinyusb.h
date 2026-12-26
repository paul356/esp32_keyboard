#ifndef TEST_STUB_TINYUSB_H
#define TEST_STUB_TINYUSB_H

#include <stdbool.h>
#include <stdint.h>

bool tud_ready(void);
bool tud_mounted(void);
bool tud_hid_n_ready(uint8_t instance);
bool tud_hid_n_report(uint8_t instance, uint8_t report_id, const void *report, uint16_t len);

#endif
