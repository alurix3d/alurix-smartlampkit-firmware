// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_timer.h for host unit tests.
 *
 * Provides a fake monotonic clock the test drives directly: set
 * g_mock_esp_timer_us to whatever "now" should be. Starting at 0 matches a
 * freshly booted device, which is what uptime-stamped code (the event log,
 * boot validation) expects to see first.
 */

#pragma once

#include <stdint.h>

static int64_t g_mock_esp_timer_us = 0;

static inline int64_t esp_timer_get_time(void)
{
    return g_mock_esp_timer_us;
}
