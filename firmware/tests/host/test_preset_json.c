// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Preset JSON Serialization Tests
 *
 * BUG-53: Test preset_to_json and json_to_preset functions.
 */

#include "unity.h"
#include <string.h>

/* Mock esp_log.h is in our host mock include path already.
 * Mock esp_littlefs.h and esp_vfs.h are in our mock path.
 * The FetchContent cJSON adds cJSON.h to include path.
 */

/* We define a dummy main inside the included file? No, preset_manager.c has no main.
 * We just include it directly to access the static functions.
 */
#include "mocks/esp_vfs.h"
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdbool.h>

/* preset_manager now records a restore to the persistent event log so ZB-62
 * can read it back after the boot-time serial blackout. Capture it here. */
#define MAX_EVENTS 16
static char s_events[MAX_EVENTS][192];
static char s_last_event[192];
static int  s_event_calls;
static void event_log_write(const char *tag, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(s_last_event, sizeof(s_last_event), format, ap);
    va_end(ap);
    (void)tag;
    if (s_event_calls < MAX_EVENTS) {
        strncpy(s_events[s_event_calls], s_last_event, sizeof(s_events[0]) - 1);
        s_events[s_event_calls][sizeof(s_events[0]) - 1] = '\0';
    }
    s_event_calls++;
}

static void reset_events(void)
{
    s_event_calls = 0;
    s_last_event[0] = '\0';
    memset(s_events, 0, sizeof(s_events));
}

/* True when any recorded event contains `needle`. */
static bool any_event_contains(const char *needle)
{
    int n = s_event_calls < MAX_EVENTS ? s_event_calls : MAX_EVENTS;
    for (int i = 0; i < n; i++) {
        if (strstr(s_events[i], needle)) return true;
    }
    return false;
}

#include "preset_manager.c"

/* ── BUG-236 fixture: a real directory standing in for /littlefs ──────────
 *
 * preset_manager.c is #included, so MOUNT_POINT is ours to repoint. That
 * gives the init/save/load paths a genuine filesystem to work against —
 * which matters here, because the bug IS a filesystem state (a zero-length
 * preset file) rather than anything the JSON layer can see. */

#define TEST_FS "./_preset_fs"

static void rm_slot(int slot)
{
    char path[64];
    snprintf(path, sizeof(path), TEST_FS "/preset_%02d.json", slot);
    unlink(path);
    char tmp[80];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    unlink(tmp);
}

static void write_slot_raw(int slot, const char *contents)
{
    char path[64];
    snprintf(path, sizeof(path), TEST_FS "/preset_%02d.json", slot);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    if (contents && *contents) {
        fputs(contents, f);
    }
    fclose(f);
}

static long slot_size(int slot)
{
    char path[64];
    snprintf(path, sizeof(path), TEST_FS "/preset_%02d.json", slot);
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (long)st.st_size;
}

static bool tmp_exists(int slot)
{
    char tmp[80];
    snprintf(tmp, sizeof(tmp), TEST_FS "/preset_%02d.json.tmp", slot);
    struct stat st;
    return stat(tmp, &st) == 0;
}

void setUp(void)
{
    MOUNT_POINT = TEST_FS;
    reset_events();
    mkdir(TEST_FS, 0755);
    for (int i = 1; i <= PRESET_MAX_SLOTS; i++) {
        rm_slot(i);
    }
}

void tearDown(void)
{
    /* Every slot, not just the factory range — a leaked fixture file would
     * make the next run's assertions depend on the last run's. */
    for (int i = 1; i <= PRESET_MAX_SLOTS; i++) {
        rm_slot(i);
    }
    rmdir(TEST_FS);
}

/* =========================================================================
 * BUG-53: JSON Serialization Tests
 * ========================================================================= */

