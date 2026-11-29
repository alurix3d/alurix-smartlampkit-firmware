// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "nvs_flash.h"
#include "nvs.h"
#include "esp_timer.h"
#include <stdint.h>
#include <string.h>
#include "lamp_nvs.h"

// Define max 20 events for the rolling log
#define MAX_THERMAL_EVENTS 20

typedef struct {
    uint32_t timestamp;  // Seconds since boot (or UNIX epoch if SNTP valid)
    float temperature;   // Measured temp in C
    uint8_t cap_percent; // Throttle cap percentage (0-100)
    char reason[16];     // Event string mapping
} thermal_event_t;

/**
 * Append a thermal event to the rolling NVS log (EH-07).
 * Uses the same variable-length oldest-first (FIFO) blob layout as
 * thermal_manager.c so cross-firmware NVS reads see identical ordering
 * and entry counts without zero-padded phantom entries.
 */
static inline void append_thermal_event(uint32_t timestamp, float temp, uint8_t cap, const char* reason) {
    if (!reason) return;

    nvs_handle_t handle;
    if (nvs_open(NVS_NS_THERMAL, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }

    thermal_event_t events[MAX_THERMAL_EVENTS];
    size_t sz = sizeof(events);
    int count = 0;

    memset(events, 0, sizeof(events));

    // Read existing variable-length blob
    if (nvs_get_blob(handle, NVS_KEY_THERMAL_LOGS, events, &sz) == ESP_OK) {
        count = (int)(sz / sizeof(thermal_event_t));
        if (count > MAX_THERMAL_EVENTS) {
            count = MAX_THERMAL_EVENTS;
        }
    }

    // Shift oldest entry (index 0) out when full
    if (count >= MAX_THERMAL_EVENTS) {
        memmove(&events[0], &events[1], sizeof(thermal_event_t) * (MAX_THERMAL_EVENTS - 1));
        count = MAX_THERMAL_EVENTS - 1;
    }

    // Use uptime seconds when wall-clock timestamp is unavailable (0)
    uint32_t ts = (timestamp > 0) ? timestamp : (uint32_t)(esp_timer_get_time() / 1000000ULL);

    // Append newest event at tail (index count)
    events[count].timestamp = ts;
    events[count].temperature = temp;
    events[count].cap_percent = cap;
    strncpy(events[count].reason, reason, sizeof(events[count].reason) - 1);
    events[count].reason[sizeof(events[count].reason) - 1] = '\0';
    count++;

    // Save variable-size blob back to NVS
    nvs_set_blob(handle, NVS_KEY_THERMAL_LOGS, events, (size_t)count * sizeof(thermal_event_t));
    nvs_commit(handle);
    nvs_close(handle);
}
