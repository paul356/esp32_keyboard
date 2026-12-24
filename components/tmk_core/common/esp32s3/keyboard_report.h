#pragma once

#include <stdbool.h>
#include "function_control.h"

int register_keyboard_reporter(void);
bool keyboard_report_target_ready(target_conn_e target);
bool keyboard_report_output_ready(void);

/* Async password output scope (current task only). While active, USB report
 * waits/retries are bounded and abort on disconnect/timeout; normal keyboard
 * reports keep their original wait behavior. End returns true if no output
 * report was aborted. */
void keyboard_report_output_begin(void);
bool keyboard_report_output_end(void);
void keyboard_mouse_reset(void);
void keyboard_mouse_release_locked(void);
void keyboard_mouse_lock(void);
void keyboard_mouse_unlock(void);
bool keyboard_mouse_generation_is_current(uint32_t generation);
