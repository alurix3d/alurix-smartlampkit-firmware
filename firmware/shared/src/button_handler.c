// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Button Handler
 *
 * Polling-based button handler.
 * Runs in a dedicated FreeRTOS task at 10ms polling interval.
 *
 * Gestures:
 *   Short press (< 500ms): Toggle on/off
 *   10s hold:              Factory reset (erase NVS + otadata, reboot to setup portal)
 */

#include "button_handler.h"
#include "effects_engine.h"
#include "lamp_reset.h"
#include "event_log.h"
#include "lamp_gpio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "button";

#define POLL_MS             10
#define DEBOUNCE_MS         50
#define FACTORY_RESET_MS    10000

static bool s_was_pressed = false;
static uint32_t s_press_start_tick = 0;
static bool s_factory_reset_fired = false;

/* Firmware-specific behaviour (BUG-166). NULL members are skipped, so the
 * unhooked path is byte-for-byte the behaviour custom-wifi and ESPHome have
 * always had. Borrowed from the caller; never freed. */
static const button_handler_hooks_t *s_hooks = NULL;

#if CONFIG_SMARTLAMP_TEST_API
/* BUG-166: synthetic press support. The bench has no way to push the button,
 * so the state machine is driven from the serial console instead — see
 * button_handler_sim_press() in the header for exactly what that does and
 * does not prove.
 *
 * Capped a full second below FACTORY_RESET_MS: the injector must not be able
 * to erase a board and drop it out of its Zigbee network, which would cost a
 * re-pair in the middle of a suite. */
#define SIM_PRESS_MAX_MS   (FACTORY_RESET_MS - 1000)

static volatile uint32_t s_sim_release_tick = 0;
static volatile bool     s_sim_active       = false;

void button_handler_sim_press(uint32_t hold_ms)
{
    if (hold_ms > SIM_PRESS_MAX_MS) {
        ESP_LOGW(TAG, "Simulated press %ums clamped to %ums (factory-reset guard)",
                 (unsigned)hold_ms, (unsigned)SIM_PRESS_MAX_MS);
        hold_ms = SIM_PRESS_MAX_MS;
    }
    s_sim_release_tick = xTaskGetTickCount() + pdMS_TO_TICKS(hold_ms);
    s_sim_active = true;
    ESP_LOGI(TAG, "Simulated button press: %ums", (unsigned)hold_ms);
}

static bool sim_pressed(void)
{
    if (!s_sim_active) {
        return false;
    }
    /* Signed difference so the comparison survives the tick counter wrapping. */
    if ((int32_t)(xTaskGetTickCount() - s_sim_release_tick) >= 0) {
        s_sim_active = false;
        return false;
    }
    return true;
}
#endif /* CONFIG_SMARTLAMP_TEST_API */

static void button_handler_task(void *pvParameters)
{
    /* Configure GPIO */
    gpio_config_t btn_cfg = {
        .pin_bit_mask  = (1ULL << LAMP_GPIO_BUTTON),
        .mode          = GPIO_MODE_INPUT,
        .pull_up_en    = GPIO_PULLUP_ENABLE,
        .pull_down_en  = GPIO_PULLDOWN_DISABLE,
        .intr_type     = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn_cfg);
    ESP_LOGI(TAG, "Button handler started on GPIO %d", LAMP_GPIO_BUTTON);

    /* Variables moved to file scope */

    while (1) {
        bool pressed = !gpio_get_level(LAMP_GPIO_BUTTON);  /* Active-low */
#if CONFIG_SMARTLAMP_TEST_API
        pressed = pressed || sim_pressed();
#endif
        uint32_t now = xTaskGetTickCount();

        if (pressed && !s_was_pressed) {
            /* Button just pressed — start timing */
            s_press_start_tick = now;
            s_factory_reset_fired = false;
        } else if (pressed && s_was_pressed) {
            /* Button still held — check for factory reset */
            uint32_t held_ms = (now - s_press_start_tick) * portTICK_PERIOD_MS;
            if (held_ms >= FACTORY_RESET_MS && !s_factory_reset_fired) {
                if (s_hooks && s_hooks->on_factory_reset) {
                    /* Erase FIRST, then let the firmware clear whatever it
                     * keeps outside NVS. Zigbee's esp_zb_factory_reset()
                     * triggers its own restart, so running it before the erase
                     * would cut the erase short (BUG-166: this is the order
                     * zigbee's own button_task used, preserved exactly). */
                    s_factory_reset_fired = true;
                    lamp_factory_erase_all("button", "10s hold");
                    s_hooks->on_factory_reset();
                    /* Backup restart, in case the hook did not trigger one. */
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    esp_restart();
                } else {
                    lamp_factory_reset("button", "10s hold");
                }
            }
        } else if (!pressed && s_was_pressed) {
            /* Button just released */
            uint32_t held_ms = (now - s_press_start_tick) * portTICK_PERIOD_MS;
            if (!s_factory_reset_fired && held_ms >= DEBOUNCE_MS) {
                /* Short press — toggle on/off immediately */
                effects_state_t st;
                effects_engine_get_state(&st);
                st.on = !st.on;
                effects_engine_set_on(st.on);
                ESP_LOGI(TAG, "Button press — LEDs %s", st.on ? "ON" : "OFF");
                event_log_write("button", "Toggle: light %s", st.on ? "ON" : "OFF");
                if (s_hooks && s_hooks->on_toggle) {
                    s_hooks->on_toggle(st.on);
                }
            }
        }

        s_was_pressed = pressed;
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t button_handler_start(void)
{
    return button_handler_start_with_hooks(NULL);
}

esp_err_t button_handler_start_with_hooks(const button_handler_hooks_t *hooks)
{
    s_hooks = hooks;
    BaseType_t ret = xTaskCreate(button_handler_task, "button", 3072, NULL, 5, NULL);
    return (ret == pdPASS) ? ESP_OK : ESP_FAIL;
}
