# OpenWiFiLink's build from the repository root. CMakePresets.json names each build.

# ESP-IDF's early expansion include()s a component folder's CMakeLists.txt in script mode
# (cmake -P, tools/cmake/scripts/component_get_requirements.cmake). With this repository under
# an ESP-IDF project's components/ or EXTRA_COMPONENT_DIRS, return at once: the folder stays
# an ignored, empty component, as it was before this file existed. OpenWiFiLink's ESP-IDF
# component is ports/esp_idf/owlink.
if(CMAKE_SCRIPT_MODE_FILE)
  return()
endif()

# The range sets CMP0092 (no default /W3 in MSVC's flags, so the targets' /W4 stands alone)
# and CMP0126 to NEW.
cmake_minimum_required(VERSION 3.14...3.30)

file(READ "${CMAKE_CURRENT_LIST_DIR}/version" OWLINK_VERSION)
string(STRIP "${OWLINK_VERSION}" OWLINK_VERSION)

# OpenRTOSAL, the RTOS adapters for the lock and the wake: the submodule lib/OpenRTOSAL
# (git submodule update --init lib/OpenRTOSAL), or another copy. Its folder must be named
# OpenRTOSAL: ESP-IDF names the component after it.
set(OWLINK_RTOSAL_DIR "${CMAKE_CURRENT_LIST_DIR}/lib/OpenRTOSAL" CACHE PATH
    "OpenRTOSAL (the RTOS adapters): the submodule lib/OpenRTOSAL, or another copy")