void test_serialize_roundtrip(void)
{
    preset_t original = {
        .name = "My Preset",
        .occupied = true,
        .state = {
            .on = true,
            .effect = EFFECT_BREATHING,
            .speed = 100,
            .intensity = 200,
            .color1 = { 10, 20, 30, 40 },
            .color2 = { 50, 60, 70, 80 },
            .brightness = 255,
            .mireds = 0,
            .ww_boost = WW_BOOST_LOW
        }
    };
    
    cJSON *root = preset_to_json(original.name, &original.state);
    TEST_ASSERT_NOT_NULL(root);
    char *json_str = cJSON_Print(root);
    TEST_ASSERT_NOT_NULL(json_str);
    
    cJSON_Delete(root);
    root = cJSON_Parse(json_str);
    TEST_ASSERT_NOT_NULL(root);
    
    preset_t recovered = {0};
    bool ok = json_to_preset(root, &recovered);
    TEST_ASSERT_TRUE(ok);
    
    TEST_ASSERT_EQUAL_STRING(original.name, recovered.name);
    TEST_ASSERT_EQUAL(original.state.effect, recovered.state.effect);
    TEST_ASSERT_EQUAL_UINT8(original.state.speed, recovered.state.speed);
    TEST_ASSERT_EQUAL_UINT8(original.state.intensity, recovered.state.intensity);
    TEST_ASSERT_EQUAL_UINT8(original.state.brightness, recovered.state.brightness);
    TEST_ASSERT_EQUAL(original.state.ww_boost, recovered.state.ww_boost);
    
    TEST_ASSERT_EQUAL_MEMORY(&original.state.color1, &recovered.state.color1, sizeof(rgbw_color_t));
    TEST_ASSERT_EQUAL_MEMORY(&original.state.color2, &recovered.state.color2, sizeof(rgbw_color_t));
    
    cJSON_Delete(root);
    free(json_str);
}

void test_serialize_all_effects(void)
{
    for (int i = 0; i < EFFECT_VISIBLE_COUNT; i++) {
        preset_t p = { .name = "Test", .state = { .effect = (effect_id_t)i } };
        cJSON *root = preset_to_json("Test", &p.state);
        char *json_str = cJSON_Print(root);
        
        preset_t out = {0};
        TEST_ASSERT_TRUE(json_to_preset(root, &out));
        
        TEST_ASSERT_EQUAL((effect_id_t)i, out.state.effect);
        
        cJSON_Delete(root);
        free(json_str);
    }
}

void test_rejects_raw_and_out_of_range_effect_id(void)
{
    /* SH-08: EFFECT_RAW (6) and out-of-range effect IDs (< 0, >= EFFECT_VISIBLE_COUNT)
     * must be rejected by json_to_preset() and self-healed by preset_manager_init(). */
    const int bad_effects[] = { -1, EFFECT_RAW, EFFECT_COUNT, 99 };
    for (size_t i = 0; i < sizeof(bad_effects) / sizeof(bad_effects[0]); i++) {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "name", "BadEffect");
        cJSON_AddNumberToObject(root, "effect", bad_effects[i]);
        preset_t out = {0};
        TEST_ASSERT_FALSE(json_to_preset(root, &out));
        cJSON_Delete(root);
    }

    /* A corrupt factory slot with effect=6 (EFFECT_RAW) must be self-healed on init */
    write_slot_raw(1, "{\"name\":\"Corrupt\",\"effect\":6,\"speed\":0,\"intensity\":128,"
                      "\"brightness\":255,\"color1\":[0,0,0,255],\"color2\":[0,0,0,0]}");
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    preset_t healed = {0};
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(1, &healed));
    TEST_ASSERT_EQUAL(EFFECT_SOLID, healed.state.effect);
    TEST_ASSERT_EQUAL_STRING("Warm White", healed.name);
}

void test_ww_boost_persists_across_save_and_load(void)
{
    /* SH-08: ww_boost must survive a full save -> load round-trip on disk. */
    effects_state_t st = {
        .on = true,
        .effect = EFFECT_SOLID,
        .speed = 50,
        .intensity = 128,
        .brightness = 200,
        .color1 = { 10, 20, 30, 40 },
        .ww_boost = WW_BOOST_HIGH,
    };
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_save(8, "Boosted", &st));

    preset_t loaded = {0};
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(8, &loaded));
    TEST_ASSERT_EQUAL(WW_BOOST_HIGH, loaded.state.ww_boost);
}

