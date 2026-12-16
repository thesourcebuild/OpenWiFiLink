# ESP-IDF component `wifi_conn_mgr` (a project adds this folder through EXTRA_COMPONENT_DIRS):
# the core, the port rules, the status lines and the ESP-IDF port. The component is this
# folder, named after it, which holds only this file: ESP-IDF counts every file under a
# component's folder as the component's, so the other ports, the tests and the examples stay
# out of it.
idf_component_register(SRCS "../../../src/wifi_conn_mgr.c"
                            "../../../src/wifi_conn_mgr_map.c"
                            "../../../src/wifi_conn_mgr_status.c"
                            "../wifi_conn_mgr_esp_idf.c"
                       INCLUDE_DIRS "../../../src" ".."
                       REQUIRES esp_wifi esp_netif esp_event
                       # esp_timer_get_time(): only a private requirement of esp_wifi
                       PRIV_REQUIRES esp_timer)
