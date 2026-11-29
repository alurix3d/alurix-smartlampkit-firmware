// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared GPIO Pin Definitions
 *
 * GPIO assignments for the custom ESP32-C6 PCB.
 * These are sourced from Kconfig when available, with fallback
 * defaults for IDE indexers and non-Kconfig builds.
 *
 * All firmwares MUST use these definitions rather than hardcoded
 * pin numbers to ensure consistency across the multi-firmware
 * architecture.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* ---- LED Data Pin ---- */
#ifdef CONFIG_SMARTLAMP_LED_GPIO
#define LAMP_GPIO_LED_DATA   CONFIG_SMARTLAMP_LED_GPIO
#else
#define LAMP_GPIO_LED_DATA   19   /* Custom PCB default */
#endif

/* ---- Number of LEDs ---- */
#ifdef CONFIG_SMARTLAMP_NUM_LEDS
#define LAMP_NUM_LEDS        CONFIG_SMARTLAMP_NUM_LEDS
#else
#define LAMP_NUM_LEDS        11   /* Custom PCB default */
#endif

/* ---- User Button ---- */
#ifdef CONFIG_SMARTLAMP_BUTTON_GPIO
#define LAMP_GPIO_BUTTON     CONFIG_SMARTLAMP_BUTTON_GPIO
#else
#define LAMP_GPIO_BUTTON     1    /* Custom PCB default */
#endif

/* ---- Status LED (Blue) ---- */
#define LAMP_GPIO_STATUS_LED 18

/* ---- NTC Thermistor ADC (GPIO3 = ADC1_CH3, routed to /NTC_OUT net) ---- */
#define LAMP_GPIO_NTC_ADC    3

/* ---- I2C expansion port (Rev B J3, JST SH — STEMMA QT / Qwiic) ---- */
#define LAMP_GPIO_I2C_SDA    6
#define LAMP_GPIO_I2C_SCL    7

#ifdef __cplusplus
}
#endif
