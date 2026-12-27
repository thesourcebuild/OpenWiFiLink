# ESP-IDF component `owlink` (a project adds this folder through EXTRA_COMPONENT_DIRS):
# the core, the port rules, the status lines, the ESP-IDF port and the store with its NVS
# backend (src/extensions/storage). The lock and the wake come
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
                       PRIV_REQUIRES esp_timer lwip nvs_flash)
