# Smart Lamp Kit — Setup Portal (main component)

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.c)

idf_component_register(
    SRCS ${app_sources}
    REQUIRES shared
    PRIV_REQUIRES esp_http_client mbedtls espressif__cjson nvs_flash
                  esp_wifi esp_netif esp_event app_update led_strip lwip
)
