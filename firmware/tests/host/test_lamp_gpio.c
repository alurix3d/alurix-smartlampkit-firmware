// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared GPIO Pin Definitions Host Tests (BUG-387)
 *
 * Verifies the board pin constants in firmware/shared/include/lamp_gpio.h,
 * including the Rev B J3 JST SH I2C expansion port pins (GPIO 6 SDA, GPIO 7
 * SCL), and asserts that no two board functions collide on the same GPIO.
 */

#include "unity.h"
#include "lamp_gpio.h"

void setUp(void) {}
void tearDown(void) {}

static void test_rev_b_i2c_expansion_pins_defined(void)
{
    /* BUG-387: Rev B J3 (SM04B-SRSS-TB) routes SDA -> GPIO 6, SCL -> GPIO 7. */
    TEST_ASSERT_EQUAL_INT(6, LAMP_GPIO_I2C_SDA);
    TEST_ASSERT_EQUAL_INT(7, LAMP_GPIO_I2C_SCL);
}

static void test_all_board_gpios_are_distinct(void)
{
    const int pins[] = {
        LAMP_GPIO_LED_DATA,
        LAMP_GPIO_BUTTON,
        LAMP_GPIO_STATUS_LED,
        LAMP_GPIO_NTC_ADC,
        LAMP_GPIO_I2C_SDA,
        LAMP_GPIO_I2C_SCL,
    };
    const size_t n = sizeof(pins) / sizeof(pins[0]);

    for (size_t i = 0; i < n; i++) {
        /* ESP32-C6-MINI-1-N4 exposes GPIO 0..23 (plus strapping/flash pins). */
        TEST_ASSERT_GREATER_OR_EQUAL_INT(0, pins[i]);
        TEST_ASSERT_LESS_OR_EQUAL_INT(23, pins[i]);
        for (size_t j = i + 1; j < n; j++) {
            TEST_ASSERT_NOT_EQUAL_MESSAGE(
                pins[i], pins[j],
                "two LAMP_GPIO_* constants share the same GPIO number");
        }
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_rev_b_i2c_expansion_pins_defined);
    RUN_TEST(test_all_board_gpios_are_distinct);
    return UNITY_END();
}
