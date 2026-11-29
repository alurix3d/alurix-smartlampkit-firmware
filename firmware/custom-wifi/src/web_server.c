// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Web Server
 *
 * Dual-mode HTTP server:
 *   - Unprovisioned (AP mode):  Serves setup wizard + captive portal redirect
 *   - Provisioned (STA mode):   Serves control UI + REST API
 *
 * The root "/" handler checks the current Wi-Fi mode and serves
 * the appropriate page. API routes are always available.
 */

#include "web_server.h"
#include "wifi_manager.h"
#include "api_core.h"
#include "api_http.h"
#include "event_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "cJSON.h"
#include "html/setup_html.h"
#include "html/control_html.h"
#include <stdio.h>
#include <string.h>
#include "lamp_wifi.h"

static const char *TAG = "web_server";
static httpd_handle_t s_server = NULL;

/* ==========================================================
 * Route Handlers — Mode-Aware Root Page
 * ========================================================== */

#define HTML_CHUNK_SIZE 4096

/**
 * Stream a flash-mapped .rodata HTML blob through a heap bounce buffer (CW-03).
 *
 * ESP32-C6 (RISC-V) does not support unaligned word loads from flash MMU
 * (.rodata): lwIP's pbuf_take and IRAM memcpy use word-aligned `lw` and fault
 * with MCAUSE=5 if the source address is not 4-byte aligned. Copying byte-wise
 * into a 4 KB heap buffer guarantees both safe flash reads and a SRAM source
 * pointer for httpd/lwIP without requiring a 76 KB contiguous heap allocation.
 */
static esp_err_t send_flash_html(httpd_req_t *req, const uint8_t *flash_buf, size_t len)
{
    char *chunk = malloc(HTML_CHUNK_SIZE);
    if (!chunk) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    /* embed_html.py stores every page gzipped; the browser inflates it. Set only
     * once the page will be sent: the error above is plain text. */
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");

    size_t offset = 0;
    while (offset < len) {
        size_t n = len - offset;
        if (n > HTML_CHUNK_SIZE) {
            n = HTML_CHUNK_SIZE;
        }
        const volatile uint8_t *src = flash_buf + offset;
        for (size_t i = 0; i < n; i++) {
            chunk[i] = (char)src[i];
        }
        esp_err_t err = httpd_resp_send_chunk(req, chunk, n);
        if (err != ESP_OK) {
            free(chunk);
            return err;
        }
        offset += n;
    }

    free(chunk);
    return httpd_resp_send_chunk(req, NULL, 0);
}

/**
 * Serves the appropriate page based on provisioning state (CW-04):
 *   - Provisioned (STA)     → Control UI (lamp is on home network)
 *   - Unprovisioned (APSTA) → Setup wizard (captive portal)
 */
static esp_err_t root_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");

    if (wifi_manager_is_provisioned()) {
        /* Provisioned — serve the control UI */
        return send_flash_html(req, control_html, control_html_len);
    } else {
        /* Unprovisioned AP mode — serve setup wizard */
        return send_flash_html(req, setup_html, setup_html_len);
    }
}

/**
 * Dedicated route for setup page (always accessible at /setup)
 */
static esp_err_t setup_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    return send_flash_html(req, setup_html, setup_html_len);
}

/**
 * 404 Handler acting as Captive Portal Redirect.
 * Serves setup wizard when unprovisioned, control UI when provisioned (CW-04).
 */
static esp_err_t captive_portal_redirect(httpd_req_t *req, httpd_err_code_t err) {
    if (err == HTTPD_404_NOT_FOUND) {
        httpd_resp_set_status(req, "200 OK");
        httpd_resp_set_type(req, "text/html");

        if (!wifi_manager_is_provisioned()) {
            /* Unprovisioned AP mode: serve setup page directly on any URL.
             * Many OSes (especially iOS) check for captive portals by
             * hitting specific URLs like /hotspot-detect.html.
             * Returning 200 with HTML (not the word "Success") triggers
             * the captive portal UI. */
            return send_flash_html(req, setup_html, setup_html_len);
        } else {
            /* Provisioned STA mode: serve control UI for any unknown path */
            return send_flash_html(req, control_html, control_html_len);
        }
    }
    return ESP_FAIL;
}

/* ==========================================================
 * Core Functions — Setup Mode Wi-Fi APIs
 *
 * Transport-neutral (api_route_match.h); registered through api_routes[]
 * alongside every other endpoint.
 * ========================================================== */

/* GET /api/wifi/scan */
int api_core_get_wifi_scan(const char *path, const cJSON *body, api_out_t *out) {
    (void)path;
    (void)body;

    wifi_scanned_network_t networks[MAX_SCANNED_APS];
    uint16_t out_count = 0;

    esp_err_t err = wifi_manager_scan(networks, MAX_SCANNED_APS, &out_count);
    if (err != ESP_OK) {
        out->err = "Scan failed";
        return 500;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *nets = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "networks", nets);

    for (int i = 0; i < out_count; i++) {
        cJSON *net = cJSON_CreateObject();
        cJSON_AddStringToObject(net, "ssid", networks[i].ssid);
        cJSON_AddNumberToObject(net, "rssi", networks[i].rssi);
        cJSON_AddItemToArray(nets, net);
    }

    out->json = root;
    return 200;
}

/* Credentials survive past the response because the save-and-reboot runs from
 * out->after_send, once the client has its 200. Only one request is in flight
 * at a time — api_core_invoke() serialises the core, and this one reboots. */
static char s_pending_ssid[33];
static char s_pending_pass[65];

static void save_wifi_and_reboot(void) {
    /* This triggers an esp_restart. */
    wifi_manager_save_and_reboot(s_pending_ssid, s_pending_pass);
}

