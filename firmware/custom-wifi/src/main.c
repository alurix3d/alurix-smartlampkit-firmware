// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Custom Wi-Fi Firmware
 *
 * Full-featured standalone firmware with web server, REST API,
 * effects engine, and presets.
 *
 * This firmware expects Wi-Fi credentials to be pre-provisioned
 * in NVS by the setup portal (factory partition).
 *
 * Boot sequence (§9.4 — fast startup):
 *   1. NVS init
 *   2. Check provisioned flag → demo animation or LED restore
 *   3. Button handler init
 *   4. Status LED init
 *   5. Wi-Fi init (non-blocking, §9.4)
 *   6. Web server start (after Wi-Fi ready)
 */

#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "led_strip.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_wifi.h"
#include "effects_engine.h"
#include "lamp_gpio.h"
#include "lamp_nvs.h"
#include "lamp_nvs_migrate.h"
#include "lamp_boot_validate.h"
#include "wifi_manager.h"
#if CONFIG_SMARTLAMP_TEST_API
#include "test_api_seed.h"
#endif
#include "web_server.h"
#include "api_core.h"
#include "api_handlers.h"
#include "usb_api.h"
#include "preset_manager.h"
#include "button_handler.h"
#include "status_led.h"
#include "demo_animation.h"
#include "thermal_manager.h"
#include "notification_manager.h"
#include "event_log.h"
#include "lamp_reset_reason.h"
#include "lamp_boot_count.h"
#include "lamp_heap_monitor.h"
#include "syslog_client.h"
#include "fw_update_check.h"

/* Boot timestamps for startup validation testing (BUG-75) */
uint32_t g_boot_led_ts = 0;
uint32_t g_boot_wifi_ts = 0;
uint32_t g_boot_wifi_ready_ts = 0;

#include "version.h"

/* Firmware version — injected at build time by firmware/scripts/set_version.py
 * from `git describe --tags`. Falls back to "unknown" if git is unavailable. */
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "unknown"
#endif

/* ---------- Pin and LED configuration (from shared/lamp_gpio.h) ---------- */
#define NUM_LEDS        LAMP_NUM_LEDS
#define LED_GPIO_PIN    LAMP_GPIO_LED_DATA

static const char *TAG = "smart-lamp";

/* -------------------------------------------------------------------------
 * LED Strip Initialisation
 *
 * Creates and returns the LED strip handle.  The handle is then passed
 * to the effects engine — main.c never writes to the strip directly.
 * ------------------------------------------------------------------------- */

static led_strip_handle_t led_strip_create(void)
{
    led_strip_config_t strip_config = {
        .strip_gpio_num   = LED_GPIO_PIN,
        .max_leds         = NUM_LEDS,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRBW,
        .led_model        = LED_MODEL_SK6812,
        .flags = {
            .invert_out = false,
        },
    };

    led_strip_spi_config_t spi_config = {
        .spi_bus = SPI2_HOST,
        .flags = {
            .with_dma = true,
        }
    };

    led_strip_handle_t strip = NULL;
    ESP_ERROR_CHECK(led_strip_new_spi_device(&strip_config, &spi_config, &strip));
    led_strip_clear(strip);

    ESP_LOGI(TAG, "LED strip created — %d × SK6812 RGBW on GPIO %d",
             NUM_LEDS, LED_GPIO_PIN);
    g_boot_led_ts = (uint32_t)(esp_timer_get_time() / 1000ULL);
    return strip;
}

/* -------------------------------------------------------------------------
 * Check if the device has been provisioned (§9.5)
 * ------------------------------------------------------------------------- */

/* REQ §9.1 power-on policy. NVS_KEY_BOOT_POWER holds the lamp_boot_power_t
 * value itself — the one encoding every firmware reads and writes (BUG-246,
 * NVS schema v3; lamp_nvs_migrate() has already converted a pre-v3 byte by
 * the time this runs). RESTORE when unset, unreadable or out of range.
 * Read before the effects engine exists (BUG-245). Read-only: the BUG-294
 * normalise-and-write-back is gone, because no other firmware writes a
 * different encoding under this key any more. */
static lamp_boot_power_t read_power_on_mode(void)
{
    uint8_t raw = (uint8_t)LAMP_BOOT_POWER_RESTORE;
    nvs_handle_t cfg;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &cfg) == ESP_OK) {
        nvs_get_u8(cfg, NVS_KEY_BOOT_POWER, &raw);
        nvs_close(cfg);
    }
    return lamp_boot_power_from_canonical(raw);
}

