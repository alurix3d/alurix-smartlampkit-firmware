// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock freertos/semphr.h for host unit tests (BUG-250).
 *
 * Host tests are single-threaded (task functions run inline via the
 * xTaskCreate shim), so the mutex is a no-op sentinel.
 */

#pragma once

typedef void *SemaphoreHandle_t;

#ifndef portMAX_DELAY
#define portMAX_DELAY 0xFFFFFFFFu
#endif

static inline SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return (SemaphoreHandle_t)1;
}

static inline int xSemaphoreTake(SemaphoreHandle_t sem, unsigned long ticks)
{
    (void)sem; (void)ticks;
    return 1; /* pdTRUE */
}

static inline int xSemaphoreGive(SemaphoreHandle_t sem)
{
    (void)sem;
    return 1; /* pdTRUE */
}
