// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee Identify overlay (BUG-444). See zb_identify.h.
 */

#include "zb_identify.h"

#define ZB_IDENTIFY_TIMED_PERIOD_MS   2000u
#define ZB_IDENTIFY_BREATHE_PERIOD_MS 1000u
#define ZB_IDENTIFY_BLINK_MS          1000u
#define ZB_IDENTIFY_BREATHE_COUNT     15u
#define ZB_IDENTIFY_OKAY_MS           1000u
#define ZB_IDENTIFY_CHANNEL_MS        8000u

/* Signed distance, so the comparison holds across the 49-day clock wrap. */
static bool time_reached(uint32_t now_ms, uint32_t when_ms)
{
    return (int32_t)(now_ms - when_ms) >= 0;
}

/* The period a kind repeats at, or 0 when it has no cycles to finish. */
static uint32_t cycle_ms(zb_identify_kind_t kind)
{
    switch (kind) {
    case ZB_IDENTIFY_TIMED:   return ZB_IDENTIFY_TIMED_PERIOD_MS;
    case ZB_IDENTIFY_BREATHE: return ZB_IDENTIFY_BREATHE_PERIOD_MS;
    default:                  return 0;
    }
}

/* Full at the start of the period, so the lamp answers at once; dark halfway. */
static uint8_t breath_level(uint32_t elapsed_ms, uint32_t period_ms)
{
    uint32_t half = period_ms / 2;
    uint32_t pos = elapsed_ms % period_ms;
    uint32_t dist = pos < half ? half - pos : pos - half;
    return (uint8_t)(255u * dist / half);
}

bool zb_identify_start(zb_identify_t *z, zb_identify_kind_t kind,
                       uint32_t now_ms, uint32_t duration_ms)
{
    bool changed = z->kind != kind;
    if (changed) {
        z->kind = kind;
        z->start_ms = now_ms;
    }
    z->end_ms = now_ms + duration_ms;
    return changed;
}

bool zb_identify_stop(zb_identify_t *z)
{
    bool was_running = z->kind != ZB_IDENTIFY_NONE;
    z->kind = ZB_IDENTIFY_NONE;
    return was_running;
}

bool zb_identify_timed_off(zb_identify_t *z)
{
    if (z->kind != ZB_IDENTIFY_TIMED) {
        return false;
    }
    z->kind = ZB_IDENTIFY_NONE;
    return true;
}

bool zb_identify_timed_may_show(const zb_identify_t *z)
{
    return z->kind == ZB_IDENTIFY_NONE || z->kind == ZB_IDENTIFY_TIMED;
}

bool zb_identify_trigger(zb_identify_t *z, uint8_t effect_id, uint32_t now_ms)
{
    switch (effect_id) {
    case 0x00:
        zb_identify_start(z, ZB_IDENTIFY_BLINK, now_ms, ZB_IDENTIFY_BLINK_MS);
        return true;
    case 0x01:
        zb_identify_start(z, ZB_IDENTIFY_BREATHE, now_ms,
                          ZB_IDENTIFY_BREATHE_COUNT * ZB_IDENTIFY_BREATHE_PERIOD_MS);
        return true;
    case 0x02:
        zb_identify_start(z, ZB_IDENTIFY_OKAY, now_ms, ZB_IDENTIFY_OKAY_MS);
        return true;
    case 0x0b:
        zb_identify_start(z, ZB_IDENTIFY_CHANNEL_CHANGE, now_ms, ZB_IDENTIFY_CHANNEL_MS);
        return true;
    case ZB_IDENTIFY_EFFECT_FINISH: {
        uint32_t period = cycle_ms(z->kind);
        if (period > 0) {
            uint32_t into = (now_ms - z->start_ms) % period;
            uint32_t finish = into == 0 ? now_ms : now_ms + (period - into);
            /* Only ever earlier: a timed Identify may have under a cycle left. */
            if ((int32_t)(finish - z->end_ms) < 0) {
                z->end_ms = finish;
            }
        }
        return true;
    }
    case ZB_IDENTIFY_EFFECT_STOP:
        zb_identify_stop(z);
        return true;
    default:
        return false;
    }
}

bool zb_identify_expire(zb_identify_t *z, uint32_t now_ms)
{
    if (z->kind == ZB_IDENTIFY_NONE || !time_reached(now_ms, z->end_ms)) {
        return false;
    }
    z->kind = ZB_IDENTIFY_NONE;
    return true;
}

bool zb_identify_render(const zb_identify_t *z, uint32_t now_ms,
                        rgbw_color_t *px, uint16_t n)
{
    if (z->kind == ZB_IDENTIFY_NONE || time_reached(now_ms, z->end_ms)) {
        return false;
    }

    uint32_t elapsed = now_ms - z->start_ms;
    rgbw_color_t color = COLOR_BLACK;

    switch (z->kind) {
    case ZB_IDENTIFY_TIMED:
    case ZB_IDENTIFY_BREATHE:
        color.w = breath_level(elapsed, cycle_ms(z->kind));
        break;
    case ZB_IDENTIFY_BLINK:
        color.w = elapsed < ZB_IDENTIFY_BLINK_MS / 2 ? 255 : 0;
        break;
    case ZB_IDENTIFY_OKAY:
        color = COLOR_GREEN;
        break;
    case ZB_IDENTIFY_CHANNEL_CHANGE:
        color = COLOR_ORANGE;
        break;
    default:
        return false;
    }

    for (uint16_t i = 0; i < n; i++) {
        px[i] = color;
    }
    return true;
}

const char *zb_identify_kind_name(zb_identify_kind_t kind)
{
    switch (kind) {
    case ZB_IDENTIFY_TIMED:          return "identify";
    case ZB_IDENTIFY_BLINK:          return "blink";
    case ZB_IDENTIFY_BREATHE:        return "breathe";
    case ZB_IDENTIFY_OKAY:           return "okay";
    case ZB_IDENTIFY_CHANNEL_CHANGE: return "channel_change";
    default:                         return "none";
    }
}

bool zb_identify_parse_time(const uint8_t *payload, size_t len, uint16_t *seconds)
{
    if (payload == NULL || len < 2) {
        return false;
    }
    *seconds = (uint16_t)(payload[0] | (payload[1] << 8));
    return true;
}

bool zb_identify_parse_effect(const uint8_t *payload, size_t len, uint8_t *effect_id)
{
    if (payload == NULL || len < 2) {
        return false;
    }
    *effect_id = payload[0];
    return true;
}
