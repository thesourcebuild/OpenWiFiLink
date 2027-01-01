# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

# OpenRTOSAL, the RTOS adapters (the lock and the wake): the submodule lib/OpenRTOSAL, or
# another copy (-DOWLINK_RTOSAL_DIR=...), whose folder is named OpenRTOSAL (the component's
# name).
set(OWLINK_RTOSAL_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../lib/OpenRTOSAL" CACHE PATH
    "OpenRTOSAL (the RTOS adapters): the submodule lib/OpenRTOSAL, or another copy")
if(NOT EXISTS ${OWLINK_RTOSAL_DIR}/CMakeLists.txt)
  message(FATAL_ERROR "No OpenRTOSAL in ${OWLINK_RTOSAL_DIR}: run \"git submodule update "
                      "--init lib/OpenRTOSAL\" in OpenWiFiLink, or give another copy in "
                      "OWLINK_RTOSAL_DIR (its folder named OpenRTOSAL: ESP-IDF names the "
                      "component after it)")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The owlink component (the core, the store, provisioning and the ESP-IDF ports) and
# OpenRTOSAL's (the FreeRTOS adapter).
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../../../ports/esp_idf/owlink
                         ${OWLINK_RTOSAL_DIR})
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(owlink_provisioning)
