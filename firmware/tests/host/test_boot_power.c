// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot Power Policy Tests (BUG-245)
 *
 * REQ §9.1: the configured power-on behavior (Always Off / Always On /
 * Restore Last State) governs the lamp after every restart — and "Always
 * Off" means the FIRST frame after boot is dark, not "dark shortly after".
 *
 * These tests pin the pure decision (lamp_boot_power_resolve) and the two
 * persisted encodings that feed it. The ordering half of the fix — that the
 * effects engine applies the decision inside effects_engine_init(), before
 * the render task exists — is covered on hardware by the serial-log
 * regression cases in firmware/tests/device/test_power_on_behavior.py.
 */

#include "unity.h"
#include "lamp_boot_power.h"
#include "effects_engine.h"
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* ---- The truth table -------------------------------------------------- */

void test_always_off_is_dark_regardless_of_saved_state(void)
{
    /* BUG-245: the originally reported case — saved ON, mode Always Off. */
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(LAMP_BOOT_POWER_OFF, true));
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(LAMP_BOOT_POWER_OFF, false));
}

void test_always_on_is_lit_regardless_of_saved_state(void)
{
    TEST_ASSERT_TRUE(lamp_boot_power_resolve(LAMP_BOOT_POWER_ON, true));
    TEST_ASSERT_TRUE(lamp_boot_power_resolve(LAMP_BOOT_POWER_ON, false));
}

void test_restore_follows_saved_state(void)
{
    TEST_ASSERT_TRUE(lamp_boot_power_resolve(LAMP_BOOT_POWER_RESTORE, true));
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(LAMP_BOOT_POWER_RESTORE, false));
}

void test_toggle_flips_saved_state(void)
{
    /* Zigbee StartUpOnOff 0x02 (ZB-23) */
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(LAMP_BOOT_POWER_TOGGLE, true));
    TEST_ASSERT_TRUE(lamp_boot_power_resolve(LAMP_BOOT_POWER_TOGGLE, false));
}

void test_unknown_mode_behaves_as_restore(void)
{
    lamp_boot_power_t bogus = (lamp_boot_power_t)99;
    TEST_ASSERT_TRUE(lamp_boot_power_resolve(bogus, true));
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(bogus, false));
}

/* ---- Zero-init contract ----------------------------------------------- */

void test_zero_initialised_config_means_restore(void)
{
    /* Callers that do not set effects_engine_config_t.boot_power (bench
     * tools, older call sites) must keep the pre-BUG-245 behaviour, which
     * was "restore last state". That only holds if RESTORE is enum value 0. */
    TEST_ASSERT_EQUAL_INT(0, LAMP_BOOT_POWER_RESTORE);

    effects_engine_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, cfg.boot_power);
    TEST_ASSERT_TRUE(lamp_boot_power_resolve(cfg.boot_power, true));
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(cfg.boot_power, false));
}

/* ---- custom-wifi encoding: /api/config power_on_mode 0/1/2 (also the
 * pre-v3 NVS_KEY_POWER_ON_MODE byte when custom-wifi wrote it) ---------- */

void test_nvs_mode_decoder(void)
{
    /* /api/config's contract: 0=restore, 1=always off, 2=always on. Note
     * this is NOT the ZCL encoding — value 1 is OFF here and ON in ZCL,
     * which is what BUG-246 was: both once shared one NVS key. */
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_nvs_mode(0));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_OFF,     lamp_boot_power_from_nvs_mode(1));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_ON,      lamp_boot_power_from_nvs_mode(2));
}

void test_nvs_mode_decoder_out_of_range_is_restore(void)
{
    /* An unset key reads back as whatever the caller pre-initialised (0),
     * and a corrupt byte must never surprise the user with "always on". */
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_nvs_mode(3));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_nvs_mode(0xFF));
}

/* ---- zigbee encoding: ZCL StartUpOnOff ------------------------------- */

void test_zcl_startup_decoder(void)
{
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_OFF,     lamp_boot_power_from_zcl_startup(0x00));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_ON,      lamp_boot_power_from_zcl_startup(0x01));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_TOGGLE,  lamp_boot_power_from_zcl_startup(0x02));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_zcl_startup(0xFF));
}

void test_zcl_startup_decoder_reserved_is_restore(void)
{
    /* ZCL reserves 0x03–0xFE; treat them like the spec's default (0xFF). */
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_zcl_startup(0x03));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_zcl_startup(0x80));
}

/* ---- End-to-end: the customer scenario through each firmware's decoder */

