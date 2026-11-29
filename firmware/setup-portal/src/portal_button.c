// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal 10-second button hold (BUG-379).
 * See portal_button.h. Pure; host-tested.
 */

#include "portal_button.h"

bool portal_button_update(portal_button_t *b, bool pressed, uint32_t now_ms)
{
    if (!pressed) {
        if (!b->releasing) {
            b->releasing = true;
            b->release_ms = now_ms;
        }
        /* Unsigned subtraction: correct across a wrap of now_ms. */
        if (!b->holding || (now_ms - b->release_ms) >= PORTAL_BUTTON_RELEASE_MS) {
            b->armed = true;
            b->holding = false;
            b->fired = false;
        }
        return false;
    }

    b->releasing = false;
    if (!b->armed) {
        return false;
    }
    if (!b->holding) {
        b->holding = true;
        b->press_ms = now_ms;
        return false;
    }
    if (!b->fired && (now_ms - b->press_ms) >= PORTAL_BUTTON_HOLD_MS) {
        b->fired = true;
        return true;
    }
    return false;
}
