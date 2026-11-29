// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee Identify overlay (BUG-444, REQ §5.3)
 *
 * What the lamp shows while a coordinator identifies it: the ZCL Identify
 * command and the Trigger Effect command. Pure logic with no SDK or FreeRTOS
 * calls, so the host tests run it; main.c owns the locking, the clock and the
 * effects engine's overlay hook.
 *
 * The overlay replaces the rendered frame and never touches the engine's
 * state, so nothing about it reaches NVS and the lamp's own state is what
 * shows when it ends.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rgbw_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ZB_IDENTIFY_NONE = 0,
    ZB_IDENTIFY_TIMED,          /* Identify command: slow white breathing      */
    ZB_IDENTIFY_BLINK,          /* Trigger Effect 0x00: on/off once            */
    ZB_IDENTIFY_BREATHE,        /* Trigger Effect 0x01: 15 one-second breaths  */
    ZB_IDENTIFY_OKAY,           /* Trigger Effect 0x02: green for 1 s          */
    ZB_IDENTIFY_CHANNEL_CHANGE, /* Trigger Effect 0x0b: orange for 8 s         */
} zb_identify_kind_t;

/* Trigger Effect identifiers that end an effect rather than start one. */
#define ZB_IDENTIFY_EFFECT_FINISH 0xfe
#define ZB_IDENTIFY_EFFECT_STOP   0xff

typedef struct {
    zb_identify_kind_t kind;
    uint32_t start_ms;
    uint32_t end_ms;
} zb_identify_t;

/**
 * Start an overlay. Asking again for the kind already running only moves its
 * end, so a repeated command does not restart the animation.
 * @return true if the visible effect changed (the caller logs the start).
 */
bool zb_identify_start(zb_identify_t *z, zb_identify_kind_t kind,
                       uint32_t now_ms, uint32_t duration_ms);

/** End the overlay now. @return true if one was running. */
bool zb_identify_stop(zb_identify_t *z);

/**
 * The stack's Identify Time countdown ended or was zeroed. It belongs to the
 * timed Identify alone, so a Trigger Effect showing now carries on.
 * @return true if a timed Identify was ended.
 */
bool zb_identify_timed_off(zb_identify_t *z);

/**
 * The stack says Identify Time was set. A Trigger Effect showing now keeps
 * the lamp until it ends; only an explicit Identify command replaces it.
 * @return true if a timed Identify may show.
 */
bool zb_identify_timed_may_show(const zb_identify_t *z);

/**
 * Apply a Trigger Effect identifier: start its effect, end at the finish of
 * the current cycle (0xfe), or stop now (0xff).
 * @return false for an identifier the ZCL does not define; nothing changes.
 */
bool zb_identify_trigger(zb_identify_t *z, uint8_t effect_id, uint32_t now_ms);

/** Clear an overlay whose time is up. @return true if this call ended it. */
bool zb_identify_expire(zb_identify_t *z, uint32_t now_ms);

/**
 * Draw the overlay into px.
 * @return true if px was written; false leaves it alone (nothing is running).
 */
bool zb_identify_render(const zb_identify_t *z, uint32_t now_ms,
                        rgbw_color_t *px, uint16_t n);

/** A readable name for logs. */
const char *zb_identify_kind_name(zb_identify_kind_t kind);

/** Identify command payload: uint16 Identify Time, seconds, little-endian. */
bool zb_identify_parse_time(const uint8_t *payload, size_t len, uint16_t *seconds);

/** Trigger Effect payload: uint8 effect identifier, uint8 effect variant. */
bool zb_identify_parse_effect(const uint8_t *payload, size_t len, uint8_t *effect_id);

#ifdef __cplusplus
}
#endif
