# Smart Lamp Kit — Custom Wi-Fi Firmware (main component)
# Explicit source list (CW-02): prevents untracked local files in a developer
# or bench checkout from silently linking into the binary.

idf_component_register(
    SRCS
        "api_core.c"
        "api_coredump.c"
        "api_flash_used.c"
        "api_handlers.c"
        "api_http.c"
        "api_route_match.c"
        "api_update.c"
        "api_validate.c"
        "dns_server.c"
        "fw_update_check.c"
        "fw_update_policy.c"
        "main.c"
        "notification_manager.c"
        "syslog_client.c"
        "usb_api.c"
        "usb_api_envelope.c"
        "usb_api_events.c"
        "web_server.c"
        "wifi_manager.c"
    INCLUDE_DIRS
        "."
    REQUIRES
        shared
        nvs_flash
        esp_wifi
        esp_netif
        esp_http_server
        esp_timer
        espressif__cjson
        mdns
        driver
        esp_driver_usb_serial_jtag
        esp_adc
        espcoredump
        esp_partition
)
