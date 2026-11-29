// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock freertos/timers.h for host unit tests (SH-14).
 *
 * Types and prototypes only — the test that compiles status_led.c supplies
 * the definitions and fires the callback itself.
 */

#pragma once

#include <stdint.h>

typedef void *TimerHandle_t;
typedef void (*TimerCallbackFunction_t)(TimerHandle_t timer);

TimerHandle_t xTimerCreate(const char *name, uint32_t period_ticks,
                           int auto_reload, void *timer_id,
                           TimerCallbackFunction_t callback);
int xTimerStart(TimerHandle_t timer, uint32_t block_ticks);
int xTimerStop(TimerHandle_t timer, uint32_t block_ticks);