/* POST /api/wifi/connect */
int api_core_post_wifi_connect(const char *path, const cJSON *body, api_out_t *out) {
    (void)path;

    /* Both items may be absent or non-string — validate before dereferencing
     * (a bare {} must 400, not crash the device). Password is optional for
     * open networks. */
    cJSON *ssid_item = cJSON_GetObjectItem((cJSON *)body, "ssid");
    cJSON *pass_item = cJSON_GetObjectItem((cJSON *)body, "password");

    if (!cJSON_IsString(ssid_item) || strlen(ssid_item->valuestring) == 0) {
        out->err = "Missing SSID";
        return 400;
    }
    /* BUG-455: the buffers below and the driver would cut it short. Same
     * check and message as the setup portal, and as there it runs before
     * the quote check (CW-96 relies on that order). */
    const char *too_long = lamp_wifi_cred_too_long(ssid_item->valuestring,
            cJSON_IsString(pass_item) ? pass_item->valuestring : NULL);
    if (too_long) {
        out->err = too_long;
        return 400;
    }
    /* BUG-191: a quoted credential would be saved verbatim and the STA would
     * scan for it forever after the reboot below. Refuse it here, before
     * anything is stored. */
    if (lamp_wifi_cred_quoted(ssid_item->valuestring)) {
        out->err = "SSID is wrapped in quotes - remove them";
        return 400;
    }
    if (cJSON_IsString(pass_item) && lamp_wifi_cred_quoted(pass_item->valuestring)) {
        out->err = "Password is wrapped in quotes - remove them";
        return 400;
    }

    memset(s_pending_ssid, 0, sizeof(s_pending_ssid));
    memset(s_pending_pass, 0, sizeof(s_pending_pass));
    strncpy(s_pending_ssid, ssid_item->valuestring, sizeof(s_pending_ssid) - 1);
    if (cJSON_IsString(pass_item)) {
        strncpy(s_pending_pass, pass_item->valuestring, sizeof(s_pending_pass) - 1);
    }

    cJSON *ok = cJSON_CreateObject();
    cJSON_AddStringToObject(ok, "status", "ok");
    out->json = ok;
    out->after_send = save_wifi_and_reboot;
    return 200;
}

/* ==========================================================
 * Core Function — Event Log
 * ========================================================== */

/**
 * The API's one text/plain route.
 *
 * BUG-193/BUG-87: this used to fopen("/littlefs/events.log") directly, and
 * after BUG-10 nothing had written that file for fifteen months — so it
 * answered "No active log found." forever while the RAM ring behind DUMP_LOG
 * was full of events. It now goes through the shared module, which knows which
 * sink actually holds data:
 *
 *   persistence armed  -> the persisted history (backup then active), which
 *                         already includes this boot
 *   otherwise          -> the in-RAM ring, this boot only
 *
 * The fallback is the point. A filesystem that is unmounted or corrupt is
 * exactly when someone is reading this endpoint, and returning the current
 * boot beats returning nothing (the failure shape in BUG-281).
 */
static void log_text_stream(api_text_write_fn write, void *ctx) {
    if (event_log_storage_active()) {
        static const char hdr[] = "=== PERSISTENT LOG (all boots) ===\n";
        write(ctx, hdr, sizeof(hdr) - 1);
        event_log_read_persisted(write, ctx);
    } else {
        static const char hdr[] =
            "=== EVENT LOG (this boot only — no persistent storage) ===\n";
        write(ctx, hdr, sizeof(hdr) - 1);
        event_log_read_ram(write, ctx);
    }
}

/* GET /api/log */
int api_core_get_log(const char *path, const cJSON *body, api_out_t *out) {
    (void)path;
    (void)body;
    out->text_stream = log_text_stream;
    return 200;
}

/* ==========================================================
 * Server Start
 * ========================================================== */

esp_err_t web_server_start(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.uri_match_fn = httpd_uri_match_wildcard;
    /* 23 routes before the update API, 27 after (BUG-11/BUG-31) — headroom
     * so the next addition does not silently fail to register. */
    config.max_uri_handlers = 32;
    config.max_open_sockets = 7;
    config.lru_purge_enable = true;
    /* BUG-289: HTTPD_DEFAULT_CONFIG() gives this task 4096 bytes, and
     * GET /api/log streams the persisted log straight out of littlefs on it
     * — fopen/fread/fclose plus stream_file()'s 256-byte buffer, all on top
     * of whatever the request itself is already holding. That read cannot be
     * moved off this task the way the WRITE path was (the bytes have to reach
     * this response), so it gets the headroom instead. */
    config.stack_size = 8192;

    ESP_LOGI(TAG, "Starting HTTP server on port: %d", config.server_port);

    if (httpd_start(&s_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "Error starting HTTP server!");
        return ESP_FAIL;
    }

    /* Every API route — lamp control, Wi-Fi setup, the event log and the
     * update client — comes from the one table in api_core.c, so HTTP and USB
     * serve exactly the same set (BUG-157). */
    api_core_init();
    api_http_register(s_server);

    /* Root page (mode-aware: serves control or setup) */
    httpd_uri_t root_uri = {
        .uri       = "/",
        .method    = HTTP_GET,
        .handler   = root_get_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(s_server, &root_uri);

    /* Setup page always accessible at /setup */
    httpd_uri_t setup_uri = {
        .uri       = "/setup",
        .method    = HTTP_GET,
        .handler   = setup_get_handler,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(s_server, &setup_uri);

    /* Captive portal fallback (404 → serve appropriate page) */
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, captive_portal_redirect);
    
    ESP_LOGI(TAG, "Web server started — setup + control + API routes");
    return ESP_OK;
}

httpd_handle_t web_server_get_handle(void) {
    return s_server;
}