# ---------------------------------------------------------------------------------------
#  The platform. OpenWiFiLink's own project builds for one of three:
#   - ESP-IDF, when ESP_PLATFORM is set (idf.py and the ESP-IDF VS Code extension set it):
#     the ESP-IDF example OWLINK_EXAMPLE, as its folder (examples/esp-idf/<example>) builds
#     it. An ESP-IDF project is one application, so it is one example per build.
#   - The Pico SDK, when PICO_BOARD is set (pico_w, pico2_w): the Pico example
#     OWLINK_PICO_EXAMPLE (examples/pico/<example>).
#   - Otherwise the host: the owlink library and the tests, under ctest.
#  A project that adds OpenWiFiLink with add_subdirectory() gets the library, whatever it
#  builds for.
# ---------------------------------------------------------------------------------------
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  if(ESP_PLATFORM)
    cmake_minimum_required(VERSION 3.22)
    # No default: a build of another kind (desktop, Pico) that ESP-IDF's tools run stops here
    # instead of turning into an ESP-IDF build of some example.
    set(OWLINK_ESP_IDF_EXAMPLES basic provisioning)
    set(OWLINK_EXAMPLE "" CACHE STRING "The ESP-IDF example to build")
    set_property(CACHE OWLINK_EXAMPLE PROPERTY STRINGS ${OWLINK_ESP_IDF_EXAMPLES})
    if(NOT OWLINK_EXAMPLE IN_LIST OWLINK_ESP_IDF_EXAMPLES)
      message(FATAL_ERROR "OWLINK_EXAMPLE is \"${OWLINK_EXAMPLE}\": an ESP-IDF build of "
                          "OpenWiFiLink's folder is one of its ESP-IDF examples, chosen by its "
                          "preset (idf.py --preset esp-idf; in the ESP-IDF extension, ESP-IDF: "
                          "Select Project Configuration). ${CMAKE_BINARY_DIR} is now an ESP-IDF "
                          "build directory: if it is meant for another platform, delete it.")
    endif()
    if(NOT DEFINED ENV{IDF_PATH})
      message(FATAL_ERROR "IDF_PATH is not set: build the ESP-IDF examples in ESP-IDF's "
                          "environment (idf.py, the ESP-IDF extension, or a shell that ran "
                          "ESP-IDF's export script)")
    endif()
    if(NOT EXISTS ${OWLINK_RTOSAL_DIR}/CMakeLists.txt)
      message(FATAL_ERROR "No OpenRTOSAL in ${OWLINK_RTOSAL_DIR}: run \"git submodule update "
                          "--init lib/OpenRTOSAL\", or give another copy in OWLINK_RTOSAL_DIR "
                          "(its folder named OpenRTOSAL: ESP-IDF names the component after it)")
    endif()
    include($ENV{IDF_PATH}/tools/cmake/project.cmake)
    # OpenWiFiLink's component, OpenRTOSAL's (the example's lock and wake), and the example's
    # main component
    set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/ports/esp_idf/owlink
                             ${OWLINK_RTOSAL_DIR}
                             ${CMAKE_CURRENT_SOURCE_DIR}/examples/esp-idf/${OWLINK_EXAMPLE}/main)
    # "Trim" the build: main, and what it needs.
    idf_build_set_property(MINIMAL_BUILD ON)
    project(owlink_${OWLINK_EXAMPLE})
    return()
  elseif(PICO_BOARD)
    # basic: bare metal, lwIP in the background. freertos: under FreeRTOS (the presets
    # pico-w-freertos and pico2-w-freertos; the kernel is the submodule lib/FreeRTOS-Kernel).
    # storage: the store on the board's flash, bare metal and under FreeRTOS (pico-w-storage,
    # pico2-w-storage). provisioning: the setup page and Improv (pico-w-provisioning,
    # pico2-w-provisioning).
    set(OWLINK_PICO_EXAMPLES basic freertos storage provisioning)
    set(OWLINK_PICO_EXAMPLE basic CACHE STRING "The Pico example to build")
    set_property(CACHE OWLINK_PICO_EXAMPLE PROPERTY STRINGS ${OWLINK_PICO_EXAMPLES})
    if(NOT OWLINK_PICO_EXAMPLE IN_LIST OWLINK_PICO_EXAMPLES)
      message(FATAL_ERROR "OWLINK_PICO_EXAMPLE is \"${OWLINK_PICO_EXAMPLE}\": one of "
                          "${OWLINK_PICO_EXAMPLES} (examples/pico/<example>)")
    endif()
    # The Pico SDK of PICO_SDK_PATH (the environment's or -D), or else the SDK, toolchain and
    # picotool the Pico VS Code extension installs. Chosen at the first configure and kept,
    # since the SDK caches PICO_SDK_PATH itself.
    if(NOT DEFINED CACHE{OWLINK_PICO_VSCODE_SDK})
      if(PICO_SDK_PATH OR DEFINED ENV{PICO_SDK_PATH})
        set(OWLINK_PICO_VSCODE_SDK_DEFAULT OFF)
      else()
        set(OWLINK_PICO_VSCODE_SDK_DEFAULT ON)
      endif()
      set(OWLINK_PICO_VSCODE_SDK ${OWLINK_PICO_VSCODE_SDK_DEFAULT} CACHE BOOL
          "Build with the Pico SDK, toolchain and picotool of the Raspberry Pi Pico VS Code extension")
    endif()
    if(OWLINK_PICO_VSCODE_SDK)
      include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/pico_vscode.cmake)
    endif()
    # Pull in the Raspberry Pi Pico SDK (must be before project)
    include(${CMAKE_CURRENT_SOURCE_DIR}/examples/pico/basic/pico_sdk_import.cmake)
    project(OpenWiFiLink VERSION ${OWLINK_VERSION} LANGUAGES C CXX ASM)
    add_subdirectory(examples/pico/${OWLINK_PICO_EXAMPLE})
    return()
  endif()
endif()

project(OpenWiFiLink VERSION ${OWLINK_VERSION} LANGUAGES C)

# Tests only when OpenWiFiLink is the project being built: a project that adds it with
# add_subdirectory() gets the library and nothing else.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(OWLINK_TOP_LEVEL ON)
else()
  set(OWLINK_TOP_LEVEL OFF)
endif()

option(OWLINK_BUILD_TESTS "Build OpenWiFiLink's tests" ${OWLINK_TOP_LEVEL})
option(OWLINK_SANITIZE
       "Build everything with AddressSanitizer and UndefinedBehaviorSanitizer (GCC, Clang)" OFF)

