idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_wifi esp_netif esp_event esp_timer esp_driver_gpio nvs_flash
                             owlink OpenRTOSAL)