static bool is_provisioned(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }

    uint8_t provisioned = 0;
    nvs_get_u8(handle, NVS_KEY_PROVISIONED, &provisioned);
    nvs_close(handle);

    return (provisioned == 1);
}

/* -------------------------------------------------------------------------
 * Network init task — connects Wi-Fi and starts web server asynchronously
 * (§9.4 — non-blocking radio init so LEDs come on instantly)
 * ------------------------------------------------------------------------- */

static void network_init_task(void *pvParameters)
{
    status_led_set_pattern(STATUS_LED_SLOW_BLINK);

    ESP_LOGI(TAG, "Starting Wi-Fi...");
    g_boot_wifi_ts = (uint32_t)(esp_timer_get_time() / 1000ULL);
    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(web_server_start());
    
    /* Syslog requires IP to bind UDP socket */
    syslog_client_init();

    /* If connected as STA, turn LED off; if AP mode, show fast blink.
     * Steady state is dark (§8): no heartbeat pattern once connected. */
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) == ESP_OK) {
        if (mode == WIFI_MODE_STA) {
            status_led_set_pattern(STATUS_LED_OFF);
        } else {
            status_led_set_pattern(STATUS_LED_FAST_BLINK);
        }
    }

    ESP_LOGI(TAG, "Network stack ready");
    g_boot_wifi_ready_ts = (uint32_t)(esp_timer_get_time() / 1000ULL);
    vTaskDelete(NULL);
}

/* -------------------------------------------------------------------------
 * First-connect animation callback
 * Invoked by wifi_manager on the first successful IP acquisition after
 * provisioning. Plays the celebration wipe.
 *
 * BUG-164: the render task is stopped and restarted by wifi_manager AROUND
 * this callback (see the IP_EVENT_STA_GOT_IP handler) — doing it again here
 * was redundant. Both calls were harmless because effects_engine_stop()/
 * start() return ESP_ERR_INVALID_STATE rather than misbehaving, but the
 * duplication read as if this callback owned the lifecycle. It does not:
 * the caller does, and this function must be called with the render task
 * already stopped.
 * ------------------------------------------------------------------------- */

static void on_first_wifi_connect(void *strip, uint16_t num_leds)
{
    demo_animation_first_connect_wipe((led_strip_handle_t)strip, num_leds);
}

#if CONFIG_SMARTLAMP_TEST_CRASH_AT_BOOT
/* BUG-254 fault-injection hook (test-API builds only, and only when the
 * fixture-image build helper sets the flag): abort() well inside the 30 s
 * boot validation window so the on-hardware rollback matrix can install a
 * genuinely crashing image and prove Tier 1 reverts it
 * (ota-architecture.md §5). Never compiled into production —
 * check_shipped_config.py rejects both this flag and its TEST_API parent. */
#define TEST_CRASH_DELAY_MS 5000

static void test_crash_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(TEST_CRASH_DELAY_MS));
    ESP_LOGE("test-crash", "SMARTLAMP_TEST_CRASH_AT_BOOT: deliberate abort "
             "inside the boot-validation window (BUG-254)");
    abort();
}
#endif

/* -------------------------------------------------------------------------
 * Main
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    /* ---- Phase 1: NVS (required for everything) ---- */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* ---- Event logging (before any event_log_write calls) --------------
     * BUG-193: event_log_init() does NOT mount LittleFS — it never did after
     * BUG-10 swapped the shared implementation to a RAM ring, though the
     * comment here claimed it for over a year. It sets up the RAM ring and
     * the serial listener; that is all that is available this early.
     *
     * File-backed persistence is armed later by event_log_attach_storage(),
     * once preset_manager_init() has mounted the partition. Entries written
     * between here and there — including the boot event below — are flushed
     * into the file at that point, so nothing is lost to the ordering. */
    /* BUG-157: the USB Serial/JTAG driver has to be installed BEFORE the
     * listener task exists — it swaps the console's non-blocking polling
     * reads for driver-backed blocking ones, and the task must be created on
     * the far side of that swap. No-op when the USB API is compiled out. */
    usb_api_init();

    event_log_init();

    /* NVS schema migration (BUG-141, ota-architecture §7, SH-18): run before
     * anything else reads NVS, and after event_log_init() so schema upgrade
     * events are captured in the RAM ring buffer. A crash here is a crashing
     * new image — Tier 1 rolls back, and the additive rule (D10.2) means the
     * old firmware runs fine against whatever partial state was left. */
    ESP_ERROR_CHECK(lamp_nvs_migrate());

