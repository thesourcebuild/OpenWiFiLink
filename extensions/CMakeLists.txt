# OpenWiFiLink's RTOS extensions: one INTERFACE library per RTOS (owlink_rtos_<name>, alias
# OpenWiFiLink::rtos_<name>). INTERFACE, so the extension's source compiles in the
# application's own target, with its RTOS's include paths and configuration, and only when
# the application links it. Link it next to the core (owlink, owlink_pico_w, ...), which
# gives owlink.h. ESP-IDF doesn't use this file: its owlink component compiles the FreeRTOS
# extension itself.
#
# A project may reach this folder twice (through the repository's root and directly): the
# second time adds nothing.
if(TARGET owlink_rtos_freertos)
  return()
endif()

foreach(owlink_rtos freertos cmsis threadx zephyr)
  add_library(owlink_rtos_${owlink_rtos} INTERFACE)
  target_sources(owlink_rtos_${owlink_rtos} INTERFACE
                 ${CMAKE_CURRENT_LIST_DIR}/owlink_rtos_${owlink_rtos}.c)
  target_include_directories(owlink_rtos_${owlink_rtos} INTERFACE ${CMAKE_CURRENT_LIST_DIR})
  add_library(OpenWiFiLink::rtos_${owlink_rtos} ALIAS owlink_rtos_${owlink_rtos})
endforeach()

# The host's threads: only when building for the host itself (a cross build, such as the
# Pico SDK's, has neither).
if(NOT CMAKE_CROSSCOMPILING)
  # pthreads: where FindThreads found them (CMAKE_USE_PTHREADS_INIT; on MSVC Threads_FOUND
  # is true with Win32 threads, which aren't pthreads).
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads)
  if(CMAKE_USE_PTHREADS_INIT)
    add_library(owlink_rtos_pthread INTERFACE)
    target_sources(owlink_rtos_pthread INTERFACE ${CMAKE_CURRENT_LIST_DIR}/owlink_rtos_pthread.c)
    target_include_directories(owlink_rtos_pthread INTERFACE ${CMAKE_CURRENT_LIST_DIR})
    target_link_libraries(owlink_rtos_pthread INTERFACE Threads::Threads)
    add_library(OpenWiFiLink::rtos_pthread ALIAS owlink_rtos_pthread)
  endif()

  if(WIN32)
    add_library(owlink_rtos_win32 INTERFACE)
    target_sources(owlink_rtos_win32 INTERFACE ${CMAKE_CURRENT_LIST_DIR}/owlink_rtos_win32.c)
    target_include_directories(owlink_rtos_win32 INTERFACE ${CMAKE_CURRENT_LIST_DIR})
    add_library(OpenWiFiLink::rtos_win32 ALIAS owlink_rtos_win32)
  endif()
endif()