void test_save_refuses_raw_and_out_of_range_effects(void)
{
    /* SH-08: the loader rejects EFFECT_RAW, so a RAW save must fail up front
     * rather than answer "saved" and leave a slot that never lists (and, in
     * slots 1-6, is overwritten by the factory preset at the next boot). */
    effects_state_t st = { .on = true, .effect = EFFECT_RAW, .brightness = 200 };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, preset_manager_save(9, "Raw", &st));
    TEST_ASSERT_EQUAL(-1, slot_size(9));
    TEST_ASSERT_FALSE(tmp_exists(9));

    st.effect = EFFECT_COUNT;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, preset_manager_save(9, "Bad", &st));
    TEST_ASSERT_EQUAL(-1, slot_size(9));

    st.effect = (effect_id_t)(EFFECT_VISIBLE_COUNT - 1);
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_save(9, "LastVisible", &st));
    preset_t loaded = {0};
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(9, &loaded));
    TEST_ASSERT_EQUAL(EFFECT_VISIBLE_COUNT - 1, loaded.state.effect);
}

void test_color1_array_format(void)
{
    preset_t p = { .state = { .color1 = { 11, 22, 33, 44 } } };
    cJSON *root = preset_to_json("Test", &p.state);
    char *json_str = cJSON_Print(root);
    
    cJSON *c1 = cJSON_GetObjectItem(root, "color1");
    TEST_ASSERT_NOT_NULL(c1);
    TEST_ASSERT_TRUE(cJSON_IsArray(c1));
    TEST_ASSERT_EQUAL(4, cJSON_GetArraySize(c1));
    
    TEST_ASSERT_EQUAL(11, cJSON_GetArrayItem(c1, 0)->valueint);
    TEST_ASSERT_EQUAL(22, cJSON_GetArrayItem(c1, 1)->valueint);
    TEST_ASSERT_EQUAL(33, cJSON_GetArrayItem(c1, 2)->valueint);
    TEST_ASSERT_EQUAL(44, cJSON_GetArrayItem(c1, 3)->valueint);
    
    cJSON_Delete(root);
    free(json_str);
}

void test_color2_array_format(void)
{
    preset_t p = { .state = { .color2 = { 55, 66, 77, 88 } } };
    cJSON *root = preset_to_json("Test", &p.state);
    char *json_str = cJSON_Print(root);
    
    cJSON *c2 = cJSON_GetObjectItem(root, "color2");
    TEST_ASSERT_NOT_NULL(c2);
    TEST_ASSERT_TRUE(cJSON_IsArray(c2));
    
    TEST_ASSERT_EQUAL(55, cJSON_GetArrayItem(c2, 0)->valueint);
    TEST_ASSERT_EQUAL(66, cJSON_GetArrayItem(c2, 1)->valueint);
    TEST_ASSERT_EQUAL(77, cJSON_GetArrayItem(c2, 2)->valueint);
    TEST_ASSERT_EQUAL(88, cJSON_GetArrayItem(c2, 3)->valueint);
    
    cJSON_Delete(root);
    free(json_str);
}

void test_name_truncation(void)
{
    /* The name field is PRESET_NAME_MAX (32) including null.
     * Give it a 40 char string.
     */
    const char *long_name = "1234567890123456789012345678901234567890";
    
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", long_name);
    
    preset_t p = {0};
    json_to_preset(root, &p);
    
    TEST_ASSERT_EQUAL_size_t(PRESET_NAME_MAX - 1, strlen(p.name));
    TEST_ASSERT_EQUAL_STRING_LEN(long_name, p.name, PRESET_NAME_MAX - 1);
    
    cJSON_Delete(root);
}

void test_missing_fields_defaults(void)
{
    /* Empty object */
    cJSON *root = cJSON_CreateObject();
    
    preset_t p;
    /* Fill with garbage to ensure fields are zeroed/defaulted if not present?
     * The spec says json_to_preset should handle missing fields without crashing,
     * but we provide a clean struct to json_to_preset. Let's see what happens.
     */
    memset(&p, 0xFF, sizeof(preset_t));
    
    json_to_preset(root, &p);
    
    /* Missing name should be untouched (0xFF) */
    TEST_ASSERT_EQUAL_CHAR('\xFF', p.name[0]);
    
    cJSON_Delete(root);
}

