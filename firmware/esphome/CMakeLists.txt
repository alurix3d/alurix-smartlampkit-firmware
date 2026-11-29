# Custom CMakeLists.txt for Smart Lamp Kit ESPHome firmware.
# Provides esp_adc and driver as explicit REQUIRES so that
# lamp_adc_helper.h can use the hardware ADC APIs.
# ESPHome copies this to the build directory's src/ automatically.

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.*)

idf_component_register(SRCS ${app_sources} REQUIRES driver esp_adc)
