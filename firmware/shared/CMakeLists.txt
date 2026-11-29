# Smart Lamp Kit — Shared Component
# custom-wifi, zigbee and setup-portal link this ESP-IDF component for the
# effects engine, color utilities, and shared types. ESPHome does not: it
# copies the files it needs through the includes: list in its YAML.
#
# Usage: Append this directory to EXTRA_COMPONENT_DIRS in the firmware's CMakeLists.txt
#   list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/../shared")

idf_component_register(
    SRCS
        "src/effects_engine.c"
        "src/effects_impl.c"
        "src/color_math.c"
        "src/thermal_manager.c"
        "src/thermal_filter.c"
        "src/preset_manager.c"
        "src/button_handler.c"
        "src/status_led.c"
        "src/demo_animation.c"
        "src/event_log.c"
        "src/event_log_cmds.c"
        "src/lamp_reset.c"
        "src/lamp_reset_storage.c"
        "src/lamp_reset_reason.c"
        "src/lamp_wifi.c"
        "src/lamp_device_name.c"
        "src/lamp_boot_power.c"
        "src/lamp_boot_count.c"
        "src/lamp_heap_monitor.c"
        "src/lamp_nvs_migrate.c"
        "src/lamp_boot_validate.c"
        "src/lamp_ota_download.c"
        "src/lamp_fw_manifest.c"
        "src/lamp_version_compare.c"
        "src/lamp_err_str.c"
        "src/dns_reply.c"
        "src/lamp_http_origin.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        led_strip
        nvs_flash
        esp_wifi
        esp_timer
        freertos
        esp_adc
        espressif__cjson
        driver
        app_update
        esp_partition
        esp_http_client
        esp_netif
        mbedtls
)