# Sanitizers (CMakePresets.json: sanitize): every target, the library included. A finding
# stops the program, so the test that met it fails.
if(OWLINK_SANITIZE)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "OWLINK_SANITIZE needs GCC or Clang: the sanitize preset, on Linux, "
                        "macOS or WSL")
  endif()
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all
                      -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------------------
#  The library: the state machine, the driver-reading rules and the status lines, the store
#  and the provisioning handler's portable part. The ports are built by their platforms
#  (ports/pico_w, ports/esp_idf/owlink, Arduino's src/).
# ---------------------------------------------------------------------------------------
# owlink_core: the sources no build-wide switch changes; owlink: the store, the handler and
# the web server on top of it (what applications link).
set(OWLINK_CORE_SOURCES
  src/owlink.c
  src/owlink_health.c
  src/owlink_history.c
  src/owlink_inet.c
  src/owlink_map.c
  src/owlink_radio.c
  src/owlink_roam.c
  src/owlink_scan.c
  src/owlink_select.c
  src/owlink_status.c
  src/extensions/provisioning/owlink_dhcpd.c
  src/extensions/provisioning/owlink_improv.c
  src/extensions/provisioning/serial/owlink_ring.c)
set(OWLINK_SWITCHED_SOURCES
  src/extensions/storage/owlink_store.c
  src/extensions/provisioning/owlink_prov.c
  src/extensions/provisioning/owlink_web.c)

# The full warning set, as errors, only in OpenWiFiLink's own build: a project that adds it
# keeps its own flags.
function(owlink_strict target)
  set_target_properties(${target} PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
  if(OWLINK_TOP_LEVEL)
    if(MSVC)
      target_compile_options(${target} PRIVATE /W4 /WX)
    else()
      target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion
                                               -Wundef -Wstrict-prototypes -Wmissing-prototypes
                                               -Werror)
    endif()
  endif()
endfunction()

