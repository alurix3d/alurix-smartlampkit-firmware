// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial transport for the API core (BUG-157)
 *
 * See usb_api.h. Three things are worth knowing before changing this file.
 *
 * ── One reader, not two ──────────────────────────────────────────────────
 * The shared console listener (event_log.c) already owns stdin, for every
 * firmware that has one. A second reader would race it for characters, and
 * would still pay its 50 ms empty-FIFO poll — up to 200 ms for a 200-byte
 * request spread over four 64-byte USB packets, which is incompatible with
 * both the latency claim and 30 FPS pixel streaming. So this registers a line
 * sink on that listener instead, and installs the USB Serial/JTAG driver so
 * its fgetc() blocks on data rather than polling.
 *
 * Dispatch therefore runs ON the listener task, which is why event_log.c
 * gives that task httpd's stack and priority in USB-API builds.
 *
 * ── A frame is one write, and logs cannot split it ───────────────────────
 * Logs share this stream from the bootloader banner onward, and an ESP_LOG
 * from any task could otherwise land between the pieces of a response. Every
 * frame is written under s_tx_lock, and a chained vprintf hook takes the same
 * lock. That leaves the host with a trivial rule: a line starting with '{'
 * that parses as a frame is a frame, anything else is log text.
 *
 * ── No host is the normal case ───────────────────────────────────────────
 * The lamp spends most of its life on a charger with nothing enumerating it.
 * Writes bound how long they may STALL (USB_API_TX_STALL_MS per chunk, not a
 * whole-frame budget — see there) and drop the remainder rather than queue
 * it, so nothing blocks and the heap stays flat. ESP-IDF's own VFS path already behaves this way for logs: after
 * one 50 ms attempt fails it drops every byte until the host drains again.
 */

#include "usb_api.h"

#if CONFIG_SMARTLAMP_ENABLE_USB_API

#include "api_core.h"
#include "api_handlers.h"
#include "usb_api_envelope.h"
#include "usb_api_events.h"
#include "event_log.h"
#include "lamp_boot_count.h"
#include "lamp_reset_reason.h"

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include <stdlib.h>
#include <string.h>
#include "lamp_err_str.h"

static const char *TAG = "usb-api";

/**
 * How long a single write may STALL before the host is presumed gone.
 *
 * Deliberately not a whole-frame budget. GET /api/log streams the persisted
 * log — tens of kilobytes — and USB full-speed bulk moves 64 bytes per 1 ms
 * frame, so 32 KB legitimately takes about half a second. A total budget
 * truncated exactly those responses mid-frame, and a truncated frame never
 * parses, so the host saw a timeout rather than an error (caught on DF10
 * once the bench log had grown past a few KB).
 *
 * Bounding the stall instead keeps the no-host guarantee — nothing drains,
 * the first chunk times out, the frame is dropped — while letting a host
 * that IS draining receive a response of any size.
 */
#define USB_API_TX_STALL_MS 100

/** Per-call write size. Must stay well under the TX ring, which rejects a
 *  send larger than its capacity outright rather than sending part of it. */
#define USB_API_TX_CHUNK 256

#define USB_API_TX_RING 2048
#define USB_API_RX_RING (2 * CONFIG_SMARTLAMP_USB_API_MAX_LINE)

/**
 * How long a log call waits for the frame lock before giving up — and giving
 * up means DROPPING the line, not writing it anyway.
 *
 * Bounded because REQ §13.1 forbids the serial path delaying the LED render
 * loop: a task that logs must never be stalled behind a slow host.
 *
 * Dropping rather than writing is the part that matters. A frame is a
 * protocol guarantee — a client that receives a split frame cannot parse it
 * and so sees *no reply at all* — whereas a log line is best-effort
 * diagnostics. Writing unsynchronised would trade a guarantee for a nicety,
 * and ESP-IDF's own console already drops log bytes under back-pressure.
 *
 * Scope of the guarantee, and it is worth being exact because the obvious
 * reading is wrong: this covers everything routed through
 * esp_log_set_vprintf, which is all ESP_LOGx. It does NOT cover
 * ESP_EARLY_LOGx, which expands to esp_rom_printf and writes straight to the
 * ROM console — past stdout, past the hook, past any mutex this application
 * can hold. IDF's HAL internals (adc_hal, bus_lock) log that way because
 * they must run in ISR and pre-scheduler contexts.
 *
 * Those calls are compiled out at the shipped log level and only appear in a
 * VERBOSE build, where they DO splice text mid-frame — measured on the bench
 * (run 34189637763 and reproduced locally):
 *
 *     ..."ip":"<lamp ip>","nuD (116657) adc_hal: clk_src_freq...m_leds"
 *
 * So the USB API requires a console at INFO or below, which is what ships;
 * the HIL job builds a separate image for its suite rather than running it
 * against the VERBOSE overlay. This lock closes the ESP_LOGx hole — it never
 * fired during those failures — it does not and cannot close that one.
 */