void test_invalid_json_returns_false(void)
{
    /* Array instead of object */
    cJSON *root = cJSON_CreateArray();
    
    preset_t p;
    bool ok = json_to_preset(root, &p);
    TEST_ASSERT_FALSE(ok);
    
    cJSON_Delete(root);
}

void test_slot_path_format(void)
{
    /* Asserts the SHIPPED path, so undo the fixture's mount-point override
     * (setUp points it at a real directory for the BUG-236 filesystem tests). */
    MOUNT_POINT = "/littlefs";
    char path[64];
    slot_path(1, path, sizeof(path));
    TEST_ASSERT_EQUAL_STRING("/littlefs/preset_01.json", path);
    
    slot_path(16, path, sizeof(path));
    TEST_ASSERT_EQUAL_STRING("/littlefs/preset_16.json", path);
}

/* =========================================================================
 * BUG-236: a zero-length preset file silently drops every Scene recall
 *
 * ZB-33 failed with "expected hs or xy mode, got 'color_temp'", which read
 * like a colour-mode regression (BUG-95). It was not. The serial log from run
 * 32943399127 shows the real chain:
 *
 *     Raw Recall Scene: Group=0x0000 Scene=6
 *     E preset_mgr: Cannot activate preset slot 6: ESP_ERR_INVALID_SIZE
 *     W zigbee-lamp: Scene 6 (Preset 6) could not be loaded (Raw Intercept).
 *
 * preset_manager_activate() FAILED, so the recall handler never scheduled the
 * deferred ZCL sync — and the coordinator kept the color_temp it had cached
 * from the test's own preceding turn_on(color_temp=200). The BUG-95 fix was
 * intact the whole time; it simply never ran.
 *
 * The file existed but was zero bytes, and two defects made that permanent:
 * init() self-healed on stat() alone (a truncated file "exists"), and save()
 * truncated before writing with no fsync and no error checking. It presented
 * as an intermittent ~4% failure because it is per-device filesystem state,
 * not a race — a board that acquires a truncated slot fails that scene every
 * time until something rewrites it.
 * ========================================================================= */

void test_zero_length_preset_is_rejected(void)
{
    /* The observed symptom, pinned. */
    write_slot_raw(6, "");
    preset_t p;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, preset_manager_load(6, &p));
}

void test_activate_fails_on_a_zero_length_slot(void)
{
    /* The step that turns a bad file into a dropped Scene recall. */
    write_slot_raw(6, "");
    TEST_ASSERT_NOT_EQUAL(ESP_OK, preset_manager_activate(6));
}

void test_init_reseeds_a_zero_length_slot(void)
{
    /* THE regression test. Fails before the fix: stat() succeeds on a 0-byte
     * file, so the restore never fires and the slot stays broken forever. */
    write_slot_raw(6, "");
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());

    preset_t p;
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, preset_manager_load(6, &p),
        "init() left a zero-length preset in place — every Scene 6 recall "
        "will be dropped (BUG-236)");
}

void test_reseeded_alert_preset_is_red(void)
{
    /* Why ZB-33 asserts hs/xy: the colour-mode branch in
     * deferred_scene_sync_color_cb keys off preset color1. A restored Alert
     * that came back white would report color_temp and fail the same way for
     * a different reason. */
    write_slot_raw(6, "");
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());

    preset_t p;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(6, &p));
    TEST_ASSERT_EQUAL_UINT8(255, p.state.color1.r);
    TEST_ASSERT_EQUAL_UINT8(0, p.state.color1.g);
    TEST_ASSERT_EQUAL_UINT8(0, p.state.color1.b);
    TEST_ASSERT_EQUAL_UINT8(0, p.state.color1.w);
}

