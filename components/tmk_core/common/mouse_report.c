/*
 * HID mouse report packing helpers.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include "mouse_report.h"

int8_t mouse_report_clamp_delta(int16_t delta)
{
    if (delta > 127) {
        return 127;
    }
    if (delta < -127) {
        return -127;
    }
    return (int8_t)delta;
}

uint8_t mouse_report_buttons(uint8_t buttons)
{
    return (uint8_t)(buttons & 0x1F);
}

void mouse_report_pack(uint8_t buttons, int16_t x, int16_t y, int16_t wheel, int16_t pan,
                       uint8_t out[MOUSE_REPORT_LEN])
{
    out[0] = mouse_report_buttons(buttons);
    out[1] = (uint8_t)mouse_report_clamp_delta(x);
    out[2] = (uint8_t)mouse_report_clamp_delta(y);
    out[3] = (uint8_t)mouse_report_clamp_delta(wheel);
    out[4] = (uint8_t)mouse_report_clamp_delta(pan);
}