#define USB_API_LOG_LOCK_MS 100

/**
 * How often a subscribed host's sources are compared with what it was last
 * told (BUG-318). A change is reported within this long; a brightness drag
 * at 30 Hz arrives as at most 10 state events a second, each carrying the
 * newest state.
 */
#define USB_API_EVENT_POLL_MS 100

static SemaphoreHandle_t s_tx_lock;          /* recursive: the drop WARN logs
                                              * from inside the write path */
static vprintf_like_t    s_prev_vprintf;
static bool              s_started;

const char *const usb_api_transport_differences[] = {
    "An unknown path returns 404; over HTTP the captive-portal handler serves the web UI with 200.",
    "There is no mDNS discovery — the device is the serial port you opened.",
    "One host at a time: the port is exclusive.",
    "Requests are processed strictly in order, one at a time.",
    "`GET /api/coredump` and `DELETE /api/coredump` answer 405 `HTTP only` — a binary image has no place in the line envelope.",
    "Events (`subscribe`, §5.9) exist only over USB — HTTP has no open stream to carry them.",
    /* CW-06 */
    "A `POST` or `DELETE` over HTTP whose `Origin` header names another site answers 403 `Cross-origin request forbidden` (§3); USB has no browser behind it and no such check.",
};
const unsigned usb_api_transport_difference_count =
    sizeof(usb_api_transport_differences) / sizeof(usb_api_transport_differences[0]);

/* --------------------------------------------------------------------- *
 * TX
 * --------------------------------------------------------------------- */

static inline void tx_lock(void)
{
    if (s_tx_lock != NULL) {
        xSemaphoreTakeRecursive(s_tx_lock, portMAX_DELAY);
    }
}

static inline void tx_unlock(void)
{
    if (s_tx_lock != NULL) {
        xSemaphoreGiveRecursive(s_tx_lock);
    }
}

/** Write bytes, giving each chunk its own stall budget. False if any were dropped. */
static bool tx_raw(const char *data, size_t len)
{
    while (len > 0) {
        size_t chunk = (len > USB_API_TX_CHUNK) ? USB_API_TX_CHUNK : len;
        int n = usb_serial_jtag_write_bytes(data, chunk,
                                            pdMS_TO_TICKS(USB_API_TX_STALL_MS));
        if (n <= 0) {
            /* Nothing moved in USB_API_TX_STALL_MS: no host, or one that has
             * stopped reading. Drop the rest rather than queue it. */
            return false;
        }
        data += n;
        len  -= (size_t)n;
    }
    return true;
}

/** Defined with the log path below; called here once the wire is free. */
static void report_log_drops(void);

/** Write one complete frame under the lock. Takes ownership of nothing. */
static void tx_frame(const char *frame)
{
    if (frame == NULL) {
        return;
    }
    tx_lock();
    bool ok = tx_raw(frame, strlen(frame));
    tx_unlock();

    if (!ok) {
        ESP_LOGW(TAG, "Response dropped — host not draining");
    }
    report_log_drops();
}

/* Chunk sink for the one text route, used while the lock is already held. */
typedef struct {
    bool dropped;
} text_ctx_t;

static void tx_text_chunk(void *ctx, const char *chunk, size_t len)
{
    text_ctx_t *tc = (text_ctx_t *)ctx;
    if (tc->dropped) {
        return; /* Host has stopped draining; do not stall on every chunk. */
    }
    if (!tx_raw(chunk, len)) {
        tc->dropped = true;
    }
}

