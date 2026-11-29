// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial API unsolicited events (BUG-318)
 *
 * See usb_api_events.h. Pure cJSON; no ESP-IDF.
 */

#include "usb_api_events.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
    const char *name;
    uint32_t    bit;
} s_events[] = {
    { "state",   USB_EVT_STATE   },
    { "thermal", USB_EVT_THERMAL },
    { "boot",    USB_EVT_BOOT    },
};
#define EVENT_COUNT (sizeof(s_events) / sizeof(s_events[0]))

const char *usb_events_parse_subscribe(const cJSON *list, uint32_t *mask)
{
    if (!cJSON_IsArray(list)) {
        return "Invalid subscribe: expected an array of event names";
    }
    uint32_t m = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, list) {
        if (!cJSON_IsString(it)) {
            return "Invalid subscribe: expected an array of event names";
        }
        bool known = false;
        for (size_t i = 0; i < EVENT_COUNT; i++) {
            if (strcmp(it->valuestring, s_events[i].name) == 0) {
                m |= s_events[i].bit;
                known = true;
                break;
            }
        }
        if (!known) {
            return "Unknown event";
        }
    }
    if (mask != NULL) {
        *mask = m;
    }
    return NULL;
}

cJSON *usb_events_mask_to_json(uint32_t mask)
{
    cJSON *arr = cJSON_CreateArray();
    if (arr == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < EVENT_COUNT; i++) {
        if (mask & s_events[i].bit) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(s_events[i].name));
        }
    }
    return arr;
}

char *usb_events_frame(const char *name, uint32_t seq, cJSON *data)
{
    cJSON *frame = cJSON_CreateObject();
    if (frame == NULL) {
        cJSON_Delete(data);
        return NULL;
    }
    cJSON_AddStringToObject(frame, "event", name);
    cJSON_AddNumberToObject(frame, "seq", seq);
    if (data != NULL) {
        cJSON_AddItemToObject(frame, "data", data);
    }

    char *json = cJSON_PrintUnformatted(frame);
    cJSON_Delete(frame);
    if (json == NULL) {
        return NULL;
    }
    size_t len = strlen(json);
    char *line = realloc(json, len + 2);
    if (line == NULL) {
        free(json);
        return NULL;
    }
    line[len]     = '\n';
    line[len + 1] = '\0';
    return line;
}

void usb_events_subscribe(usb_events_t *ev, uint32_t mask)
{
    ev->mask = mask & USB_EVT_ALL;
    ev->resync = (ev->mask != 0);
    free(ev->last_state);
    ev->last_state = NULL;
    ev->last_thermal[0] = '\0';
}

/** Emit one event. Takes ownership of `data`. False ends the subscription. */
static bool emit_event(usb_events_t *ev, const char *name, cJSON *data,
                       usb_events_emit_fn emit, void *emit_ctx)
{
    ev->seq++;
    char *frame = usb_events_frame(name, ev->seq, data);
    bool ok = (frame != NULL) && emit(emit_ctx, frame);
    free(frame);
    if (!ok) {
        usb_events_subscribe(ev, 0);
    }
    return ok;
}

bool usb_events_poll(usb_events_t *ev, const usb_events_sources_t *src,
                     usb_events_emit_fn emit, void *emit_ctx)
{
    if (ev->mask == 0) {
        return true;
    }
    bool force = ev->resync;
    ev->resync = false;

    if (force && (ev->mask & USB_EVT_BOOT) && src->boot != NULL) {
        if (!emit_event(ev, "boot", src->boot(src->ctx), emit, emit_ctx)) {
            return false;
        }
    }

    if ((ev->mask & USB_EVT_STATE) && src->state != NULL) {
        cJSON *data = src->state(src->ctx);
        char *printed = (data != NULL) ? cJSON_PrintUnformatted(data) : NULL;
        if (printed == NULL) {
            cJSON_Delete(data);     /* out of heap: try again next poll */
        } else if (force || ev->last_state == NULL ||
                   strcmp(printed, ev->last_state) != 0) {
            free(ev->last_state);
            ev->last_state = printed;
            if (!emit_event(ev, "state", data, emit, emit_ctx)) {
                return false;
            }
        } else {
            free(printed);
            cJSON_Delete(data);
        }
    }

    if ((ev->mask & USB_EVT_THERMAL) && src->thermal != NULL) {
        cJSON *data = src->thermal(src->ctx);
        if (data == NULL) {
            return true;            /* out of heap: try again next poll */
        }
        const cJSON *status = cJSON_GetObjectItem(data, "status");
        const char *s = cJSON_IsString(status) ? status->valuestring : "";
        if (force || strcmp(s, ev->last_thermal) != 0) {
            snprintf(ev->last_thermal, sizeof(ev->last_thermal), "%s", s);
            if (!emit_event(ev, "thermal", data, emit, emit_ctx)) {
                return false;
            }
        } else {
            cJSON_Delete(data);
        }
    }
    return true;
}
