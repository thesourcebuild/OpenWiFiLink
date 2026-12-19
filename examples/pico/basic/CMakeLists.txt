# examples/pico/basic: OpenWiFiLink on the Pico W / Pico 2 W, bare metal (lwIP in the
# background). The folder is a project of its own, which the Raspberry Pi Pico VS Code extension
# opens; the root presets pico-w and pico2-w build it too (CMakePresets.json).
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================

cmake_minimum_required(VERSION 3.13)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# A board with WiFi: pico_w (Pico W) or pico2_w (Pico 2 W).
set(PICO_BOARD pico_w CACHE STRING "Board type")

# Pull in the Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(owlink_basic C CXX ASM)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# OpenWiFiLink: the core, the status lines and the Pico W port (ports/pico_w).
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../ports/pico_w owlink)

add_executable(owlink_basic main.c)

# lwipopts.h and wifi_credentials.h
target_include_directories(owlink_basic PRIVATE ${CMAKE_CURRENT_LIST_DIR})

target_link_libraries(owlink_basic
        pico_stdlib
        pico_cyw43_arch_lwip_threadsafe_background
        owlink_pico_w
        )

# The serial output goes over USB.
pico_enable_stdio_usb(owlink_basic 1)
pico_enable_stdio_uart(owlink_basic 0)

# .uf2, .bin, .hex and .dis next to the .elf
pico_add_extra_outputs(owlink_basic)
