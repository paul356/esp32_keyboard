/*
 * Serialization for mouse-key state, report delivery and route transitions.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include "mouse_session.h"

#if defined(ESP_PLATFORM)

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_mouse_session_mutex = NULL;

void mouse_session_lock_init(void)
{
    if (s_mouse_session_mutex == NULL) {
        SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutex();
        if (mutex != NULL) {
            s_mouse_session_mutex = mutex;
        }
    }
}

void mouse_session_lock(void)
{
    if (s_mouse_session_mutex != NULL) {
        xSemaphoreTakeRecursive(s_mouse_session_mutex, portMAX_DELAY);
    }
}

void mouse_session_unlock(void)
{
    if (s_mouse_session_mutex != NULL) {
        xSemaphoreGiveRecursive(s_mouse_session_mutex);
    }
}

#else

void mouse_session_lock_init(void)
{
}

void mouse_session_lock(void)
{
}

void mouse_session_unlock(void)
{
}

#endif
