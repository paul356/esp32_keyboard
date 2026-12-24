/*
 * HID mouse report packing helpers.
 *
 * Pure C helpers shared by the firmware mouse send path and host tests.
 * No ESP-IDF dependencies.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef MOUSE_REPORT_H
#define MOUSE_REPORT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Report ID 2 (REPORT_ID_MOUSE) payload:
 *   byte 0: buttons (bits 0-4 = BTN1..BTN5, bits 5-7 constant 0)
 *   byte 1: X delta (signed int8, -127..127)
 *   byte 2: Y delta (signed int8, -127..127)
 *   byte 3: vertical wheel delta (signed int8, -127..127)
 *   byte 4: horizontal pan delta (signed int8, -127..127)
 */
#ifndef MOUSE_REPORT_LEN
#define MOUSE_REPORT_LEN 5
#endif

int8_t mouse_report_clamp_delta(int16_t delta);
uint8_t mouse_report_buttons(uint8_t buttons);
void mouse_report_pack(uint8_t buttons, int16_t x, int16_t y, int16_t wheel, int16_t pan,
                       uint8_t out[MOUSE_REPORT_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* MOUSE_REPORT_H */