static void tx_text_escaped(void *ctx, const char *chunk, size_t len)
{
    usb_api_json_escape(chunk, len, tx_text_chunk, ctx);
}

/* --------------------------------------------------------------------- *
 * Log interleaving
 * --------------------------------------------------------------------- */

/** Log lines discarded to keep a frame intact; reported once the wire is free. */
static volatile uint32_t s_log_drops;

static int usb_api_vprintf(const char *fmt, va_list args)
{
    if (s_tx_lock == NULL) {
        return s_prev_vprintf(fmt, args);
    }

    if (xSemaphoreTakeRecursive(s_tx_lock,
                                pdMS_TO_TICKS(USB_API_LOG_LOCK_MS)) != pdTRUE) {
        /* A frame is mid-write. Writing now would split it, and a split frame
         * is unparseable — the client sees nothing, not an error. Drop the
         * line; tx_frame() reports how many were lost. */
        s_log_drops++;
        return 0;
    }

    int n = s_prev_vprintf(fmt, args);
    xSemaphoreGiveRecursive(s_tx_lock);
    return n;
}

/** Announce dropped log lines, once, with the lock released. */
static void report_log_drops(void)
{
    uint32_t dropped = s_log_drops;
    if (dropped == 0) {
        return;
    }
    s_log_drops = 0;
    /* Never silent: losing diagnostics is a real cost and hiding it would
     * make the next VERBOSE-level investigation harder, not easier. */
    ESP_LOGW(TAG, "%u log line(s) dropped while a response was on the wire",
             (unsigned)dropped);
}

/* --------------------------------------------------------------------- *
 * Dispatch
 * --------------------------------------------------------------------- */

static void send_error(const cJSON *id, int status, const char *message)
{
    char *frame = usb_api_envelope_error(id, status, message);
    tx_frame(frame);
    free(frame);
}

/**
 * The body size a route would have seen over HTTP.
 *
 * The line is an upper bound on anything inside it, so the common case costs
 * nothing. Only a line long enough to be ambiguous is re-serialised — the
 * point being that a body HTTP would reject must not be accepted here just
 * because it arrived by a different route.
 */
static int body_length(const cJSON *body, size_t line_len, uint16_t max_body)
{
    if (body == NULL) {
        return 0;
    }
    if (line_len < max_body) {
        return (int)line_len;
    }
    char *printed = cJSON_PrintUnformatted((cJSON *)body);
    if (printed == NULL) {
        return (int)line_len; /* Out of heap — judge it by the line. */
    }
    int len = (int)strlen(printed);
    free(printed);
    return len;
}

/* --------------------------------------------------------------------- *
 * Events (BUG-318)
 *
 * The tracker (usb_api_events.c) decides what to send; this supplies the
 * data, the lock, and a task that polls while a host is subscribed. The
 * task sleeps on a notification otherwise, so a lamp nobody subscribed to
 * pays nothing.
 * --------------------------------------------------------------------- */

static usb_events_t      s_events;
static SemaphoreHandle_t s_ev_lock;   /* guards s_events; taken before s_tx_lock */
static TaskHandle_t      s_ev_task;

static cJSON *ev_source_state(void *ctx)
{
    (void)ctx;
    api_out_t out = { 0 };
    api_core_get_state("/api/state", NULL, &out);
    return out.json;
}

static cJSON *ev_source_thermal(void *ctx)
{
    (void)ctx;
    return api_core_thermal_json();
}

static cJSON *ev_source_boot(void *ctx)
{
    (void)ctx;
    cJSON *b = cJSON_CreateObject();
    if (b != NULL) {
        cJSON_AddStringToObject(b, "reset_reason",
                                lamp_reset_reason_name(esp_reset_reason()));
        cJSON_AddNumberToObject(b, "boot_count", lamp_boot_count_get());
        cJSON_AddNumberToObject(b, "uptime_seconds",
                                (double)(esp_timer_get_time() / 1000000));
    }
    return b;
}

static const usb_events_sources_t s_ev_sources = {
    .state   = ev_source_state,
    .thermal = ev_source_thermal,
    .boot    = ev_source_boot,
};