void test_customer_scenario_custom_wifi(void)
{
    /* Red 50%, ON, then Power-On Behavior = Always Off (UI posts
     * power_on_mode=1), power cycle: first frame must be dark. */
    lamp_boot_power_t mode = lamp_boot_power_from_nvs_mode(1);
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(mode, /*restored_on=*/true));
}

void test_customer_scenario_zigbee(void)
{
    /* Same, via ZHA writing StartUpOnOff = 0x00. */
    lamp_boot_power_t mode = lamp_boot_power_from_zcl_startup(0x00);
    TEST_ASSERT_FALSE(lamp_boot_power_resolve(mode, /*restored_on=*/true));
}

/* ---- BUG-294: the API must report custom-wifi's contract, not the byte -- */

void test_nvs_mode_encoder_is_the_decoder_inverse(void)
{
    for (uint8_t v = 0; v <= 2; v++) {
        TEST_ASSERT_EQUAL_UINT8(v, lamp_boot_power_to_nvs_mode(
                                       lamp_boot_power_from_nvs_mode(v)));
    }
    /* TOGGLE has no custom-wifi spelling: it degrades to restore (0). */
    TEST_ASSERT_EQUAL_UINT8(0, lamp_boot_power_to_nvs_mode(LAMP_BOOT_POWER_TOGGLE));
}

void test_normalise_is_identity_inside_the_contract(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, lamp_boot_power_normalise_nvs_mode(0));
    TEST_ASSERT_EQUAL_UINT8(1, lamp_boot_power_normalise_nvs_mode(1));
    TEST_ASSERT_EQUAL_UINT8(2, lamp_boot_power_normalise_nvs_mode(2));
}

void test_normalise_folds_zigbee_restore_byte_into_contract(void)
{
    /* BUG-294 (CW13 on run 33217237623): after a Zigbee→Wi-Fi protocol
     * switch the pre-v3 key held ZCL 0xFF ("restore previous"); /api/config
     * emitted 255, outside its own documented 0/1/2. Since v3 (BUG-246) the
     * firmwares no longer share an encoding, but CW-13i still seeds a raw
     * 0xFF under NVS_KEY_BOOT_POWER and the API must still clamp it. */
    TEST_ASSERT_EQUAL_UINT8(0, lamp_boot_power_normalise_nvs_mode(0xFF));
    /* Every other foreign/corrupt byte lands on restore too — never on
     * "always on". */
    for (unsigned v = 3; v <= 0xFE; v++) {
        TEST_ASSERT_EQUAL_UINT8(0, lamp_boot_power_normalise_nvs_mode((uint8_t)v));
    }
}

/* ---- BUG-246: the canonical NVS_KEY_BOOT_POWER encoding ----------------- */

void test_canonical_decoder_is_the_enum_value(void)
{
    /* NVS_KEY_BOOT_POWER stores the lamp_boot_power_t value itself. */
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_canonical(0));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_OFF,     lamp_boot_power_from_canonical(1));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_ON,      lamp_boot_power_from_canonical(2));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_TOGGLE,  lamp_boot_power_from_canonical(3));
}

void test_canonical_decoder_out_of_range_is_restore(void)
{
    /* A corrupt or foreign byte must never surprise the user with "always
     * on" — 0xFF in particular is what a pre-v3 zigbee device left under
     * the OLD key, and must not be mistaken for anything but restore if it
     * ever reaches the new one (CW-13i seeds exactly this). */
    for (unsigned v = 4; v <= 0xFF; v++) {
        TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE,
                              lamp_boot_power_from_canonical((uint8_t)v));
    }
}

void test_canonical_round_trips_through_the_api_value_space(void)
{
    /* /api/config's 0/1/2 coincide with canonical 0/1/2, so a POSTed value
     * decoded and stored as the enum reads back as the same number. */
    for (uint8_t v = 0; v <= 2; v++) {
        lamp_boot_power_t stored = lamp_boot_power_from_nvs_mode(v);
        TEST_ASSERT_EQUAL_UINT8(v, (uint8_t)stored);
        TEST_ASSERT_EQUAL_UINT8(v, lamp_boot_power_to_nvs_mode(
                                       lamp_boot_power_from_canonical((uint8_t)stored)));
    }
    /* Toggle (only zigbee can set it) reports as restore on the API. */
    TEST_ASSERT_EQUAL_UINT8(0, lamp_boot_power_to_nvs_mode(
                                   lamp_boot_power_from_canonical(3)));
}

/* ---- BUG-246: ZCL StartUpOnOff round trip ------------------------------ */

