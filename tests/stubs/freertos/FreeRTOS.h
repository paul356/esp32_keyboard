#ifndef TEST_STUB_FREERTOS_H
#define TEST_STUB_FREERTOS_H

#include <stdint.h>

typedef uint32_t TickType_t;

#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))

typedef struct {
    int unused;
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED { 0 }

void test_port_enter_critical(portMUX_TYPE *lock);
void test_port_exit_critical(portMUX_TYPE *lock);

#define portENTER_CRITICAL(lock) test_port_enter_critical(lock)
#define portEXIT_CRITICAL(lock) test_port_exit_critical(lock)

#endif
