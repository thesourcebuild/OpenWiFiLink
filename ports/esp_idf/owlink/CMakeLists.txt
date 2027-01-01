# ESP-IDF component `owlink` (a project adds this folder through EXTRA_COMPONENT_DIRS):
# the core, the port rules, the status lines, the ESP-IDF port, the store with its NVS
# backend (src/extensions/storage), and provisioning with its ESP-IDF port
# (src/extensions/provisioning). The lock and the wake come
# from OpenRTOSAL's own component (lib/OpenRTOSAL; REQUIRES OpenRTOSAL in the component that
# uses them). The component is this
# folder, named after it, which holds only this file: ESP-IDF counts every file under a
# component's folder as the component's, so the other ports, the tests and the examples stay
# out of it.
idf_component_register(SRCS "../../../src/owlink.c"
                            "../../../src/owlink_health.c"
                            "../../../src/owlink_history.c"
                            "../../../src/owlink_inet.c"
                            "../../../src/owlink_map.c"
                            "../../../src/owlink_radio.c"
                            "../../../src/owlink_roam.c"
                            "../../../src/owlink_scan.c"
                            "../../../src/owlink_select.c"
                            "../../../src/owlink_status.c"
                            "../../../src/extensions/storage/owlink_store.c"
                            "../../../src/extensions/storage/esp_idf/owlink_store_nvs.c"
                            "../../../src/extensions/provisioning/owlink_dhcpd.c"
                            "../../../src/extensions/provisioning/owlink_improv.c"
                            "../../../src/extensions/provisioning/owlink_prov.c"
                            "../../../src/extensions/provisioning/owlink_web.c"
                            "../../../src/extensions/provisioning/serial/owlink_ring.c"
                            "../../../src/extensions/provisioning/esp_idf/owlink_prov_esp_idf.c"
                            "../../../src/extensions/provisioning/esp_idf/owlink_prov_sockets.c"
                            "../../../src/probes/esp_idf/owlink_esp_idf_dns.c"
                            "../../../src/probes/esp_idf/owlink_esp_idf_http.c"
                            "../../../src/probes/esp_idf/owlink_esp_idf_ping.c"
                            "../owlink_esp_idf.c"
                            "../owlink_esp_idf_radio.c"
                            "../owlink_esp_idf_scan.c"
                       INCLUDE_DIRS "../../../src" ".."
                       REQUIRES esp_wifi esp_netif esp_event
                       # esp_timer_get_time(): only a private requirement of esp_wifi;
                       # esp_ping (the health probe) is lwIP's; nvs_flash for the store's NVS
                       # backend
                       # esp_driver_uart / esp_driver_usb_serial_jtag: Improv's serial port
                       PRIV_REQUIRES esp_timer lwip nvs_flash esp_driver_uart
                                     esp_driver_usb_serial_jtag)
# The build-wide switches (docs/provisioning.md#the-switches), given only when set: a project
# passes them as cache variables (idf.py -DOWLINK_STORE_NETWORKS_MAX=2 ...); empty or unset
# keeps the headers' defaults, the same in every file.
foreach(sw OWLINK_PROV_FIELDS_MAX OWLINK_PROV_NETWORK_EDIT OWLINK_STORE_NETWORKS_MAX)
  if(DEFINED ${sw} AND NOT "${${sw}}" STREQUAL "")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC ${sw}=${${sw}})
  endif()
endforeach()