void test_restore_is_recorded_in_the_event_log(void)
{
    /* The record is what ZB-62 reads back: a restore happens during boot, and
     * on USB-JTAG the host's serial capture is dark across the re-enumeration
     * that follows a reset. */
    /* Seed every slot first — setUp() starts from an empty directory, and a
     * first-boot init legitimately restores all six. Only the SECOND init,
     * after truncating one slot, should record anything. */
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    write_slot_raw(6, "");
    s_event_calls = 0;
    s_last_event[0] = '\0';

    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, s_event_calls,
        "a preset restore left no persistent record");
    TEST_ASSERT_NOT_NULL(strstr(s_last_event, "Slot 6"));
    TEST_ASSERT_NOT_NULL(strstr(s_last_event, "restored: OK"));
}

void test_healthy_init_records_nothing(void)
{
    /* A normal boot must not spam the log — it is a small ring buffer, and
     * BUG-236's own diagnosis was hampered by it being full of noise. */
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    s_event_calls = 0;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    TEST_ASSERT_EQUAL_INT(0, s_event_calls);
}

void test_init_reseeds_an_unparseable_slot(void)
{
    /* A file of plausible size holding junk is just as unusable as an empty
     * one, and stat() cannot tell them apart either. */
    write_slot_raw(3, "{\"name\": \"trunc");
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());

    preset_t p;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(3, &p));
}

void test_init_reseeds_a_missing_slot(void)
{
    /* The case the original stat() check did handle — must keep working. */
    rm_slot(2);
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());

    preset_t p;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(2, &p));
}

void test_init_does_not_clobber_a_valid_preset(void)
{
    /* Self-healing must not mean "reset the user's customisations on every
     * boot". Only an UNUSABLE slot is restored. */
    effects_state_t custom = {
        .on = true, .effect = EFFECT_SOLID, .speed = 11, .intensity = 22,
        .brightness = 33,
        .color1 = { .r = 1, .g = 2, .b = 3, .w = 4 },
    };
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_save(4, "Mine", &custom));
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());

    preset_t p;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(4, &p));
    TEST_ASSERT_EQUAL_STRING("Mine", p.name);
    TEST_ASSERT_EQUAL_UINT8(33, p.state.brightness);
}

/* ── The other half: stop MAKING truncated files ────────────────────────── */

void test_save_leaves_no_temp_file_behind(void)
{
    effects_state_t st = { .on = true, .effect = EFFECT_SOLID,
                           .brightness = 200,
                           .color1 = { .r = 9, .g = 8, .b = 7, .w = 6 } };
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_save(5, "Temp", &st));
    TEST_ASSERT_FALSE_MESSAGE(tmp_exists(5),
        "a .tmp file survived a successful save — it would accumulate on "
        "every write");
    TEST_ASSERT_TRUE(slot_size(5) > 0);
}

void test_save_does_not_destroy_the_old_file_when_it_fails(void)
{
    /* The mechanism that created the bug: fopen(path, "w") truncates FIRST,
     * so a reset between truncate and commit leaves a 0-byte slot. Writing to
     * a temp file and renaming means a failed save leaves the previous good
     * preset untouched. */
    effects_state_t good = { .on = true, .effect = EFFECT_SOLID,
                             .brightness = 123,
                             .color1 = { .r = 5, .g = 5, .b = 5, .w = 5 } };
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_save(7, "Good", &good));
    long size_before = slot_size(7);
    TEST_ASSERT_TRUE(size_before > 0);

    /* Make the directory unreachable so the write cannot succeed. */
    MOUNT_POINT = TEST_FS "/nope";
    effects_state_t bad = good;
    TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK,
        preset_manager_save(7, "Bad", &bad),
        "save() reported success while writing to a path that cannot exist — "
        "that unconditional success log is how a torn write went unnoticed");

    MOUNT_POINT = TEST_FS;
    preset_t p;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(7, &p));
    TEST_ASSERT_EQUAL_STRING("Good", p.name);
    TEST_ASSERT_EQUAL_UINT8(123, p.state.brightness);
    TEST_ASSERT_EQUAL(size_before, slot_size(7));
}

