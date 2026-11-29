// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial API unsolicited events (BUG-318)
 *
 * A host that holds the USB port open can ask to be told when something
 * changes, instead of polling:
 *
 *   request   {"id": 1, "subscribe": ["state", "thermal", "boot"]}
 *   response  {"id": 1, "status": 200, "body": {"events": [...], "seq": 41}}
 *   event     {"event": "state", "seq": 42, "data": { ...GET /api/state... }}
 *
 * Opt-in, per connection: nothing is sent until a host subscribes, and
 * `"subscribe": []` stops it. `subscribe` is an envelope request, not a
 * route, so the route table — and the HTTP/USB parity it guarantees — is
 * untouched.
 *
 * `seq` counts every event the lamp tried to send since boot. A host that
 * sees a gap lost an event. A write the host does not drain ends the
 * subscription (see usb_events_poll), so a closed port never costs more than
 * one stalled write.
 *
 * Pure cJSON, no ESP-IDF: which events fire, in which order, with which
 * sequence numbers is proven on the host (test_usb_api_events.c). usb_api.c
 * supplies the data sources, the lock and the task.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USB_EVT_STATE   (1u << 0)   /**< any change to GET /api/state's body          */
#define USB_EVT_THERMAL (1u << 1)   /**< thermal status transition: ok/throttling/fault */
#define USB_EVT_BOOT    (1u << 2)   /**< once per subscription: reset reason, uptime   */
#define USB_EVT_ALL     (USB_EVT_STATE | USB_EVT_THERMAL | USB_EVT_BOOT)

/**
 * Parse the value of the envelope's `subscribe` key: an array of event
 * names, possibly empty. Duplicates are allowed.
 *
 * @return NULL and `*mask` set on success, or the error string for a 400.
 */
const char *usb_events_parse_subscribe(const cJSON *list, uint32_t *mask);

/** The names in `mask`, in canonical order, as a new JSON array. */
cJSON *usb_events_mask_to_json(uint32_t mask);

/**
 * Serialise one event frame, newline-terminated. Takes ownership of `data`
 * (NULL omits the key). Caller free()s; NULL on allocation failure.
 */
char *usb_events_frame(const char *name, uint32_t seq, cJSON *data);

/** Where event data comes from. Each returns a new object the tracker owns. */
typedef struct {
    cJSON *(*state)(void *ctx);     /**< the GET /api/state body           */
    cJSON *(*thermal)(void *ctx);   /**< object carrying a "status" string  */
    cJSON *(*boot)(void *ctx);
    void   *ctx;
} usb_events_sources_t;

/** Write one frame; false if it could not be delivered. */
typedef bool (*usb_events_emit_fn)(void *ctx, const char *frame);

typedef struct {
    uint32_t mask;
    uint32_t seq;
    bool     resync;            /**< report everything subscribed on the next poll */
    char    *last_state;        /**< printed state body last reported               */
    char     last_thermal[16];  /**< thermal status last reported                   */
} usb_events_t;

/**
 * Replace the subscription. A non-empty mask schedules a resync: the next
 * poll sends `boot` (if subscribed) and the current `state` and `thermal`,
 * so a host gets its baseline without a separate GET. An empty mask ends it.
 */
void usb_events_subscribe(usb_events_t *ev, uint32_t mask);

/**
 * Compare the sources with what was last reported and emit what changed.
 *
 * Order within one poll is boot, state, thermal. Every emitted event takes
 * the next `seq`, delivered or not. A failed emit ends the subscription and
 * returns false: a host that has stopped reading must re-subscribe, and a
 * lamp with no host stops paying for writes nobody reads.
 */
bool usb_events_poll(usb_events_t *ev, const usb_events_sources_t *src,
                     usb_events_emit_fn emit, void *emit_ctx);

#ifdef __cplusplus
}
#endif
