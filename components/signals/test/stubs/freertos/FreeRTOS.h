#ifndef FREERTOS_H
#define FREERTOS_H

// Host test stub: only what signals.cpp uses.
#include <cstdint>

typedef uint32_t TickType_t;
typedef int BaseType_t;

#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
#define pdFALSE 0
#define pdTRUE 1

#endif
