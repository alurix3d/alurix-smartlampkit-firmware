// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial transport for the API core (BUG-157)
 *
 * Serves api_routes[] over USB CDC, with the NDJSON envelope of
 * usb_api_envelope.h. Same paths, methods, bodies, status codes and error
 * strings as HTTP (REQ §11.1) — the envelope is the only addition.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Install the USB Serial/JTAG driver and take ownership of the TX stream.
 *
 * Call this BEFORE event_log_init(): it replaces the console's polling
 * non-blocking reads with driver-backed blocking ones, and the shared
 * listener task must be created after that swap, not during it.
 *
 * Also chains a vprintf hook onto the log path so a log line can never be
 * written between the pieces of a response frame.
 *
 * A no-op returning ESP_OK when CONFIG_SMARTLAMP_ENABLE_USB_API is off.
 */
esp_err_t usb_api_init(void);

/**
 * Start answering requests. Call after web_server_start(), so the core and
 * everything it reaches are up.
 *
 * A request arriving before this is not answered; hosts retry the hello (see
 * the client's framing rules in the user documentation).
 */
esp_err_t usb_api_start(void);

/**
 * The transport differences the user documentation must list, verbatim.
 *
 * Shared so the doc and the firmware cannot drift: test_api_doc_contract.py
 * asserts the documented list is exactly this one. Anything not on it is a
 * bug in one transport or the other, not a documented difference.
 */
extern const char *const usb_api_transport_differences[];
extern const unsigned usb_api_transport_difference_count;

#ifdef __cplusplus
}
#endif
