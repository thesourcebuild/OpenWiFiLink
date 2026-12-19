# examples/pico/freertos: OpenWiFiLink on the Pico W / Pico 2 W under FreeRTOS. The folder is a
# project of its own, which the Raspberry Pi Pico VS Code extension opens; the root presets
# pico-w-freertos and pico2-w-freertos build it too (CMakePresets.json).
#
# The Pico SDK has FreeRTOS's integration but not the kernel. OpenWiFiLink pins Raspberry Pi's
# kernel as the submodule lib/FreeRTOS-Kernel: git submodule update --init lib/FreeRTOS-Kernel.
# FREERTOS_KERNEL_PATH (-D or the environment) names another one.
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

project(owlink_freertos C CXX ASM)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# The FreeRTOS kernel: FREERTOS_KERNEL_PATH from the cache (-D), else the environment, else
# OpenWiFiLink's submodule lib/FreeRTOS-Kernel (the tested version), else FreeRTOS-Kernel next
# to the Pico SDK. The path found is cached as a PATH, so an empty or untyped entry never
# reaches the kernel's own import. A submodule not yet fetched is an empty folder: it counts
# once it holds the kernel's RP2040 port.
get_filename_component(OWLINK_KERNEL_SUBMODULE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/FreeRTOS-Kernel
                       ABSOLUTE)
if(NOT FREERTOS_KERNEL_PATH)
  if(DEFINED ENV{FREERTOS_KERNEL_PATH} AND NOT "$ENV{FREERTOS_KERNEL_PATH}" STREQUAL "")
    set(OWLINK_FREERTOS_KERNEL $ENV{FREERTOS_KERNEL_PATH})
  elseif(EXISTS ${OWLINK_KERNEL_SUBMODULE}/portable/ThirdParty/GCC/RP2040/FreeRTOS_Kernel_import.cmake)
    set(OWLINK_FREERTOS_KERNEL ${OWLINK_KERNEL_SUBMODULE})
  elseif(PICO_SDK_PATH AND EXISTS ${PICO_SDK_PATH}/../FreeRTOS-Kernel)
    get_filename_component(OWLINK_FREERTOS_KERNEL ${PICO_SDK_PATH}/../FreeRTOS-Kernel ABSOLUTE)
  else()
    message(FATAL_ERROR "No FreeRTOS kernel: fetch OpenWiFiLink's submodule with "
                        "\"git submodule update --init lib/FreeRTOS-Kernel\" (or clone with "
                        "--recursive), or give another kernel in FREERTOS_KERNEL_PATH "
                        "(-DFREERTOS_KERNEL_PATH=... or the environment)")
  endif()
else()
  set(OWLINK_FREERTOS_KERNEL ${FREERTOS_KERNEL_PATH})
endif()
set(FREERTOS_KERNEL_PATH ${OWLINK_FREERTOS_KERNEL} CACHE PATH "Path to the FreeRTOS Kernel" FORCE)

if(PICO_PLATFORM STREQUAL "rp2040")
  set(OWLINK_FREERTOS_PORT RP2040)
elseif(PICO_PLATFORM STREQUAL "rp2350-riscv")
  set(OWLINK_FREERTOS_PORT RP2350_RISC-V)
else()
  set(OWLINK_FREERTOS_PORT RP2350_ARM_NTZ)
endif()
set(OWLINK_FREERTOS_IMPORT
    ${FREERTOS_KERNEL_PATH}/portable/ThirdParty/GCC/${OWLINK_FREERTOS_PORT}/FreeRTOS_Kernel_import.cmake)
if(NOT EXISTS ${OWLINK_FREERTOS_IMPORT})
  message(FATAL_ERROR "FREERTOS_KERNEL_PATH (${FREERTOS_KERNEL_PATH}) has no ${PICO_PLATFORM} "
                      "port: ${OWLINK_FREERTOS_IMPORT} is missing. Use "
                      "https://github.com/raspberrypi/FreeRTOS-Kernel")
endif()
include(${OWLINK_FREERTOS_IMPORT})

# OpenWiFiLink: the core, the status lines and the Pico W port (ports/pico_w), and
# OpenRTOSAL's FreeRTOS adapter for the manager's lock and the wake: the submodule
# lib/OpenRTOSAL, or another copy in OWLINK_RTOSAL_DIR.
set(OWLINK_RTOSAL_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../lib/OpenRTOSAL" CACHE PATH
    "OpenRTOSAL (the RTOS adapters): the submodule lib/OpenRTOSAL, or another copy")
if(NOT EXISTS ${OWLINK_RTOSAL_DIR}/CMakeLists.txt)
  message(FATAL_ERROR "No OpenRTOSAL in ${OWLINK_RTOSAL_DIR}: run \"git submodule update "
                      "--init lib/OpenRTOSAL\" in OpenWiFiLink, or give another copy in "
                      "OWLINK_RTOSAL_DIR")
endif()
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../ports/pico_w owlink)
add_subdirectory(${OWLINK_RTOSAL_DIR} rtosal)

add_executable(owlink_freertos main.c)

# FreeRTOSConfig.h, lwipopts.h and wifi_credentials.h
target_include_directories(owlink_freertos PRIVATE ${CMAKE_CURRENT_LIST_DIR})

target_link_libraries(owlink_freertos
        pico_stdlib
        pico_cyw43_arch_lwip_sys_freertos
        owlink_pico_w
        rtosal_freertos
        FreeRTOS-Kernel-Heap4
        )

# The serial output goes over USB.
pico_enable_stdio_usb(owlink_freertos 1)
pico_enable_stdio_uart(owlink_freertos 0)

# .uf2, .bin, .hex and .dis next to the .elf
pico_add_extra_outputs(owlink_freertos)