void test_init_clears_a_stale_temp_file(void)
{
    char tmp[80];
    snprintf(tmp, sizeof(tmp), TEST_FS "/preset_%02d.json.tmp", 6);
    FILE *f = fopen(tmp, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("half a preset", f);
    fclose(f);

    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    TEST_ASSERT_FALSE_MESSAGE(tmp_exists(6),
        "a .tmp file from an interrupted save survived init");
}

/* ── BUG-360: a missing slot is a first boot, not damage ─────────────────── */

void test_first_init_records_one_population_line(void)
{
    /* A factory-fresh filesystem has no preset files. That used to log six
     * "Slot N (...) was NOT_FOUND — restored: OK" lines, which read as six
     * corrupted files on every new lamp. It is one summary line now. */
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, s_event_calls,
        "a first boot should record exactly one preset event");
    TEST_ASSERT_EQUAL_STRING("Factory presets created (6)", s_events[0]);
    TEST_ASSERT_FALSE(any_event_contains("restored"));

    for (int slot = 1; slot <= (int)NUM_FACTORY_PRESETS; slot++) {
        preset_t p;
        TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(slot, &p));
    }
}

void test_truncated_slot_still_records_the_restore_line(void)
{
    /* The BUG-236 wording is what ZB-62 matches from DUMP_LOG. A file that
     * exists but cannot be loaded must still produce it, unchanged. */
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    write_slot_raw(6, "");
    reset_events();

    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    TEST_ASSERT_EQUAL_INT(1, s_event_calls);
    TEST_ASSERT_NOT_NULL(strstr(s_events[0], "Slot 6"));
    TEST_ASSERT_NOT_NULL(strstr(s_events[0], "was "));
    TEST_ASSERT_NOT_NULL(strstr(s_events[0], "restored: OK"));
    TEST_ASSERT_FALSE(any_event_contains("Factory presets created"));
}

void test_single_missing_slot_records_one_population_line(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    rm_slot(2);
    reset_events();

    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_init());
    TEST_ASSERT_EQUAL_INT(1, s_event_calls);
    TEST_ASSERT_EQUAL_STRING("Factory presets created (1)", s_events[0]);
    TEST_ASSERT_FALSE(any_event_contains("restored"));

    preset_t p;
    TEST_ASSERT_EQUAL(ESP_OK, preset_manager_load(2, &p));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_serialize_roundtrip);
    RUN_TEST(test_serialize_all_effects);
    RUN_TEST(test_rejects_raw_and_out_of_range_effect_id);
    RUN_TEST(test_ww_boost_persists_across_save_and_load);
    RUN_TEST(test_save_refuses_raw_and_out_of_range_effects);
    RUN_TEST(test_color1_array_format);
    RUN_TEST(test_color2_array_format);
    RUN_TEST(test_name_truncation);
    RUN_TEST(test_missing_fields_defaults);
    RUN_TEST(test_invalid_json_returns_false);
    RUN_TEST(test_slot_path_format);
    RUN_TEST(test_zero_length_preset_is_rejected);
    RUN_TEST(test_activate_fails_on_a_zero_length_slot);
    RUN_TEST(test_init_reseeds_a_zero_length_slot);
    RUN_TEST(test_reseeded_alert_preset_is_red);
    RUN_TEST(test_restore_is_recorded_in_the_event_log);
    RUN_TEST(test_healthy_init_records_nothing);
    RUN_TEST(test_init_reseeds_an_unparseable_slot);
    RUN_TEST(test_init_reseeds_a_missing_slot);
    RUN_TEST(test_init_does_not_clobber_a_valid_preset);
    RUN_TEST(test_save_leaves_no_temp_file_behind);
    RUN_TEST(test_save_does_not_destroy_the_old_file_when_it_fails);
    RUN_TEST(test_init_clears_a_stale_temp_file);
    RUN_TEST(test_first_init_records_one_population_line);
    RUN_TEST(test_truncated_slot_still_records_the_restore_line);
    RUN_TEST(test_single_missing_slot_records_one_population_line);
    return UNITY_END();
}
