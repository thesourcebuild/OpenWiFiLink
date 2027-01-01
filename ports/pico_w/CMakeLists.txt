# Pico SDK: the INTERFACE library owlink_pico_w (the core, the port rules, the status
# lines and the Pico W port). In an application's CMakeLists.txt, after pico_sdk_init():
#
#   add_subdirectory(<path to OpenWiFiLink>/ports/pico_w owlink)
#   target_link_libraries(my_app pico_stdlib pico_cyw43_arch_lwip_threadsafe_background
#                         owlink_pico_w)
#
# The application picks the cyw43 architecture library and provides its lwipopts.h: bare
# metal, pico_cyw43_arch_lwip_threadsafe_background (examples/pico/basic); under FreeRTOS,
# pico_cyw43_arch_lwip_sys_freertos with a kernel library such as FreeRTOS-Kernel-Heap4, and
# the lock and the wake from OpenRTOSAL: add_subdirectory(<OpenWiFiLink>/lib/OpenRTOSAL
# rtosal), then link rtosal_freertos (examples/pico/freertos).
add_library(owlink_pico_w INTERFACE)

target_sources(owlink_pico_w INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_health.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_history.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_inet.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_map.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_radio.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_roam.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_scan.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_select.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/owlink_status.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/probes/lwip/owlink_lwip_dns.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/probes/lwip/owlink_lwip_http.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/probes/lwip/owlink_lwip_icmp.c
        ${CMAKE_CURRENT_LIST_DIR}/owlink_pico_w.c
        ${CMAKE_CURRENT_LIST_DIR}/owlink_pico_w_radio.c
        ${CMAKE_CURRENT_LIST_DIR}/owlink_pico_w_scan.c
        )

target_include_directories(owlink_pico_w INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/../../src
        ${CMAKE_CURRENT_LIST_DIR}
        )

# The health probe over lwIP's raw API (built with LWIP_RAW and LWIP_ICMP), and the internet
# probes over its UDP and TCP (LWIP_UDP; HTTP also LWIP_TCP), each when the application's
# lwipopts.h has those (src/probes/lwip/).
target_compile_definitions(owlink_pico_w INTERFACE OWLINK_LWIP_ICMP=1 OWLINK_LWIP_DNS=1
                                                   OWLINK_LWIP_HTTP=1)

# rand32 = get_rand_32()
target_link_libraries(owlink_pico_w INTERFACE pico_rand)

# The store on the board's flash (src/extensions/storage): link owlink_store_pico beside
# owlink_pico_w. hardware_flash is linked here, not left to arrive through the cyw43 driver.
# The region and the FreeRTOS settings: docs/storage.md#pico-sdk
add_library(owlink_store_pico INTERFACE)

target_sources(owlink_store_pico INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/storage/owlink_store.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/storage/pico_sdk/owlink_store_pico_flash.c
        )

target_include_directories(owlink_store_pico INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../../src)

target_compile_definitions(owlink_store_pico INTERFACE OWLINK_STORE_PICO_FLASH=1)

target_link_libraries(owlink_store_pico INTERFACE pico_flash hardware_flash)

# Provisioning (src/extensions/provisioning): link owlink_prov_pico beside owlink_pico_w. The
# handler, the store it saves through, the setup page over lwIP's raw API, the handler's DHCP
# server, Improv over USB stdio and the RP2040/RP2350 UART driver. The application's lwipopts.h
# needs LWIP_TCP and LWIP_UDP; USB stdio needs CFG_TUD_CDC_TX_BUFSIZE of 256 or more.
# docs/provisioning.md#pico-sdk
add_library(owlink_prov_pico INTERFACE)

target_sources(owlink_prov_pico INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/storage/owlink_store.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/owlink_dhcpd.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/owlink_improv.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/owlink_prov.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/owlink_web.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/lwip/owlink_prov_lwip.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/pico_sdk/owlink_prov_pico.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/serial/owlink_ring.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/extensions/provisioning/serial/owlink_prov_uart_rp2.c
        )

target_include_directories(owlink_prov_pico INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../../src)

target_compile_definitions(owlink_prov_pico INTERFACE OWLINK_PROV_PICO=1 OWLINK_PROV_LWIP=1
                                                      OWLINK_PROV_UART_RP2=1)

target_link_libraries(owlink_prov_pico INTERFACE hardware_uart hardware_sync hardware_irq
                                                 hardware_gpio)
