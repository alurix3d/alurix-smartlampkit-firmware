# Smart Lamp Kit — Custom Wi-Fi Firmware
# Top-level CMakeLists.txt for PlatformIO / ESP-IDF build
#
# The shared component library is linked via list(APPEND ...) to avoid
# overwriting PlatformIO's own EXTRA_COMPONENT_DIRS entries.

cmake_minimum_required(VERSION 3.16.0)

# APPEND shared component and effects engine (do NOT use set() — PlatformIO pre-populates this)
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/../shared")

# PROJECT_VER: read from version.txt, which ../scripts/set_version.py
# rewrites before every build — so the esp_app_desc embedded in the image
# agrees with FIRMWARE_VERSION (BUG-262: slot-detect used to read "0.0.0-dev"
# out of shipped images). Kept explicit rather than left to ESP-IDF, whose
# own `git describe` fallback hangs on iCloud-synced repos; the literal
# fallback covers builds where the pre-script has not run.
if(EXISTS "${CMAKE_SOURCE_DIR}/version.txt")
    file(STRINGS "${CMAKE_SOURCE_DIR}/version.txt" PROJECT_VER LIMIT_COUNT 1)
else()
    set(PROJECT_VER "0.0.0-dev")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/version.txt")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(smart-lamp-custom-wifi)
