# Smart Lamp Kit — Setup Portal (Factory Partition)
# Top-level CMakeLists.txt for PlatformIO / ESP-IDF build
#
# The shared component library is linked for NVS keys and GPIO definitions.

cmake_minimum_required(VERSION 3.16.0)

# APPEND shared component (do NOT use set() — PlatformIO pre-populates this)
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
project(smart-lamp-setup-portal)

# --- SP-19: no lamp runtime here -------------------------------------------
# The portal links none of the shared lamp runtime (effects engine, thermal
# manager, presets, button handler). event_log.c's test-API serial commands
# that drive it reply TEST_FAIL under this define rather than pulling it all
# into the factory image. Scoped to the shared component only.
idf_component_get_property(shared_lib shared COMPONENT_LIB)
target_compile_definitions(${shared_lib} PRIVATE SMARTLAMP_NO_LAMP_RUNTIME=1)

# --- BUG-327: unicast DHCP replies -----------------------------------------
# Injects the DHCP server's post-parse hook (LWIP_HOOK_DHCPS_POST_STATE) so
# the portal can clear a client's BOOTP broadcast flag before the reply is
# built. lwip_default_hooks.h includes whatever ESP_IDF_LWIP_HOOK_FILENAME
# names; scoping the define to the lwip component means no ESP-IDF source is
# patched. The hook body is src/dhcps_unicast.c; the decision is
# src/dhcps_policy.c (host-tested). Gated by the Kconfig switch so a single
# sdkconfig line restores RFC 2131 behaviour.
if(CONFIG_SMARTLAMP_DHCP_FORCE_UNICAST)
    idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
    target_compile_options(${lwip_lib} PRIVATE "-I${CMAKE_SOURCE_DIR}/src")
    target_compile_definitions(${lwip_lib} PRIVATE
        "-DESP_IDF_LWIP_HOOK_FILENAME=\"dhcps_hooks.h\"")
endif()