static bool ev_emit(void *ctx, const char *frame)
{
    (void)ctx;
    tx_lock();
    bool ok = tx_raw(frame, strlen(frame));
    tx_unlock();
    report_log_drops();
    return ok;
}

static void usb_api_event_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_ev_lock, portMAX_DELAY);
        bool active = (s_events.mask != 0);
        xSemaphoreGive(s_ev_lock);

        ulTaskNotifyTake(pdTRUE, active ? pdMS_TO_TICKS(USB_API_EVENT_POLL_MS)
                                        : portMAX_DELAY);

        xSemaphoreTake(s_ev_lock, portMAX_DELAY);
        bool had = (s_events.mask != 0);
        bool ok = usb_events_poll(&s_events, &s_ev_sources, ev_emit, NULL);
        xSemaphoreGive(s_ev_lock);

        if (had && !ok) {
            ESP_LOGW(TAG, "Event subscription ended — host not reading");
        }
    }
}

static void handle_subscribe(const usb_api_request_t *req)
{
    uint32_t mask = 0;
    const char *err = usb_events_parse_subscribe(req->subscribe, &mask);
    if (err != NULL) {
        send_error(req->id, 400, err);
        return;
    }
    if (s_ev_task == NULL) {
        send_error(req->id, 503, "Events unavailable");
        return;
    }

    /* The reply goes out under the tracker's lock, so the task cannot send
     * this subscription's first events ahead of it. */
    xSemaphoreTake(s_ev_lock, portMAX_DELAY);
    usb_events_subscribe(&s_events, mask);
    cJSON *body = cJSON_CreateObject();
    if (body != NULL) {
        cJSON_AddItemToObject(body, "events", usb_events_mask_to_json(mask));
        cJSON_AddNumberToObject(body, "seq", s_events.seq);
    }
    char *frame = usb_api_envelope_response(req->id, 200, body);
    if (frame == NULL) {
        usb_events_subscribe(&s_events, 0);
        xSemaphoreGive(s_ev_lock);
        send_error(req->id, 500, "Out of memory");
        return;
    }
    tx_frame(frame);
    xSemaphoreGive(s_ev_lock);
    free(frame);

    ESP_LOGI(TAG, "Event subscription set (mask 0x%x)", (unsigned)mask);
    if (mask != 0) {
        xTaskNotifyGive(s_ev_task);
    }
}

static void handle_line(const char *line)
{
    usb_api_request_t req;
    usb_env_result_t parsed = usb_api_envelope_parse(line, &req);

    if (parsed == USB_ENV_SUBSCRIBE) {
        handle_subscribe(&req);
        cJSON_Delete(req.root);
        return;
    }

    if (parsed != USB_ENV_OK) {
        send_error(req.id, 400, usb_api_envelope_reason(parsed));
        cJSON_Delete(req.root);
        return;
    }

    bool path_known = false;
    const api_route_t *route = api_route_match(api_routes, api_route_count,
                                               req.method, req.path, &path_known);
    if (route == NULL) {
        send_error(req.id, path_known ? 405 : 404,
                   path_known ? API_ERR_METHOD_NOT_ALLOWED : API_ERR_NOT_FOUND);
        cJSON_Delete(req.root);
        return;
    }

    /* BUG-26: a route only HTTP can carry (a binary blob) is refused here,
     * before anything runs — the same 405 shape as a wrong method. */
    const char *http_only = api_route_transport_refusal(route, false);
    if (http_only != NULL) {
        send_error(req.id, 405, http_only);
        cJSON_Delete(req.root);
        return;
    }

    if (route->max_body > 0) {
        const char *problem = api_route_check_body_len(
            route, body_length(req.body, strlen(line), route->max_body));
        if (problem != NULL) {
            send_error(req.id, 400, problem);
            cJSON_Delete(req.root);
            return;
        }
    }

    api_out_t out;
    int status = api_core_invoke(route, req.path, req.body, &out);

    if (out.text_stream != NULL) {
        /* Streamed as an escaped JSON string so the log — 16 KB × 2 when
         * persistence is on — never has to exist in memory as one buffer.
         * The whole frame stays under one lock, so it is still one line. */
        char *prefix = usb_api_envelope_text_prefix(req.id, status);
        if (prefix != NULL) {
            text_ctx_t tc = { .dropped = false };
            tx_lock();
            if (tx_raw(prefix, strlen(prefix))) {
                out.text_stream(tx_text_escaped, &tc);
                tx_raw(USB_API_TEXT_SUFFIX, strlen(USB_API_TEXT_SUFFIX));
            } else {
                tc.dropped = true;
            }
            tx_unlock();
            if (tc.dropped) {
                ESP_LOGW(TAG, "Response dropped — host not draining");
            }
            report_log_drops();
            free(prefix);
        }
    } else if (status >= 400 && out.json == NULL) {
        send_error(req.id, status, out.err);
    } else {
        /* Takes ownership of out.json, including when it is NULL. */
        char *frame = usb_api_envelope_response(req.id, status, out.json);
        if (frame == NULL) {
            send_error(req.id, 500, "Out of memory");
        } else {
            tx_frame(frame);
            free(frame);
        }
        out.json = NULL;
    }

    cJSON_Delete(out.json);
    cJSON_Delete(req.root);

    /* Reboot and factory reset: the reply is already written, but it is still
     * in the TX ring. Drain before going away, or the host never sees it. */
    if (out.after_send != NULL) {
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(USB_API_TX_STALL_MS));
        out.after_send();
    }
}

