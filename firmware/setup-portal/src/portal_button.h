// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: the 10-second button hold (BUG-379)
 *
 * REQ §7 / §9.3: a 10 s hold is a factory reset. The runtime firmwares get it
 * from the shared button_handler.c; the portal cannot link that (it drives
 * the effects engine, which the portal has no room for), so until BUG-379 the
 * button did nothing while the portal was running — and a lamp provisioned
 * onto a network nobody could reach it on had no end-user way out.
 *
 * This is the hold detector only. Pure, no ESP-IDF: host-tested in
 * firmware/tests/host/test_portal_button.c. main.c samples the GPIO and runs
 * the shared erasure when it fires.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PORTAL_BUTTON_HOLD_MS     10000u  /**< REQ §7: same hold as the runtime firmwares */
#define PORTAL_BUTTON_RELEASE_MS  50u     /**< a release shorter than this is contact bounce */

typedef struct {
    bool     armed;        /**< the button has been seen released since boot */
    bool     holding;      /**< a press is being timed */
    bool     fired;        /**< this press already fired */
    uint32_t press_ms;     /**< when the timed press began */
    uint32_t release_ms;   /**< when the current run of released samples began */
    bool     releasing;    /**< inside such a run */
} portal_button_t;

/**
 * Feed one sample. Returns true exactly once per press, when the button has
 * been held for PORTAL_BUTTON_HOLD_MS.
 *
 * A button that reads pressed from the very first sample never fires: a
 * shorted or stuck line must not put the recovery firmware into a reset loop.
 * now_ms may wrap.
 */
bool portal_button_update(portal_button_t *b, bool pressed, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