void test_zcl_startup_encoder(void)
{
    TEST_ASSERT_EQUAL_HEX8(0x00, lamp_boot_power_to_zcl_startup(LAMP_BOOT_POWER_OFF));
    TEST_ASSERT_EQUAL_HEX8(0x01, lamp_boot_power_to_zcl_startup(LAMP_BOOT_POWER_ON));
    TEST_ASSERT_EQUAL_HEX8(0x02, lamp_boot_power_to_zcl_startup(LAMP_BOOT_POWER_TOGGLE));
    TEST_ASSERT_EQUAL_HEX8(0xFF, lamp_boot_power_to_zcl_startup(LAMP_BOOT_POWER_RESTORE));
    /* Unknown policy encodes as the ZCL default, never as a lit state. */
    TEST_ASSERT_EQUAL_HEX8(0xFF, lamp_boot_power_to_zcl_startup((lamp_boot_power_t)42));
}

void test_zcl_startup_round_trips_all_four_policies(void)
{
    /* Zigbee stores from_zcl(written byte) and seeds the cluster with
     * to_zcl(stored value): the coordinator must read back what it wrote. */
    const uint8_t zcl[] = { 0x00, 0x01, 0x02, 0xFF };
    for (size_t i = 0; i < sizeof(zcl); i++) {
        TEST_ASSERT_EQUAL_HEX8(zcl[i], lamp_boot_power_to_zcl_startup(
                                           lamp_boot_power_from_zcl_startup(zcl[i])));
    }
    const lamp_boot_power_t pol[] = { LAMP_BOOT_POWER_RESTORE, LAMP_BOOT_POWER_OFF,
                                      LAMP_BOOT_POWER_ON, LAMP_BOOT_POWER_TOGGLE };
    for (size_t i = 0; i < sizeof(pol) / sizeof(pol[0]); i++) {
        TEST_ASSERT_EQUAL_INT(pol[i], lamp_boot_power_from_zcl_startup(
                                          lamp_boot_power_to_zcl_startup(pol[i])));
    }
}

void test_zcl_and_canonical_agree_after_a_protocol_switch(void)
{
    /* The BUG-246 scenario: a policy set over Zigbee, then read by
     * custom-wifi (and vice versa), must mean the same thing. Pre-v3 this
     * was the bug — ZCL 0x01 (on) was custom-wifi's 1 (off). */
    uint8_t stored = (uint8_t)lamp_boot_power_from_zcl_startup(0x01);   /* zigbee: always on */
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_ON, lamp_boot_power_from_canonical(stored));
    TEST_ASSERT_EQUAL_UINT8(2, lamp_boot_power_to_nvs_mode(
                                   lamp_boot_power_from_canonical(stored)));  /* API: 2 = on */

    stored = (uint8_t)lamp_boot_power_from_nvs_mode(1);                   /* API: always off */
    TEST_ASSERT_EQUAL_HEX8(0x00, lamp_boot_power_to_zcl_startup(
                                     lamp_boot_power_from_canonical(stored)));  /* ZCL: off */
}

/* ---- EH-10: the ESPHome select index ------------------------------------ */

void test_esphome_select_decoder(void)
{
    /* The option order Home Assistant shows is Off, On, Restore — not the
     * canonical Restore, Off, On. Reading index 0 as canonical 0 would turn
     * "Always Off" into "Restore". */
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_OFF,     lamp_boot_power_from_esphome_select(0));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_ON,      lamp_boot_power_from_esphome_select(1));
    TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE, lamp_boot_power_from_esphome_select(2));
}

void test_esphome_select_decoder_out_of_range_is_restore(void)
{
    const int bad[] = { -1, 3, 4, 255, 1000 };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_EQUAL_INT(LAMP_BOOT_POWER_RESTORE,
                              lamp_boot_power_from_esphome_select(bad[i]));
    }
}

void test_esphome_select_encoder(void)
{
    TEST_ASSERT_EQUAL_INT(0, lamp_boot_power_to_esphome_select(LAMP_BOOT_POWER_OFF));
    TEST_ASSERT_EQUAL_INT(1, lamp_boot_power_to_esphome_select(LAMP_BOOT_POWER_ON));
    TEST_ASSERT_EQUAL_INT(2, lamp_boot_power_to_esphome_select(LAMP_BOOT_POWER_RESTORE));
    /* No ESPHome option for toggle: shown as Restore Last State. */
    TEST_ASSERT_EQUAL_INT(2, lamp_boot_power_to_esphome_select(LAMP_BOOT_POWER_TOGGLE));
    TEST_ASSERT_EQUAL_INT(2, lamp_boot_power_to_esphome_select((lamp_boot_power_t)42));
}

