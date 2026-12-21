/**
 * @file owlink_esp_idf.h
 * @brief OpenWiFiLink port for ESP-IDF (FreeRTOS, esp_wifi station).
 *
 * Setup: owlink_esp_idf_create_sta_netif() instead of esp_netif_create_default_wifi_sta(),
 * then owlink_esp_idf_port() right after esp_wifi_init(). The manager runs in a task that
 * the port's wake hook (owlink_esp_idf_set_wake()) wakes on a Wi-Fi or IP event. The port
 * never takes the manager's lock (owlink_set_lock()); the Wi-Fi configuration stays in RAM. The
 * events, what blocks and the limits: docs/ports.md#esp-idf.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ESP_IDF_H
#define OWLINK_ESP_IDF_H

#include <stdbool.h>
#include "esp_netif.h"
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Register the port's event handler, then create and return the default station netif (NULL
 *  on failure, logged). When to call it: docs/ports.md#owlink_esp_idf_create_sta_netif */
esp_netif_t *owlink_esp_idf_create_sta_netif(void);

/** Fill @p port and keep the Wi-Fi configuration in RAM; after esp_wifi_init(), before
 *  esp_wifi_set_mode(). Failures are logged; results: docs/ports.md#owlink_esp_idf_port */
owlink_result_t owlink_esp_idf_port(owlink_port_t *port);

/** Call @p fn(@p arg) in ESP-IDF's event-loop task on each station Wi-Fi or IP event (NULL
 *  @p fn: no more); it must return at once. Any task. docs/ports.md#owlink_esp_idf_set_wake */
void owlink_esp_idf_set_wake(owlink_wake_fn_t fn, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_H */