#if CONFIG_SMARTLAMP_TEST_API
    /* BUG-301: the HIL build provisions itself from the debug credentials —
     * here, before is_provisioned() below picks the boot branch, so even the
     * first boot after an NVS erase is a provisioned boot. See
     * test_api_seed.h for why a board with credentials but no flag is
     * marked too. */
    test_api_seed_provisioning(CONFIG_SMARTLAMP_DEBUG_WIFI_SSID,
                               CONFIG_SMARTLAMP_DEBUG_WIFI_PASS);
#endif

    /* Why did we just reboot? (BUG-248) Recorded BEFORE boot validation,
     * which can itself reset the device on its third un-validated boot — this
     * boot's reason has to land first or it is lost. */
    lamp_reset_reason_report();

    /* BUG-26: if the panic that reason describes left a core dump, say so
     * right under it — "Core dump stored (N bytes)" — and cache the answer
     * /api/info reports. */
    api_coredump_boot_check();

    /* BUG-27: one shared boot counter for every firmware; BUG-28: the
     * low-heap watchdog. Both land in the event log, nowhere else. */
    uint32_t boot_count = lamp_boot_count_increment();
    lamp_heap_monitor_start();

    /* ---- Boot validation (BUG-140, ota-architecture §5) ----
     * 3-strike counter first (before Wi-Fi/effects — counts only when the
     * running image is PENDING_VERIFY; on the third un-validated boot it
     * erases otadata and restarts into the setup portal, NVS preserved),
     * then start the 30 s crash-free validation task (Tier 1). */
    lamp_boot_validate_early();
    lamp_boot_validate_start();

#if CONFIG_SMARTLAMP_TEST_CRASH_AT_BOOT
    /* BUG-254: crash-image variant — see test_crash_task above. Started
     * right after the validation machinery so the crash always lands
     * inside the window, whatever the rest of boot does. */
    xTaskCreate(test_crash_task, "test_crash", 2048, NULL, 5, NULL);