add_library(owlink_core STATIC ${OWLINK_CORE_SOURCES})
target_include_directories(owlink_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
owlink_strict(owlink_core)
add_library(owlink STATIC ${OWLINK_SWITCHED_SOURCES})
add_library(OpenWiFiLink::owlink ALIAS owlink)
target_link_libraries(owlink PUBLIC owlink_core)
owlink_strict(owlink)

# The build-wide switches (docs/provisioning.md#the-switches): given to every file that uses
# the library, and only when set; empty keeps the headers' defaults, the same in every file.
set(OWLINK_PROV_FIELDS_MAX "" CACHE STRING "The setup page's most fields, 0 to 6 (empty: 6)")
set(OWLINK_PROV_NETWORK_EDIT "" CACHE STRING
    "The saved networks' buttons, 1 or 0 (empty: 1)")
set(OWLINK_STORE_NETWORKS_MAX "" CACHE STRING "The store's most networks, 1 to 8 (empty: 4)")
foreach(sw OWLINK_PROV_FIELDS_MAX OWLINK_PROV_NETWORK_EDIT OWLINK_STORE_NETWORKS_MAX)
  if(NOT "${${sw}}" STREQUAL "")
    target_compile_definitions(owlink PUBLIC ${sw}=${${sw}})
  endif()
endforeach()

# OpenRTOSAL (OWLINK_RTOSAL_DIR): INTERFACE libraries rtosal_<name> for the applications,
# and the host's (pthread or Win32) for the threaded test. Optional: without it there is no
# threaded test.
if(EXISTS ${OWLINK_RTOSAL_DIR}/CMakeLists.txt)
  add_subdirectory(${OWLINK_RTOSAL_DIR} rtosal)
else()
  message(STATUS "OpenWiFiLink: no OpenRTOSAL in ${OWLINK_RTOSAL_DIR} (git submodule update "
                 "--init lib/OpenRTOSAL), so no threaded test")
endif()

# ---------------------------------------------------------------------------------------
#  Tests (CMakePresets.json: desktop, sanitize; ctest --preset desktop). The C suite, and the
#  MicroPython twin's suite under CPython and, when it is on the PATH, MicroPython's unix port.
#  The Python tests run in tests/ of the source tree: test_owlink.py finds micropython/ from
#  there. -B keeps CPython from writing micropython/__pycache__.
# ---------------------------------------------------------------------------------------
if(OWLINK_BUILD_TESTS)
  enable_testing()

  add_executable(test_owlink tests/test_owlink.c)
  target_link_libraries(test_owlink PRIVATE owlink)
  set_target_properties(test_owlink PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
  if(MSVC)
    target_compile_options(test_owlink PRIVATE /W4 /WX)
  else()
    target_compile_options(test_owlink PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME test_owlink COMMAND test_owlink)

  # A variant's switched sources, built with the library's warnings and the variant's switches,
  # for a test that links them with owlink_core only (so no object has other sizes).
  function(owlink_variant name)
    add_library(${name} OBJECT ${OWLINK_SWITCHED_SOURCES})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(${name} PRIVATE ${ARGN})
    owlink_strict(${name})
  endfunction()

  # The store (K01 to K11) on a RAM fake backend: at the default limit, and at 2 and 8.
  add_executable(test_owlink_store tests/test_owlink_store.c)
  target_link_libraries(test_owlink_store PRIVATE owlink)
  set_target_properties(test_owlink_store PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
  if(MSVC)
    target_compile_options(test_owlink_store PRIVATE /W4 /WX)
  else()
    target_compile_options(test_owlink_store PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME test_owlink_store COMMAND test_owlink_store)
  foreach(n 2 8)
    owlink_variant(owlink_store_${n} OWLINK_STORE_NETWORKS_MAX=${n})
    add_executable(test_owlink_store_${n} tests/test_owlink_store.c
                   $<TARGET_OBJECTS:owlink_store_${n}>)
    target_compile_definitions(test_owlink_store_${n} PRIVATE OWLINK_STORE_NETWORKS_MAX=${n})
    target_link_libraries(test_owlink_store_${n} PRIVATE owlink_core)
    set_target_properties(test_owlink_store_${n} PROPERTIES
      C_STANDARD 99
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(test_owlink_store_${n} PRIVATE /W4 /WX)
    else()
      target_compile_options(test_owlink_store_${n} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME test_owlink_store_${n} COMMAND test_owlink_store_${n})
  endforeach()

  # Provisioning (V01 to V11) with the real manager on fakes, and the ring under two threads:
  # Win32 threads on Windows, else pthreads.
  add_executable(test_owlink_prov tests/test_owlink_prov.c)
  target_link_libraries(test_owlink_prov PRIVATE owlink)
  # The same suite with OWLINK_DEBUG_PROV_TRACE on: it builds, passes, and traces.
  add_executable(test_owlink_prov_trace tests/test_owlink_prov.c
                 src/extensions/provisioning/owlink_prov.c)
  target_compile_definitions(test_owlink_prov_trace PRIVATE OWLINK_DEBUG_PROV_TRACE=1)
  target_link_libraries(test_owlink_prov_trace PRIVATE owlink)
  # V15 (no fields, no editing, 2 networks) and V16 (the UNO R4 WiFi's defaults: 2 networks,
  # editing, no fields): the same suite, each running its own test.
  owlink_variant(owlink_small OWLINK_PROV_FIELDS_MAX=0 OWLINK_PROV_NETWORK_EDIT=0
                 OWLINK_STORE_NETWORKS_MAX=2)
  add_executable(test_owlink_prov_small tests/test_owlink_prov.c $<TARGET_OBJECTS:owlink_small>)
  target_compile_definitions(test_owlink_prov_small PRIVATE OWLINK_PROV_FIELDS_MAX=0
                             OWLINK_PROV_NETWORK_EDIT=0 OWLINK_STORE_NETWORKS_MAX=2
                             OWLINK_TEST_VARIANT=15)
  target_link_libraries(test_owlink_prov_small PRIVATE owlink_core)
  owlink_variant(owlink_unor4 OWLINK_PROV_FIELDS_MAX=0 OWLINK_STORE_NETWORKS_MAX=2)
  add_executable(test_owlink_prov_unor4 tests/test_owlink_prov.c $<TARGET_OBJECTS:owlink_unor4>)
  target_compile_definitions(test_owlink_prov_unor4 PRIVATE OWLINK_PROV_FIELDS_MAX=0
                             OWLINK_STORE_NETWORKS_MAX=2 OWLINK_TEST_VARIANT=16)
  target_link_libraries(test_owlink_prov_unor4 PRIVATE owlink_core)
  add_executable(test_owlink_ring tests/test_owlink_ring.c)
  target_link_libraries(test_owlink_ring PRIVATE owlink)
  if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(test_owlink_ring PRIVATE Threads::Threads)
  endif()
  foreach(t test_owlink_prov test_owlink_prov_trace test_owlink_prov_small test_owlink_prov_unor4
            test_owlink_ring)
    set_target_properties(${t} PROPERTIES
      C_STANDARD 99
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(${t} PRIVATE /W4 /WX)
    else()
      target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME ${t} COMMAND ${t})
  endforeach()
  set_tests_properties(test_owlink_ring PROPERTIES TIMEOUT 120)
  set_tests_properties(test_owlink_prov_trace PROPERTIES
    PASS_REGULAR_EXPRESSION "PROV web 0: GET / host=192\\.168\\.4\\.1 -> setup"
    FAIL_REGULAR_EXPRESSION "FAIL")

  # The core under real threads, through the host's OpenRTOSAL adapter: Win32 on Windows
  # (MinGW included, whose posix thread model has pthreads too), else pthreads. The choice
  # reads the targets: FindThreads' variables live in OpenRTOSAL's scope.
  if(TARGET rtosal_win32)
    set(OWLINK_THREADS_EXTENSION rtosal_win32)
  elseif(TARGET rtosal_pthread)
    set(OWLINK_THREADS_EXTENSION rtosal_pthread)
  else()
    set(OWLINK_THREADS_EXTENSION "")
    message(STATUS "OpenWiFiLink: no host adapter (Win32 or pthreads), so no threaded test")
  endif()
  if(OWLINK_THREADS_EXTENSION)
    add_executable(test_owlink_threads tests/test_owlink_threads.c)
    target_link_libraries(test_owlink_threads PRIVATE owlink ${OWLINK_THREADS_EXTENSION})
    set_target_properties(test_owlink_threads PROPERTIES
      C_STANDARD 99
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(test_owlink_threads PRIVATE /W4 /WX)
    else()
      target_compile_options(test_owlink_threads PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME test_owlink_threads COMMAND test_owlink_threads)
    set_tests_properties(test_owlink_threads PROPERTIES TIMEOUT 120)
  endif()

  # The cyw43 ports' lwIP probe modules against lwIP's own headers and a fake of its calls
  # (L01): lwIP from OWLINK_LWIP_DIR, else the Pico SDK's (PICO_SDK_PATH, else the VS Code
  # extension's, as cmake/pico_vscode.cmake finds it). OWLINK_REQUIRE_L01 (the gate scripts)
  # makes a missing lwIP an error instead of a skipped test.
  option(OWLINK_REQUIRE_L01 "Fail when lwIP's headers aren't found for the L01 test" OFF)
  if(NOT OWLINK_LWIP_DIR)
    if(DEFINED ENV{PICO_SDK_PATH})
      set(OWLINK_LWIP_DIR "$ENV{PICO_SDK_PATH}/lib/lwip")
    elseif(DEFINED ENV{USERPROFILE})
      file(TO_CMAKE_PATH "$ENV{USERPROFILE}/.pico-sdk/sdk/2.3.0/lib/lwip" OWLINK_LWIP_DIR)
    else()
      set(OWLINK_LWIP_DIR "$ENV{HOME}/.pico-sdk/sdk/2.3.0/lib/lwip")
    endif()
  endif()
  if(EXISTS "${OWLINK_LWIP_DIR}/src/include/lwip/tcp.h")
    add_executable(test_owlink_lwip tests/test_owlink_lwip.c src/probes/lwip/owlink_lwip_dns.c
                                    src/probes/lwip/owlink_lwip_http.c src/owlink_map.c)
    target_include_directories(test_owlink_lwip PRIVATE src tests/lwip_host
                                                        "${OWLINK_LWIP_DIR}/src/include")
    target_compile_definitions(test_owlink_lwip PRIVATE OWLINK_LWIP_DNS=1 OWLINK_LWIP_HTTP=1)
    set_target_properties(test_owlink_lwip PROPERTIES
      C_STANDARD 99
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(test_owlink_lwip PRIVATE /W4 /WX)
    else()
      target_compile_options(test_owlink_lwip PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME test_owlink_lwip COMMAND test_owlink_lwip)
    # L02: the setup page's lwIP interface on the same footing.
    add_executable(test_owlink_prov_lwip tests/test_owlink_prov_lwip.c
                                         src/extensions/provisioning/lwip/owlink_prov_lwip.c)
    target_include_directories(test_owlink_prov_lwip PRIVATE src tests/lwip_host
                                                             "${OWLINK_LWIP_DIR}/src/include")
    target_compile_definitions(test_owlink_prov_lwip PRIVATE OWLINK_PROV_LWIP=1)
    set_target_properties(test_owlink_prov_lwip PROPERTIES
      C_STANDARD 99
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(test_owlink_prov_lwip PRIVATE /W4 /WX)
    else()
      target_compile_options(test_owlink_prov_lwip PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME test_owlink_prov_lwip COMMAND test_owlink_prov_lwip)
    message(STATUS "OpenWiFiLink: L01 and L02 run against lwIP in ${OWLINK_LWIP_DIR}")
  elseif(OWLINK_REQUIRE_L01)
    message(FATAL_ERROR "OpenWiFiLink: no lwIP in ${OWLINK_LWIP_DIR} for L01: give it in "
                        "OWLINK_LWIP_DIR")
  else()
    message(STATUS "OpenWiFiLink: no lwIP in ${OWLINK_LWIP_DIR}, so no L01 test")
  endif()

  # The ESP32 ports' socket probe modules on this host's sockets (N01, N02) and the setup
  # page's sockets interface (N03): POSIX only (MinGW and MSVC have no fcntl()). The HTTP
  # module is built with send renamed, for the test's wrapper.
  if(UNIX)
    add_library(owlink_sockets_http OBJECT src/probes/esp_idf/owlink_esp_idf_http.c)
    target_include_directories(owlink_sockets_http PRIVATE src)
    target_compile_definitions(owlink_sockets_http PRIVATE OWLINK_SOCKET_HOST_TEST
                                                           send=owlink_test_send)
    add_executable(test_owlink_sockets tests/test_owlink_sockets.c
                                       src/probes/esp_idf/owlink_esp_idf_dns.c src/owlink_map.c
                                       $<TARGET_OBJECTS:owlink_sockets_http>)
    target_include_directories(test_owlink_sockets PRIVATE src)
    target_compile_definitions(test_owlink_sockets PRIVATE OWLINK_SOCKET_HOST_TEST)
    foreach(t owlink_sockets_http test_owlink_sockets)
      set_target_properties(${t} PROPERTIES
        C_STANDARD 99
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF)
      target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endforeach()
    add_test(NAME test_owlink_sockets COMMAND test_owlink_sockets)
    # N03: the setup page's sockets interface, real sockets on high ports.
    add_executable(test_owlink_prov_sockets tests/test_owlink_prov_sockets.c
                   src/extensions/provisioning/esp_idf/owlink_prov_sockets.c)
    target_include_directories(test_owlink_prov_sockets PRIVATE src)
    target_compile_definitions(test_owlink_prov_sockets PRIVATE OWLINK_SOCKET_HOST_TEST)
    set_target_properties(test_owlink_prov_sockets PROPERTIES
      C_STANDARD 99
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF)
    target_compile_options(test_owlink_prov_sockets PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME test_owlink_prov_sockets COMMAND test_owlink_prov_sockets)
  endif()

  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME test_owlink_py
             COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_owlink.py
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  else()
    message(STATUS "OpenWiFiLink: no Python 3 found, so ctest skips the MicroPython twin's tests")
  endif()

  find_program(OWLINK_MICROPYTHON micropython)
  if(OWLINK_MICROPYTHON)
    add_test(NAME test_owlink_micropython
             COMMAND ${OWLINK_MICROPYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_owlink.py
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  endif()
endif()
