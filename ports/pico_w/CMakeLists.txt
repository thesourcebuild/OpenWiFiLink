# Pico SDK: the INTERFACE library wifi_conn_mgr_pico_w (the core, the port rules, the status
# lines and the Pico W port). In an application's CMakeLists.txt, after pico_sdk_init():
#
#   add_subdirectory(<path to wifi_conn_mgr>/ports/pico_w wifi_conn_mgr)
#   target_link_libraries(my_app pico_stdlib pico_cyw43_arch_lwip_threadsafe_background
#                         wifi_conn_mgr_pico_w)
#
# The application picks the cyw43 architecture library (the port is built and tested with
# pico_cyw43_arch_lwip_threadsafe_background) and provides its lwipopts.h.
add_library(wifi_conn_mgr_pico_w INTERFACE)

target_sources(wifi_conn_mgr_pico_w INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/../../src/wifi_conn_mgr.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/wifi_conn_mgr_map.c
        ${CMAKE_CURRENT_LIST_DIR}/../../src/wifi_conn_mgr_status.c
        ${CMAKE_CURRENT_LIST_DIR}/wifi_conn_mgr_pico_w.c
        )

target_include_directories(wifi_conn_mgr_pico_w INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/../../src
        ${CMAKE_CURRENT_LIST_DIR}
        )

# rand32 = get_rand_32()
target_link_libraries(wifi_conn_mgr_pico_w INTERFACE pico_rand)
