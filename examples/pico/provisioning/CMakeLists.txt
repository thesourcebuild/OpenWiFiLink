# examples/pico/provisioning: OpenWiFiLink's provisioning on the Pico W / Pico 2 W, bare metal,
# in two targets: owlink_provisioning (Improv over USB stdio) and owlink_provisioning_uart
# (Improv on uart1, GP4 TX and GP5 RX, through the interrupt-driven UART driver; USB stdio off).
# The folder is a project of its own, which the Raspberry Pi Pico VS Code extension opens; the
# root presets pico-w-provisioning and pico2-w-provisioning build it too (CMakePresets.json).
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

project(owlink_provisioning C CXX ASM)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# OpenWiFiLink: owlink_pico_w, owlink_store_pico and owlink_prov_pico (ports/pico_w).
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../ports/pico_w owlink)

# Improv over USB stdio: TinyUSB's CDC FIFOs large enough for a whole packet (the RP2040 and
# RP2350 default is 64 bytes).
add_executable(owlink_provisioning main.c)
target_include_directories(owlink_provisioning PRIVATE ${CMAKE_CURRENT_LIST_DIR}
                                                       ${CMAKE_CURRENT_LIST_DIR}/../basic)
target_compile_definitions(owlink_provisioning PRIVATE CFG_TUD_CDC_TX_BUFSIZE=1024
                                                       CFG_TUD_CDC_RX_BUFSIZE=256)
target_link_libraries(owlink_provisioning
        pico_stdlib
        pico_cyw43_arch_lwip_threadsafe_background
        owlink_pico_w
        owlink_store_pico
        owlink_prov_pico
        )
pico_enable_stdio_usb(owlink_provisioning 1)
pico_enable_stdio_uart(owlink_provisioning 0)
pico_add_extra_outputs(owlink_provisioning)

# -DOWLINK_DEBUG_PROV_TRACE=ON: the handler's trace lines, and the connection counts, on USB.
option(OWLINK_DEBUG_PROV_TRACE "Trace the provisioning handler on USB stdio" OFF)
if(OWLINK_DEBUG_PROV_TRACE)
  target_compile_definitions(owlink_provisioning PRIVATE OWLINK_DEBUG_PROV_TRACE=1)
endif()
# -DOWLINK_DEBUG_SCAN_TRACE=ON: each scan result's record, control and chosen channel, on USB.
option(OWLINK_DEBUG_SCAN_TRACE "Trace the CYW43 scan results on USB stdio" OFF)
if(OWLINK_DEBUG_SCAN_TRACE)
  target_compile_definitions(owlink_provisioning PRIVATE OWLINK_DEBUG_SCAN_TRACE=1)
endif()

# Improv on uart1 (no stdio at all).
add_executable(owlink_provisioning_uart main.c)
target_include_directories(owlink_provisioning_uart PRIVATE ${CMAKE_CURRENT_LIST_DIR}
                                                            ${CMAKE_CURRENT_LIST_DIR}/../basic)
target_compile_definitions(owlink_provisioning_uart PRIVATE OWLINK_EXAMPLE_IMPROV_UART=1)
target_link_libraries(owlink_provisioning_uart
        pico_stdlib
        pico_cyw43_arch_lwip_threadsafe_background
        owlink_pico_w
        owlink_store_pico
        owlink_prov_pico
        )
pico_enable_stdio_usb(owlink_provisioning_uart 0)
pico_enable_stdio_uart(owlink_provisioning_uart 0)
pico_add_extra_outputs(owlink_provisioning_uart)
