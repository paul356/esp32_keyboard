#pragma once

int register_keyboard_reporter(void);
void keyboard_mouse_reset(void);
void keyboard_mouse_release_locked(void);
void keyboard_mouse_lock(void);
void keyboard_mouse_unlock(void);
bool keyboard_mouse_generation_is_current(uint32_t generation);
