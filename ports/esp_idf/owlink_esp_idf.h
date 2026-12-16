/**
 * @file wifi_conn_mgr_esp_idf.h
 * @brief wifi_conn_mgr port for ESP-IDF (FreeRTOS, esp_wifi station).
 *
 * The event handlers only record what they see, under a spinlock; the manager runs in its
 * own task, which sleeps the time wifi_conn_mgr_poll() returns (at least one tick). The
 * manager's lock is a FreeRTOS mutex. The Wi-Fi configuration is kept in RAM only
 * (esp_wifi_set_storage(WIFI_STORAGE_RAM)): no join writes NVS. Blocking: esp_wifi_stop()
 * and esp_wifi_start() in radio_restart(), in the manager's task only.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIFI_CONN_MGR_ESP_IDF_H
#define WIFI_CONN_MGR_ESP_IDF_H

#include <stdbool.h>
#include "esp_netif.h"
#include "wifi_conn_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register the port's event handler, then create the default station netif
 * (esp_netif_create_default_wifi_sta()) and return it; NULL when a step failed (logged).
 * Call it instead of esp_netif_create_default_wifi_sta(), after esp_netif_init() and
 * esp_event_loop_create_default(). ESP-IDF runs an event's handlers in the order they were
 * registered, so the port records a disconnect before the netif's own handler clears the
 * address: a read in between can't see "associated, no address" (a false IP_LOST).
 */
esp_netif_t *wifi_conn_mgr_esp_idf_create_sta_netif(void);

/**
 * Fill @p port. Call after wifi_conn_mgr_esp_idf_create_sta_netif() and esp_wifi_init(), and
 * before esp_wifi_set_mode() / esp_wifi_start(): the RAM storage then keeps the mode out of
 * NVS too. Returns false when a step failed (logged), also when the port's netif wasn't
 * created.
 */
bool wifi_conn_mgr_esp_idf_port(wifi_conn_mgr_port_t *port);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_CONN_MGR_ESP_IDF_H */
