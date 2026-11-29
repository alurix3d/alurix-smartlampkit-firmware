cmake_minimum_required(VERSION 3.14)
project(smart_lamp_host_tests C)

# -------------------------------------------------------------------------
# Fetch Unity test framework
# -------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.1
)
FetchContent_Declare(
    cjson
    GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git
    GIT_TAG        v1.7.18
)

# Silence older cJSON CMake versions with modern CMake
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(ENABLE_CJSON_TEST OFF CACHE INTERNAL "Disable cJSON tests to avoid unity target collision")
FetchContent_MakeAvailable(unity cjson)

# -------------------------------------------------------------------------
# Shared library source (host-compilable subset)
# -------------------------------------------------------------------------
set(SHARED_DIR "${CMAKE_SOURCE_DIR}/../../shared")

# Mock headers take priority over shared headers (esp_err.h, led_strip.h, etc.)
# so that #include <esp_err.h> resolves to our mocks, not the real SDK.
set(MOCK_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/mocks")

# -------------------------------------------------------------------------
# Code Coverage
# -------------------------------------------------------------------------
option(ENABLE_COVERAGE "Enable code coverage instrumentation" OFF)

if(ENABLE_COVERAGE)
    # Add coverage flags to compiler and linker
    add_compile_options(--coverage -O0 -g)
    add_link_options(--coverage)
endif()

# -------------------------------------------------------------------------
# Test executables
# -------------------------------------------------------------------------

# test_color_math: covers mired, HSV, CIE conversions
add_executable(test_color_math
    test_color_math.c
    ${SHARED_DIR}/src/color_math.c
)
target_include_directories(test_color_math PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_color_math PRIVATE unity m)

# test_lamp_wifi: STA connection policy — PMF/SAE posture and AP selection (BUG-204)
add_executable(test_lamp_wifi
    test_lamp_wifi.c
    ${SHARED_DIR}/src/lamp_wifi.c
)
target_include_directories(test_lamp_wifi PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_lamp_wifi PRIVATE unity)

# test_nvs_keys: validates all NVS key strings are ≤15 chars (ESP-IDF limit)
add_executable(test_nvs_keys
    test_nvs_keys.c
)
target_include_directories(test_nvs_keys PRIVATE
    ${SHARED_DIR}/include
)
target_compile_definitions(test_nvs_keys PRIVATE
    LAMP_NVS_HEADER_PATH="${SHARED_DIR}/include/lamp_nvs.h"
)
target_link_libraries(test_nvs_keys PRIVATE unity)

# test_device_name: factory-default device name formatting (shared by both firmwares)
add_executable(test_device_name
    test_device_name.c
    ${SHARED_DIR}/src/lamp_device_name.c
)
target_include_directories(test_device_name PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_device_name PRIVATE unity)

# test_thermal_calc: Steinhart-Hart conversion and threshold boundary cases
add_executable(test_thermal_calc
    test_thermal_calc.c
    ${SHARED_DIR}/src/thermal_filter.c
    ${SHARED_DIR}/src/lamp_err_str.c
)
target_include_directories(test_thermal_calc PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_thermal_calc PRIVATE unity m)

# test_effects_state: struct size, defaults, fx_scale8, metadata, names
add_executable(test_effects_state
    test_effects_state.c
    ${SHARED_DIR}/src/effects_impl.c
    ${SHARED_DIR}/src/lamp_boot_power.c
)
target_include_directories(test_effects_state PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_effects_state PRIVATE unity m)

# test_effects_render: BUG-51 render loop, BUG-56 metadata
add_executable(test_effects_render
    test_effects_render.c
    ${SHARED_DIR}/src/effects_impl.c
    ${SHARED_DIR}/src/lamp_boot_power.c
    stubs/effects_engine_stubs.c
)
target_include_directories(test_effects_render PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_effects_render PRIVATE unity m)

# test_effects_publish: the render/reader race on s_pixels — a reader that
# landed mid-render could observe a frame that was never displayed. Compiles
# the REAL engine via #include (SHARED_DIR/src is on the path for it) and
# steps render_frame() one frame at a time, using the notification hook as a
# deterministic mid-render seam. No stubs: this target links the actual
# effects_engine.c, so stubs/effects_engine_stubs.c must NOT be added here.
add_executable(test_effects_publish
    test_effects_publish.c
    ${SHARED_DIR}/src/effects_impl.c
    ${SHARED_DIR}/src/lamp_boot_power.c
)
target_include_directories(test_effects_publish PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_effects_publish PRIVATE unity m)

# test_gamma_lut: BUG-52 gamma LUT accuracy
add_executable(test_gamma_lut
    test_gamma_lut.c
    ${SHARED_DIR}/src/effects_impl.c
    ${SHARED_DIR}/src/lamp_boot_power.c
)
target_include_directories(test_gamma_lut PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_gamma_lut PRIVATE unity m)

# test_preset_json: BUG-53 JSON round-trip
add_executable(test_preset_json
    test_preset_json.c
    ${SHARED_DIR}/src/effects_impl.c
    ${SHARED_DIR}/src/lamp_boot_power.c
    stubs/effects_engine_stubs.c
    ${SHARED_DIR}/src/lamp_err_str.c
)
target_include_directories(test_preset_json PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
    ${CMAKE_BINARY_DIR}/_deps/cjson-src
)
target_link_libraries(test_preset_json PRIVATE unity cjson m)
# preset_manager passes esp_err_to_name() to event_log_write() — a real call,
# unlike the no-op ESP_LOGx macros — so this suite needs the mock's version.
target_compile_definitions(test_preset_json PRIVATE HOST_MOCK_ESP_ERR_TO_NAME)

# test_button_logic: BUG-54 state machine
add_executable(test_button_logic
    test_button_logic.c
)
target_include_directories(test_button_logic PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_button_logic PRIVATE unity)

# test_demo_sequence: BUG-55 phase colors and sequence
add_executable(test_demo_sequence
    test_demo_sequence.c
)
target_include_directories(test_demo_sequence PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_demo_sequence PRIVATE unity)

# test_event_log_ring: BUG-193 the RAM ring behind DUMP_LOG and /api/log's
# fallback. Compiles the REAL module via #include after shimming FreeRTOS and
# esp_timer, so the shipped ring logic is what runs. Persistence is left
# compiled out — the file backend needs a real littlefs mount (covered on
# hardware). SHARED_DIR/src is on the path so the #include of event_log.c
# resolves, and SHARED_DIR/include precedes the mocks so "event_log.h" is the
# real header, not mocks/event_log.h.
add_executable(test_event_log_ring
    test_event_log_ring.c
    ${SHARED_DIR}/src/event_log_cmds.c
)
target_include_directories(test_event_log_ring PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_event_log_ring PRIVATE unity)

# test_event_log_persist: BUG-289 the file sink, which test_event_log_ring
# deliberately compiles out. Same #include-the-real-module trick, but with
# CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT defined and the stdio/stat layer
# intercepted, so the suite can count what the file backend does and — the
# regression that matters — assert that event_log_write() does none of it on
# the caller's stack.
add_executable(test_event_log_persist
    test_event_log_persist.c
    ${SHARED_DIR}/src/event_log_cmds.c
)
target_include_directories(test_event_log_persist PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_event_log_persist PRIVATE unity)

# test_event_log_portal_cmds: SP-19 the setup portal's shape of the module —
# test API on, SMARTLAMP_NO_LAMP_RUNTIME defined, and none of the lamp
# runtime's symbols supplied, so the link proves the portal no longer pulls
# the thermal manager, presets, button handler or effects engine in.
add_executable(test_event_log_portal_cmds
    test_event_log_portal_cmds.c
    ${SHARED_DIR}/src/event_log_cmds.c
)
target_include_directories(test_event_log_portal_cmds PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_event_log_portal_cmds PRIVATE unity)

# test_thermal_profiles: BUG-57 profiles + BUG-58 failsafe + SH-22 thermal_manager runtime
add_executable(test_thermal_profiles
    test_thermal_profiles.c
    ${SHARED_DIR}/src/thermal_filter.c
    ${SHARED_DIR}/src/lamp_err_str.c
)
target_include_directories(test_thermal_profiles PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_thermal_profiles PRIVATE unity m)

# test_crossfade: BUG-59 interpolation + BUG-60 WW boost
add_executable(test_crossfade
    test_crossfade.c
    ${SHARED_DIR}/src/color_math.c
    ${SHARED_DIR}/src/effects_impl.c
    ${SHARED_DIR}/src/lamp_boot_power.c
)
target_include_directories(test_crossfade PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_crossfade PRIVATE unity m)

# test_thermal_esphome_consistency: BUG-96 ESPHome/shared thermal constants parity
add_executable(test_thermal_esphome_consistency
    test_thermal_esphome_consistency.c
    ${SHARED_DIR}/src/thermal_filter.c   # BUG-223: the median the ESPHome ADC helper now shares
)
target_include_directories(test_thermal_esphome_consistency PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/../../esphome
)
target_compile_definitions(test_thermal_esphome_consistency PRIVATE
    SOURCE_FIRMWARE_DIR="${CMAKE_SOURCE_DIR}/../.."
)
target_link_libraries(test_thermal_esphome_consistency PRIVATE unity m)

# test_status_led: SH-22 status LED GPIO init and 50ms timer pattern stepping
add_executable(test_status_led
    test_status_led.c
)
target_include_directories(test_status_led PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_status_led PRIVATE unity)

# test_lamp_reset_storage: SH-22 the factory-reset erasure (lamp_reset_storage.c)
# and the erase-all/restart sequence around it. Compiles the REAL
# lamp_reset_storage.c and lamp_reset.c via #include with partition, NVS and
# restart shims; test_lamp_reset covers the status-LED blink and stubs this out.
add_executable(test_lamp_reset_storage
    test_lamp_reset_storage.c
)
target_include_directories(test_lamp_reset_storage PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_lamp_reset_storage PRIVATE unity)

# -------------------------------------------------------------------------
# CTest integration (enables `ctest` and JUnit XML output)
# -------------------------------------------------------------------------
enable_testing()
add_test(NAME color_math COMMAND test_color_math)
add_test(NAME lamp_wifi COMMAND test_lamp_wifi)
add_test(NAME nvs_keys COMMAND test_nvs_keys)
add_test(NAME device_name COMMAND test_device_name)
add_test(NAME thermal_calc COMMAND test_thermal_calc)
add_test(NAME effects_state COMMAND test_effects_state)
add_test(NAME effects_render COMMAND test_effects_render)
add_test(NAME effects_publish COMMAND test_effects_publish)
add_test(NAME gamma_lut COMMAND test_gamma_lut)
# test_thermal_filter: BUG-221 NTC glitch defence — compiles the REAL pure
# module (same pattern as test_event_log_cmds below), so the median and the
# confirm-before-acting guard are tested as shipped, not as re-derived copies.
add_executable(test_thermal_filter
    test_thermal_filter.c
    ${SHARED_DIR}/src/thermal_filter.c
)
target_include_directories(test_thermal_filter PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_thermal_filter PRIVATE unity)
add_test(NAME thermal_filter COMMAND test_thermal_filter)

# test_event_log_cmds: serial console command parsing (BUG-137 TEST:* family)
add_executable(test_event_log_cmds
    test_event_log_cmds.c
    ${SHARED_DIR}/src/event_log_cmds.c
)
target_include_directories(test_event_log_cmds PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_event_log_cmds PRIVATE unity)

# test_boot_power: BUG-245 power-on behavior policy (REQ §9.1) — compiles the
# REAL pure module so the first-frame on/off decision and both persisted
# encodings (custom-wifi 0/1/2, Zigbee ZCL StartUpOnOff) are tested as shipped.
add_executable(test_boot_power
    test_boot_power.c
    ${SHARED_DIR}/src/lamp_boot_power.c
)
target_include_directories(test_boot_power PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_boot_power PRIVATE unity)

# test_boot_count: BUG-27 the shared boot counter — REAL module against an
# in-memory NVS (HOST_NVS_FULL_MOCK gives the extern decls the test defines).
add_executable(test_boot_count
    test_boot_count.c
    ${SHARED_DIR}/src/lamp_boot_count.c
)
target_include_directories(test_boot_count PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_compile_definitions(test_boot_count PRIVATE HOST_NVS_FULL_MOCK)
target_link_libraries(test_boot_count PRIVATE unity)
add_test(NAME boot_count COMMAND test_boot_count)

# test_heap_monitor: BUG-28 low-heap warning with hysteresis + the
# TEST:ALLOC_HEAP/FREE_HEAP hooks. #includes the REAL module after shimming
# FreeRTOS/esp_system/event_log (same pattern as test_boot_validate).
add_executable(test_heap_monitor
    test_heap_monitor.c
)
target_include_directories(test_heap_monitor PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_heap_monitor PRIVATE unity)
add_test(NAME heap_monitor COMMAND test_heap_monitor)

# test_portal_ap_policy: BUG-320 / SP-01 the setup portal's AP inactivity
# decision — compiles the REAL firmware/setup-portal/src/ap_policy.c (pure, no IDF).
add_executable(test_portal_ap_policy
    test_portal_ap_policy.c
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src/ap_policy.c
)
target_include_directories(test_portal_ap_policy PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
)
target_link_libraries(test_portal_ap_policy PRIVATE unity)
add_test(NAME portal_ap_policy COMMAND test_portal_ap_policy)

# test_portal_slot_detect: SP-04 which OTA slot the portal boots and which it
# downloads into — compiles the REAL slot_detect.c, whose choices are pure
# outside ESP_PLATFORM (the flash reads are compiled out on the host).
add_executable(test_portal_slot_detect
    test_portal_slot_detect.c
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src/slot_detect.c
    ${SHARED_DIR}/src/lamp_version_compare.c
)
target_include_directories(test_portal_slot_detect PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
    ${SHARED_DIR}/include
)
target_link_libraries(test_portal_slot_detect PRIVATE unity)
add_test(NAME portal_slot_detect COMMAND test_portal_slot_detect)

# test_portal_device_name: SP-05 the name a provisioning step leaves in NVS —
# #includes the REAL firmware/setup-portal/src/portal_device_name.c over an
# in-memory NVS string, with the real lamp_device_name.c behind it.
add_executable(test_portal_device_name
    test_portal_device_name.c
    ${SHARED_DIR}/src/lamp_device_name.c
)
target_include_directories(test_portal_device_name PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_portal_device_name PRIVATE unity)
add_test(NAME portal_device_name COMMAND test_portal_device_name)

# test_portal_wifi_creds: BUG-454/BUG-458 choosing Zigbee erases
# NVS_NS_WIFI_CREDS and ESP-IDF's nvs.net80211 — #includes the REAL
# firmware/setup-portal/src/portal_wifi_creds.c over a recording in-memory NVS.
add_executable(test_portal_wifi_creds
    test_portal_wifi_creds.c
)
target_include_directories(test_portal_wifi_creds PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_compile_definitions(test_portal_wifi_creds PRIVATE HOST_NVS_FULL_MOCK)
target_link_libraries(test_portal_wifi_creds PRIVATE unity)
add_test(NAME portal_wifi_creds COMMAND test_portal_wifi_creds)

# test_portal_wifi_connect: BUG-241/BUG-500 setup portal STA connect/disconnect
# state machine — compiles the REAL firmware/setup-portal/src/portal_wifi_connect.c.
add_executable(test_portal_wifi_connect
    test_portal_wifi_connect.c
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src/portal_wifi_connect.c
)
target_include_directories(test_portal_wifi_connect PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_portal_wifi_connect PRIVATE unity)
add_test(NAME portal_wifi_connect COMMAND test_portal_wifi_connect)

# test_dns_reply: BUG-321/323 the captive DNS reply builder — compiles the
# REAL firmware/shared/src/dns_reply.c (pure, no IDF; shared by the portal and
# custom-wifi since BUG-361) and parses each reply the way a resolver does.
add_executable(test_dns_reply
    test_dns_reply.c
    ${SHARED_DIR}/src/dns_reply.c
)
target_include_directories(test_dns_reply PRIVATE
    ${SHARED_DIR}/include
)
target_link_libraries(test_dns_reply PRIVATE unity)
add_test(NAME dns_reply COMMAND test_dns_reply)

# test_portal_dns_server: SP-10 the captive DNS task's socket and handle
# lifecycle — #includes the REAL firmware/setup-portal/src/dns_server.c over
# FreeRTOS / esp_netif / lwIP shims, with the real dns_reply.c behind it.
add_executable(test_portal_dns_server
    test_portal_dns_server.c
    ${SHARED_DIR}/src/dns_reply.c
)
target_include_directories(test_portal_dns_server PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_portal_dns_server PRIVATE unity)
add_test(NAME portal_dns_server COMMAND test_portal_dns_server)

# test_portal_dhcps: BUG-327 the portal's DHCP reply policy (unicast even when
# the client set the BOOTP broadcast flag) — compiles the REAL
# firmware/setup-portal/src/dhcps_policy.c (pure, no IDF).
add_executable(test_portal_dhcps
    test_portal_dhcps.c
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src/dhcps_policy.c
)
target_include_directories(test_portal_dhcps PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
)
target_link_libraries(test_portal_dhcps PRIVATE unity)
add_test(NAME portal_dhcps COMMAND test_portal_dhcps)

# test_portal_route: BUG-377 the portal's serve-or-captive-redirect decision
# for GET / — compiles the REAL firmware/setup-portal/src/portal_route.c
# (pure, no IDF).
add_executable(test_portal_route
    test_portal_route.c
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src/portal_route.c
)
target_include_directories(test_portal_route PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
)
target_link_libraries(test_portal_route PRIVATE unity)
add_test(NAME portal_route COMMAND test_portal_route)

# test_http_origin: SP-06 the same-origin rule every portal POST route is
# registered behind (the rule custom-wifi applies too, CW-06)
add_executable(test_http_origin
    test_http_origin.c
    ${SHARED_DIR}/src/lamp_http_origin.c
)
target_include_directories(test_http_origin PRIVATE
    ${SHARED_DIR}/include
)
target_link_libraries(test_http_origin PRIVATE unity)
add_test(NAME http_origin COMMAND test_http_origin)

# test_portal_button: BUG-379 the portal's 10-second factory-reset hold —
# compiles the REAL firmware/setup-portal/src/portal_button.c (pure, no IDF).
add_executable(test_portal_button
    test_portal_button.c
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src/portal_button.c
)
target_include_directories(test_portal_button PRIVATE
    ${CMAKE_SOURCE_DIR}/../../setup-portal/src
)
target_link_libraries(test_portal_button PRIVATE unity)
add_test(NAME portal_button COMMAND test_portal_button)

# test_lamp_reset: SH-14 the factory-reset status-LED blink. Compiles the REAL
# lamp_reset.c and status_led.c via #include, with the 50 ms pattern timer
# driven from the vTaskDelay() shim, so the test sees every pin write the
# timer would have made over the blink.
add_executable(test_lamp_reset
    test_lamp_reset.c
)
target_include_directories(test_lamp_reset PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_lamp_reset PRIVATE unity)
add_test(NAME lamp_reset COMMAND test_lamp_reset)

# test_lamp_reset_storage_checked: REQ §9.3 / BUG-350 / EH-04 the shared erasure every
# firmware runs, ESPHome's 10 s hold included. Compiles the REAL
# lamp_reset_storage.c via #include against a fake partition table: every
# erase is attempted and each partition's result comes back.
add_executable(test_lamp_reset_storage_checked
    test_lamp_reset_storage_checked.c
)
target_include_directories(test_lamp_reset_storage_checked PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_lamp_reset_storage_checked PRIVATE unity)
add_test(NAME lamp_reset_storage_checked COMMAND test_lamp_reset_storage_checked)

# test_esphome_event_log_shim: SH-19 follow-up. Compiles the REAL
# firmware/esphome/lamp_event_log_shim.c via #include; every line that never
# reached the writer's queue is counted, including those written while the
# writer could not start.
add_executable(test_esphome_event_log_shim
    test_esphome_event_log_shim.c
)
target_include_directories(test_esphome_event_log_shim PRIVATE
    ${SHARED_DIR}/include
    ${CMAKE_SOURCE_DIR}/../../esphome
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_esphome_event_log_shim PRIVATE unity)
add_test(NAME esphome_event_log_shim COMMAND test_esphome_event_log_shim)

# test_reset_reason: BUG-248 reset classification. Compiles the REAL module
# against the mock esp_system.h, so the names the HIL detector greps and the
# fault/deliberate split are tested exactly as they ship. HOST_EVENT_LOG_EXTERN
# lets the module call event_log_write(); the test supplies the sink.
add_executable(test_reset_reason
    test_reset_reason.c
    ${SHARED_DIR}/src/lamp_reset_reason.c
)
target_compile_definitions(test_reset_reason PRIVATE HOST_EVENT_LOG_EXTERN)
target_include_directories(test_reset_reason PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_reset_reason PRIVATE unity)

add_test(NAME preset_json COMMAND test_preset_json)
add_test(NAME event_log_cmds COMMAND test_event_log_cmds)
add_test(NAME boot_power COMMAND test_boot_power)
add_test(NAME reset_reason COMMAND test_reset_reason)
add_test(NAME button_logic COMMAND test_button_logic)
add_test(NAME demo_sequence COMMAND test_demo_sequence)
add_test(NAME event_log_ring COMMAND test_event_log_ring)
add_test(NAME event_log_persist COMMAND test_event_log_persist)
add_test(NAME event_log_portal_cmds COMMAND test_event_log_portal_cmds)
add_test(NAME thermal_profiles COMMAND test_thermal_profiles)
add_test(NAME crossfade COMMAND test_crossfade)
add_test(NAME thermal_esphome_consistency COMMAND test_thermal_esphome_consistency)
add_test(NAME status_led COMMAND test_status_led)
add_test(NAME lamp_reset_storage COMMAND test_lamp_reset_storage)

# test_fw_manifest: BUG-250 shared manifest fetch/parse (portal contract v1
# schema — up to 4 entries, 4 KB buffer, D5.4 identity headers).  Compiles the
# REAL module via #include after shimming esp_http_client, so the shipped
# parse and fetch logic is what runs.
add_executable(test_fw_manifest
    test_fw_manifest.c
)
target_include_directories(test_fw_manifest PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
    ${CMAKE_BINARY_DIR}/_deps/cjson-src
)
target_link_libraries(test_fw_manifest PRIVATE unity cjson)
add_test(NAME fw_manifest COMMAND test_fw_manifest)

# test_ota_download: BUG-250 shared OTA download engine (portal contract v1
# download semantics: streaming write, SHA-256 across Range-resume retries,
# size rejection before flash write) + the BUG-18 thermal-dim hook guarantee.
# Compiles the REAL engine via #include with a scripted HTTP mock; SHA-256 is
# a genuine implementation (stubs/mbedtls_sha256_host.c, FIPS-vector checked).
add_executable(test_ota_download
    test_ota_download.c
    stubs/mbedtls_sha256_host.c
    ${SHARED_DIR}/src/lamp_err_str.c
)
target_include_directories(test_ota_download PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_ota_download PRIVATE unity)
add_test(NAME ota_download COMMAND test_ota_download)

# test_err_str: BUG-343 customer-facing error strings. custom-wifi and the
# portal compile esp_err_to_name()'s table out, so every surfaced code read
# "UNKNOWN ERROR"; this helper names the codes the OTA paths produce, renders
# ESP_ERR_HTTP_BASE+N as "HTTP N", and falls back to hex — never a category word.
add_executable(test_err_str
    test_err_str.c          # #includes lamp_err_str.c to walk its table
)
target_include_directories(test_err_str PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_err_str PRIVATE unity)
add_test(NAME err_str COMMAND test_err_str)

# test_esphome_ota_err_name: BUG-350 — the ESPHome OTA on_error hooks log the
# OTAResponseTypes code by name; this pins the table against ota_backend.h.
add_executable(test_esphome_ota_err_name test_esphome_ota_err_name.c)
target_link_libraries(test_esphome_ota_err_name PRIVATE unity)
add_test(NAME esphome_ota_err_name COMMAND test_esphome_ota_err_name)

# test_lamp_log_bridge: BUG-350 — the logger.on_message bridge strips ANSI
# codes and the ESPHome prefix off the rendered line before it reaches the log.
add_executable(test_lamp_log_bridge test_lamp_log_bridge.c)
target_link_libraries(test_lamp_log_bridge PRIVATE unity)
add_test(NAME lamp_log_bridge COMMAND test_lamp_log_bridge)

add_executable(test_syslog_format test_syslog_format.c)
target_include_directories(test_syslog_format PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
)
target_link_libraries(test_syslog_format PRIVATE unity)
add_test(NAME test_syslog_format COMMAND test_syslog_format)

# test_nvs_migrate: BUG-141 NVS schema migration chain (ota-architecture §7,
# D10.1–D10.4). Compiles the REAL module as its own translation unit;
# HOST_NVS_FULL_MOCK routes the nvs.h API to the test's in-memory store and
# HOST_EVENT_LOG_EXTERN routes event_log_write to its recording shim.
# lamp_boot_power.c is linked because migrate_v2_to_v3 (BUG-246) decodes the
# pre-v3 power-on byte with the real decoders.
add_executable(test_nvs_migrate
    test_nvs_migrate.c
    ${SHARED_DIR}/src/lamp_nvs_migrate.c
    ${SHARED_DIR}/src/lamp_boot_power.c
)
target_include_directories(test_nvs_migrate PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_compile_definitions(test_nvs_migrate PRIVATE
    HOST_NVS_FULL_MOCK
    HOST_EVENT_LOG_EXTERN
)
target_link_libraries(test_nvs_migrate PRIVATE unity)
add_test(NAME nvs_migrate COMMAND test_nvs_migrate)

# test_boot_validate: BUG-140 boot validation + 3-strike factory fallback
# (ota-architecture §5, D9.1–D9.4). Compiles the REAL module via #include
# after shimming esp_ota_ops / esp_partition / FreeRTOS tasks / esp_system,
# so the shipped counter and mark-valid logic is what runs.
# HOST_NVS_FULL_MOCK routes the nvs.h API to the test's in-memory store.
add_executable(test_boot_validate
    test_boot_validate.c
    ${SHARED_DIR}/src/lamp_err_str.c
)
target_include_directories(test_boot_validate PRIVATE
    ${SHARED_DIR}/include
    ${SHARED_DIR}/src
    ${MOCK_INCLUDE_DIR}
)
target_compile_definitions(test_boot_validate PRIVATE
    HOST_NVS_FULL_MOCK
)
target_link_libraries(test_boot_validate PRIVATE unity)
add_test(NAME boot_validate COMMAND test_boot_validate)

# test_wifi_reconnect: BUG-174 task guard + BUG-175 sticky backoff
add_executable(test_wifi_reconnect
    test_wifi_reconnect.c
    # wifi_manager.c (compiled in by the test) now calls the shared STA policy
    # helper, so the real implementation has to be linked rather than stubbed —
    # otherwise this test would pass against a stub that never sets scan_method.
    ${SHARED_DIR}/src/lamp_wifi.c
    ${SHARED_DIR}/src/lamp_err_str.c
)
target_include_directories(test_wifi_reconnect PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
)
target_link_libraries(test_wifi_reconnect PRIVATE unity)

add_test(NAME wifi_reconnect COMMAND test_wifi_reconnect)

# test_test_api_seed: BUG-301 the custom-wifi TEST-API build's provisioning
# seed — the REAL header against an in-memory NVS with namespaces.
add_executable(test_test_api_seed
    test_test_api_seed.c
)
target_include_directories(test_test_api_seed PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
)
target_compile_definitions(test_test_api_seed PRIVATE HOST_NVS_FULL_MOCK)
target_link_libraries(test_test_api_seed PRIVATE unity)
add_test(NAME test_api_seed COMMAND test_test_api_seed)

# test_version_compare: BUG-11 D1.2 strictly-newer gate (shared)
add_executable(test_version_compare
    test_version_compare.c
    ${SHARED_DIR}/src/lamp_version_compare.c
)
target_include_directories(test_version_compare PRIVATE
    ${SHARED_DIR}/include
)
target_link_libraries(test_version_compare PRIVATE unity)
add_test(NAME version_compare COMMAND test_version_compare)

# test_fw_update_policy: BUG-11/BUG-31 daily check cap + banner visibility
# (custom-wifi pure policy over the shared version compare)
add_executable(test_fw_update_policy
    test_fw_update_policy.c
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src/fw_update_policy.c
    ${SHARED_DIR}/src/lamp_version_compare.c
)
target_include_directories(test_fw_update_policy PRIVATE
    ${SHARED_DIR}/include
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
)
target_link_libraries(test_fw_update_policy PRIVATE unity)
add_test(NAME fw_update_policy COMMAND test_fw_update_policy)

# test_zb_ota_accept: BUG-154 Zigbee OTA image accept/reject policy
# (identity match + strictly-newer packed version — zigbee pure logic)
add_executable(test_zb_ota_accept
    test_zb_ota_accept.c
    ${CMAKE_SOURCE_DIR}/../../zigbee/src/zb_ota_accept.c
)
target_include_directories(test_zb_ota_accept PRIVATE
    ${CMAKE_SOURCE_DIR}/../../zigbee/src
)
target_link_libraries(test_zb_ota_accept PRIVATE unity)
add_test(NAME zb_ota_accept COMMAND test_zb_ota_accept)

# test_zb_zcl_values: ZB-10 level <-> brightness and fade-to-zero, ZB-12 scene
# recall window (drop vs cancel, resync on cancel), ZB-16
# Temperature Measurement invalid value (zigbee pure logic)
add_executable(test_zb_zcl_values
    test_zb_zcl_values.c
    ${CMAKE_SOURCE_DIR}/../../zigbee/src/zb_zcl_values.c
)
target_include_directories(test_zb_zcl_values PRIVATE
    ${CMAKE_SOURCE_DIR}/../../zigbee/src
)
target_link_libraries(test_zb_zcl_values PRIVATE unity m)
add_test(NAME zb_zcl_values COMMAND test_zb_zcl_values)

# test_zb_identify: BUG-444 Identify and Trigger Effect overlay (zigbee pure logic)
add_executable(test_zb_identify
    test_zb_identify.c
    ${CMAKE_SOURCE_DIR}/../../zigbee/src/zb_identify.c
)
target_include_directories(test_zb_identify PRIVATE
    ${CMAKE_SOURCE_DIR}/../../zigbee/src
    ${CMAKE_SOURCE_DIR}/../../shared/include
)
target_link_libraries(test_zb_identify PRIVATE unity)
add_test(NAME zb_identify COMMAND test_zb_identify)

# test_zb_transition_parse_unit: ZB-03/ZB-04/ZB-13/ZB-14/ZB-23 Zigbee ZCL
# transition-time payload parser, Scenes modification command filter, and
# ZCL colour space conversion helpers.
add_executable(test_zb_transition_parse_unit
    test_zb_transition_parse_unit.c
    ${CMAKE_SOURCE_DIR}/../../zigbee/src/zb_transition_parse.c
    ${CMAKE_SOURCE_DIR}/../../zigbee/src/zb_color_conv.c
)
target_include_directories(test_zb_transition_parse_unit PRIVATE
    ${CMAKE_SOURCE_DIR}/../../zigbee/src
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_zb_transition_parse_unit PRIVATE unity m)
add_test(NAME zb_transition_parse_unit COMMAND test_zb_transition_parse_unit)

# test_api_routes: BUG-157 route-table matching — the seam both transports
# share. The real table lives in api_core.c and drags in the whole firmware,
# so hygiene and doc parity are checked by test_api_doc_contract.py; this
# proves the matching rules against a table of the same shape.
add_executable(test_api_routes
    test_api_routes.c
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src/api_route_match.c
)
target_include_directories(test_api_routes PRIVATE
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
    ${CMAKE_BINARY_DIR}/_deps/cjson-src
)
target_link_libraries(test_api_routes PRIVATE unity cjson)
add_test(NAME api_routes COMMAND test_api_routes)

# test_api_flash_used: BUG-480 flash_used_bytes verifies the running image once
# (compiles the real module via #include, with esp_image_verify shimmed).
add_executable(test_api_flash_used
    test_api_flash_used.c
)
target_include_directories(test_api_flash_used PRIVATE
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_api_flash_used PRIVATE unity)
add_test(NAME api_flash_used COMMAND test_api_flash_used)

# test_api_validate: CW-10/CW-11 request-body checks the custom-wifi handlers
# run before changing state — colour arrays (clamp, not wrap), sparse pixel
# lists (all-or-nothing), IPv4 and static-IP config, device-name UTF-8 cut.
# The REAL api_validate.c; the handlers themselves need the whole firmware.
add_executable(test_api_validate
    test_api_validate.c
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src/api_validate.c
)
target_include_directories(test_api_validate PRIVATE
    ${SHARED_DIR}/include
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
    ${CMAKE_BINARY_DIR}/_deps/cjson-src
)
target_link_libraries(test_api_validate PRIVATE unity cjson)
add_test(NAME api_validate COMMAND test_api_validate)

# test_usb_api_envelope: BUG-157 USB Serial API wire framing. A host client
# and this firmware share nothing but these bytes, so they are asserted
# exactly — including that an error message containing a JSON fragment
# survives escaping.
add_executable(test_usb_api_envelope
    test_usb_api_envelope.c
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src/usb_api_envelope.c
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src/api_route_match.c
)
target_include_directories(test_usb_api_envelope PRIVATE
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
    ${CMAKE_BINARY_DIR}/_deps/cjson-src
)
target_link_libraries(test_usb_api_envelope PRIVATE unity cjson)
add_test(NAME usb_api_envelope COMMAND test_usb_api_envelope)

# test_usb_api_events: BUG-318 unsolicited USB events — which events a
# subscribed host receives, in what order and with what seq, against the REAL
# usb_api_events.c with fake sources.
add_executable(test_usb_api_events
    test_usb_api_events.c
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src/usb_api_events.c
)
target_include_directories(test_usb_api_events PRIVATE
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
    ${CMAKE_BINARY_DIR}/_deps/cjson-src
)
target_link_libraries(test_usb_api_events PRIVATE unity cjson)
add_test(NAME usb_api_events COMMAND test_usb_api_events)

# test_notification_manager: CW-13 notification overlay brightness — 0 follows
# the lamp while it is on and renders full while it is off, an explicit level
# is used as given — and CW-20's slot priority, replacement, capacity, expiry
# and solid/pulse/flash/wipe rendering. Includes the REAL notification_manager.c (for its tick
# source; see the file) and links the real fx_* renderers; the engine is
# replaced by a controllable effects_engine_get_state().
add_executable(test_notification_manager
    test_notification_manager.c
    ${SHARED_DIR}/src/effects_impl.c
)
target_include_directories(test_notification_manager PRIVATE
    ${SHARED_DIR}/include
    ${CMAKE_SOURCE_DIR}/../../custom-wifi/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_notification_manager PRIVATE unity m)
add_test(NAME notification_manager COMMAND test_notification_manager)

# test_notification_manager_esphome: EH-09 the same overlay-brightness rule
# against ESPHome's own copy (firmware/esphome/notification_manager.c, raw
# RGBW bytes, no effects engine). Included like the custom-wifi case above;
# the esphome directory comes first so its notification_manager.h is the one
# found.
add_executable(test_notification_manager_esphome
    test_notification_manager_esphome.c
)
target_include_directories(test_notification_manager_esphome PRIVATE
    ${CMAKE_SOURCE_DIR}/../../esphome
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_notification_manager_esphome PRIVATE unity)
add_test(NAME notification_manager_esphome COMMAND test_notification_manager_esphome)

# test_lamp_events: EH-07 the ESPHome thermal-event NVS blob (lamp_events.h)
# in thermal_manager.c's layout — oldest first, variable length, 20-entry
# FIFO. In-memory NVS via HOST_NVS_FULL_MOCK.
add_executable(test_lamp_events
    test_lamp_events.c
)
target_include_directories(test_lamp_events PRIVATE
    ${SHARED_DIR}/include
    ${MOCK_INCLUDE_DIR}
)
target_compile_definitions(test_lamp_events PRIVATE HOST_NVS_FULL_MOCK)
target_link_libraries(test_lamp_events PRIVATE unity)
add_test(NAME lamp_events COMMAND test_lamp_events)

# test_zb_test_channel: BUG-463 test-only Zigbee steering channel mask
add_executable(test_zb_test_channel
    test_zb_test_channel.c
    ${CMAKE_SOURCE_DIR}/../../zigbee/src/zb_test_channel.c
)
target_include_directories(test_zb_test_channel PRIVATE
    ${CMAKE_SOURCE_DIR}/../../zigbee/src
    ${MOCK_INCLUDE_DIR}
)
target_link_libraries(test_zb_test_channel PRIVATE unity)
add_test(NAME zb_test_channel COMMAND test_zb_test_channel)

# test_lamp_gpio: BUG-387 Rev B I2C pins and GPIO distinctness in lamp_gpio.h
add_executable(test_lamp_gpio
    test_lamp_gpio.c
)
target_include_directories(test_lamp_gpio PRIVATE
    ${SHARED_DIR}/include
)
target_link_libraries(test_lamp_gpio PRIVATE unity)
add_test(NAME lamp_gpio COMMAND test_lamp_gpio)