static bool usb_api_line_sink(const char *line, bool truncated)
{
    if (!s_started) {
        return true; /* Consumed, but nothing is up yet to answer it. */
    }
    if (truncated) {
        /* The listener has already discarded to the newline, so the stream is
         * back in sync and the next request will be read whole. */
        send_error(NULL, 400, "Line too long");
        return true;
    }
    handle_line(line);
    return true;
}

/* --------------------------------------------------------------------- *
 * Lifecycle
 * --------------------------------------------------------------------- */

esp_err_t usb_api_init(void)
{
    if (s_tx_lock != NULL) {
        return ESP_OK;
    }

    s_tx_lock = xSemaphoreCreateRecursiveMutex();
    if (s_tx_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = USB_API_TX_RING,
        .rx_buffer_size = USB_API_RX_RING,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "USB Serial/JTAG driver install failed: %s",
                 lamp_err_str(err, eb, sizeof(eb)));
        vSemaphoreDelete(s_tx_lock);
        s_tx_lock = NULL;
        return err;
    }

    /* Point the console's stdin/stdout at the driver. Reads now block on data
     * instead of returning EOF into a 50 ms sleep — the whole reason the
     * listener can carry an API at all. */
    usb_serial_jtag_vfs_use_driver();

    s_prev_vprintf = esp_log_set_vprintf(usb_api_vprintf);

    ESP_LOGI(TAG, "USB Serial/JTAG driver installed (rx %d, tx %d)",
             USB_API_RX_RING, USB_API_TX_RING);
    return ESP_OK;
}

esp_err_t usb_api_start(void)
{
    if (s_tx_lock == NULL) {
        ESP_LOGE(TAG, "usb_api_start() before usb_api_init()");
        return ESP_ERR_INVALID_STATE;
    }
    s_ev_lock = xSemaphoreCreateMutex();
    if (s_ev_lock == NULL ||
        xTaskCreate(usb_api_event_task, "usb_api_evt", 4096, NULL, 3,
                    &s_ev_task) != pdPASS) {
        /* Requests still work; a subscribe answers 503. */
        s_ev_task = NULL;
        ESP_LOGE(TAG, "USB API event task not started — events unavailable");
    }

    s_started = true;
    event_log_set_line_sink(usb_api_line_sink);
    ESP_LOGI(TAG, "USB Serial API ready (%u routes)", (unsigned)api_route_count);
    return ESP_OK;
}

#else /* !CONFIG_SMARTLAMP_ENABLE_USB_API */

const char *const usb_api_transport_differences[] = { NULL };
const unsigned usb_api_transport_difference_count = 0;

esp_err_t usb_api_init(void)  { return ESP_OK; }
esp_err_t usb_api_start(void) { return ESP_OK; }

#endif
