# The Pico SDK, its toolchain and picotool as the Raspberry Pi Pico VS Code extension installs
# them (in ~/.pico-sdk), for OpenWiFiLink's Pico build from the repository root
# (CMakePresets.json: pico-w, pico2-w, pico-w-freertos, pico2-w-freertos). Included by the
# root CMakeLists.txt before pico_sdk_import.cmake, on each configure, when
# OWLINK_PICO_VSCODE_SDK is on (by default when PICO_SDK_PATH names no SDK). The extension's
# own pico-vscode.cmake sets PICO_SDK_PATH, PICO_TOOLCHAIN_PATH, picotool and pioasm from
# these versions.
#
# Keep the three versions equal to the ones in the extension's block of
# examples/pico/basic/CMakeLists.txt and examples/pico/freertos/CMakeLists.txt. The
# extension's "Switch SDK" rewrites only the opened folder's file, so the three copies can
# drift apart.
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)

if(WIN32)
  set(USERHOME $ENV{USERPROFILE})
else()
  set(USERHOME $ENV{HOME})
endif()
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)

if(NOT EXISTS ${picoVscode} OR NOT EXISTS ${USERHOME}/.pico-sdk/sdk/${sdkVersion})
  message(FATAL_ERROR "No Pico SDK: install Pico SDK ${sdkVersion} with the Raspberry Pi Pico "
                      "VS Code extension, or give the SDK in PICO_SDK_PATH (its toolchain in "
                      "PICO_TOOLCHAIN_PATH, or arm-none-eabi-gcc on the PATH) in a new build "
                      "directory")
endif()
include(${picoVscode})