void test_esphome_select_round_trips_through_the_canonical_byte(void)
{
    /* What ESPHome writes (index → canonical) reads back as the same index,
     * and each index means the same policy custom-wifi's API value does. */
    const uint8_t api_for_index[] = { 1, 2, 0 };   /* off, on, restore */
    for (int i = 0; i <= 2; i++) {
        uint8_t stored = (uint8_t)lamp_boot_power_from_esphome_select(i);
        TEST_ASSERT_EQUAL_INT(i, lamp_boot_power_to_esphome_select(
                                     lamp_boot_power_from_canonical(stored)));
        TEST_ASSERT_EQUAL_UINT8(api_for_index[i], lamp_boot_power_to_nvs_mode(
                                     lamp_boot_power_from_canonical(stored)));
    }
}

void test_esphome_reads_what_the_other_firmwares_wrote(void)
{
    /* Set on custom-wifi as "always off" (API 1), or over Zigbee as
     * "always on" (ZCL 0x01): ESPHome's select must show the same choice. */
    uint8_t stored = (uint8_t)lamp_boot_power_from_nvs_mode(1);
    TEST_ASSERT_EQUAL_INT(0, lamp_boot_power_to_esphome_select(
                                 lamp_boot_power_from_canonical(stored)));
    stored = (uint8_t)lamp_boot_power_from_zcl_startup(0x01);
    TEST_ASSERT_EQUAL_INT(1, lamp_boot_power_to_esphome_select(
                                 lamp_boot_power_from_canonical(stored)));
    /* An unset key reads back as 0: restore, index 2 — never Always Off. */
    TEST_ASSERT_EQUAL_INT(2, lamp_boot_power_to_esphome_select(
                                 lamp_boot_power_from_canonical(0)));
}

void test_names_are_distinct_and_non_null(void)
{
    const char *a = lamp_boot_power_name(LAMP_BOOT_POWER_RESTORE);
    const char *b = lamp_boot_power_name(LAMP_BOOT_POWER_OFF);
    const char *c = lamp_boot_power_name(LAMP_BOOT_POWER_ON);
    const char *d = lamp_boot_power_name(LAMP_BOOT_POWER_TOGGLE);
    TEST_ASSERT_NOT_NULL(a); TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_NOT_NULL(c); TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_TRUE(strcmp(a, b) && strcmp(a, c) && strcmp(a, d) &&
                     strcmp(b, c) && strcmp(b, d) && strcmp(c, d));
    /* Unknown values fall back to a name rather than NULL/garbage */
    TEST_ASSERT_NOT_NULL(lamp_boot_power_name((lamp_boot_power_t)42));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_always_off_is_dark_regardless_of_saved_state);
    RUN_TEST(test_always_on_is_lit_regardless_of_saved_state);
    RUN_TEST(test_restore_follows_saved_state);
    RUN_TEST(test_toggle_flips_saved_state);
    RUN_TEST(test_unknown_mode_behaves_as_restore);
    RUN_TEST(test_zero_initialised_config_means_restore);
    RUN_TEST(test_nvs_mode_decoder);
    RUN_TEST(test_nvs_mode_decoder_out_of_range_is_restore);
    RUN_TEST(test_zcl_startup_decoder);
    RUN_TEST(test_zcl_startup_decoder_reserved_is_restore);
    RUN_TEST(test_customer_scenario_custom_wifi);
    RUN_TEST(test_customer_scenario_zigbee);
    RUN_TEST(test_nvs_mode_encoder_is_the_decoder_inverse);
    RUN_TEST(test_normalise_is_identity_inside_the_contract);
    RUN_TEST(test_normalise_folds_zigbee_restore_byte_into_contract);
    RUN_TEST(test_canonical_decoder_is_the_enum_value);
    RUN_TEST(test_canonical_decoder_out_of_range_is_restore);
    RUN_TEST(test_canonical_round_trips_through_the_api_value_space);
    RUN_TEST(test_zcl_startup_encoder);
    RUN_TEST(test_zcl_startup_round_trips_all_four_policies);
    RUN_TEST(test_zcl_and_canonical_agree_after_a_protocol_switch);
    RUN_TEST(test_esphome_select_decoder);
    RUN_TEST(test_esphome_select_decoder_out_of_range_is_restore);
    RUN_TEST(test_esphome_select_encoder);
    RUN_TEST(test_esphome_select_round_trips_through_the_canonical_byte);
    RUN_TEST(test_esphome_reads_what_the_other_firmwares_wrote);
    RUN_TEST(test_names_are_distinct_and_non_null);
    return UNITY_END();
}