#endif

    /* ---- Phase 2: LEDs ON as fast as possible (§9.4) ---- */
    led_strip_handle_t strip = led_strip_create();

    bool provisioned = is_provisioned();
    /* FIRMWARE_VERSION already carries its "v" (BUG-342). */
    event_log_write("boot", "Custom Wi-Fi Boot #%lu (%s), provisioned=%s",
                    (unsigned long)boot_count,
                    FIRMWARE_VERSION, provisioned ? "yes" : "no");

    if (provisioned) {
        /* Power-on behavior (REQ §9.1): read it BEFORE the engine exists.
         *   NVS_KEY_BOOT_POWER (lamp_boot_power_t): 0 = restore last state
         *   (default), 1 = always start off, 2 = always start on, 3 = toggle
         *   (only zigbee can set it; honoured here all the same).
         * BUG-245: this used to be applied after effects_engine_start(); the
         * priority-5 render task had already pushed the restored (lit) frame
         * by then, so "Always Off" flashed the lamp on every boot. The engine
         * now applies the policy inside effects_engine_init(), before any
         * frame can be rendered. */
        lamp_boot_power_t boot_power = read_power_on_mode();

        /* Normal boot: init effects engine (restores NVS state, then applies
         * the power-on policy — the first frame is already the right one) */
        effects_engine_config_t fx_config = {
            .led_strip  = strip,
            .num_leds   = NUM_LEDS,
            .boot_power = boot_power,
        };
        ESP_ERROR_CHECK(effects_engine_init(&fx_config));
        ESP_ERROR_CHECK(preset_manager_init());
        /* BUG-193: littlefs is mounted now — persist the log (REQ §13.3).
         * Never fatal: a failure leaves the RAM ring serving both
         * DUMP_LOG and /api/log. */
        event_log_attach_storage();
        ESP_ERROR_CHECK(effects_engine_start());

        /* Light is in its power-on state ✓ */
    } else {
#if CONFIG_SMARTLAMP_TEST_API
        ESP_LOGI(TAG, "Device not provisioned (TEST API active) — starting effects engine instead of demo animation");
        /* BUG-301: honour the power-on policy here too. The TEST-API seed
         * (test_api_seed.h) marks the device provisioned before the branch
         * is chosen, so this is reached only by a test-API build compiled
         * with no debug SSID — but a policy set through the API must still
         * be applied. */
        effects_engine_config_t fx_config = {
            .led_strip  = strip,
            .num_leds   = NUM_LEDS,
            .boot_power = read_power_on_mode(),
        };
        ESP_ERROR_CHECK(effects_engine_init(&fx_config));
        ESP_ERROR_CHECK(preset_manager_init());
        /* BUG-193: littlefs is mounted now — persist the log (REQ §13.3).
         * Never fatal: a failure leaves the RAM ring serving both
         * DUMP_LOG and /api/log. */
        event_log_attach_storage();
        ESP_ERROR_CHECK(effects_engine_start());
#else
        /* First boot / factory reset: play demo animation (§9.5) */
        ESP_LOGI(TAG, "Device not provisioned — starting demo animation");
        demo_animation_start(strip, NUM_LEDS);

        /* Still init effects engine + presets so API works during setup */
        effects_engine_config_t fx_config = {
            .led_strip = strip,
            .num_leds  = NUM_LEDS,
        };
        ESP_ERROR_CHECK(effects_engine_init(&fx_config));
        ESP_ERROR_CHECK(preset_manager_init());
        /* BUG-193: littlefs is mounted now — persist the log (REQ §13.3).
         * Never fatal: a failure leaves the RAM ring serving both
         * DUMP_LOG and /api/log. */
        event_log_attach_storage();
        /* Don't start effects engine render task — demo owns the strip */
#endif
    }

    /* Notification overlay manager — init unconditionally so the API
     * works in both provisioned and unprovisioned/debug boot paths. */
    if (notification_manager_init() != ESP_OK) {
        ESP_LOGW(TAG, "Notification manager failed to start");
    }

    /* Thermal manager — init unconditionally so the API / protection
     * works in both provisioned and unprovisioned/debug boot paths. */
    if (thermal_manager_init(false) != ESP_OK) {
        ESP_LOGW(TAG, "Thermal manager failed to start — continuing without thermal protection");
    }

    /* OTA update client (BUG-11): load the persisted check stamp /
     * dismissed version and restore the clock lower-bound. Checks only
     * ever run from the web UI's API calls — nothing here touches the
     * network. Must run after lamp_nvs_migrate() (schema v2 keys). */
    if (fw_update_init() != ESP_OK) {
        ESP_LOGW(TAG, "Update client failed to init — updates unavailable this boot");
    }

    /* ---- Phase 3: Input & indicators ---- */
    ESP_ERROR_CHECK(status_led_init());
    ESP_ERROR_CHECK(button_handler_start());

    /* ---- API core + USB transport (BUG-157) ----
     * Deliberately ahead of the network phase: the underriser use case is a
     * lamp on a USB cable with no Wi-Fi at all, so the serial API must not
     * wait on a radio it may never get. HTTP registers the same table later,
     * from web_server_start(). */
    ESP_ERROR_CHECK(api_core_init());
    usb_api_start();

    /* ---- Phase 4: Network (async — does not block LEDs) ---- */
    /* Register the first-connect callback BEFORE kicking off the network
     * task so that the wifi_manager event handler can fire it correctly. */
    wifi_manager_set_on_first_connect(on_first_wifi_connect,
                                      (void *)strip, NUM_LEDS);
    xTaskCreate(network_init_task, "net_init", 4096, NULL, 3, NULL);

    /* ---- Boot banner (non-blocking — just for serial log) ---- */
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  Alurix Smart Lamp Kit — Custom Wi-Fi");
    ESP_LOGI(TAG, "  Firmware version : %s", FIRMWARE_VERSION);
    ESP_LOGI(TAG, "  LEDs: %d, Effects: %d",
             NUM_LEDS, EFFECT_COUNT);
    ESP_LOGI(TAG, "  Provisioned: %s", provisioned ? "yes" : "no (demo mode)");
    ESP_LOGI(TAG, "========================================");

    /* app_main returns — FreeRTOS scheduler keeps tasks running */
}
