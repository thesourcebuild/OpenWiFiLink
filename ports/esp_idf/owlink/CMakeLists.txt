# ESP-IDF component `owlink` (a project adds this folder through EXTRA_COMPONENT_DIRS):
# the core, the port rules, the status lines, the ESP-IDF port and the FreeRTOS extension
# (the manager's lock and the wake: extensions/owlink_rtos_freertos.h). Every component
# already requires freertos. The component is this
# folder, named after it, which holds only this file: ESP-IDF counts every file under a
# component's folder as the component's, so the other ports, the tests and the examples stay
# out of it.
idf_component_register(SRCS "../../../src/owlink.c"
                            "../../../src/owlink_map.c"
                            "../../../src/owlink_status.c"
                            "../owlink_esp_idf.c"
                            "../../../extensions/owlink_rtos_freertos.c"
                       INCLUDE_DIRS "../../../src" ".." "../../../extensions"
                       REQUIRES esp_wifi esp_netif esp_event
                       # esp_timer_get_time(): only a private requirement of esp_wifi
                       PRIV_REQUIRES esp_timer)
