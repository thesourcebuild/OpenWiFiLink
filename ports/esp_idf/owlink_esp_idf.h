/**
 * @file owlink_esp_idf.h
 * @brief OpenWiFiLink port for ESP-IDF (FreeRTOS, esp_wifi station).
 *
 * The event handlers only record what they see, under a spinlock. The manager runs in a
 * task, which blocks until the time owlink_poll() returns or until the port's wake hook
 * (owlink_esp_idf_set_wake()) wakes it on a Wi-Fi or IP event. The port takes no lock of
 * its own: an application that uses the manager from more than one task sets one, with
 * OpenRTOSAL's FreeRTOS adapter (the component OpenRTOSAL, lib/OpenRTOSAL):
 * owlink_set_lock(&wifi, rtosal_freertos_lock, mutex). The Wi-Fi configuration is kept in RAM only
 * (esp_wifi_set_storage(WIFI_STORAGE_RAM)): no join writes NVS. Blocking: esp_wifi_stop()
 * and esp_wifi_start() in radio_restart(), in the manager's task only.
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

/**
 * Register the port's event handler, then create the default station netif
 * (esp_netif_create_default_wifi_sta()) and return it; NULL when a step failed (logged).
 * Call it instead of esp_netif_create_default_wifi_sta(), after esp_netif_init() and
 * esp_event_loop_create_default(). ESP-IDF runs an event's handlers in the order they were
 * registered, so the port records a disconnect before the netif's own handler clears the
 * address: a read in between can't see "associated, no address" (a false IP_LOST).
 */
esp_netif_t *owlink_esp_idf_create_sta_netif(void);

/**
 * Fill @p port. Call after owlink_esp_idf_create_sta_netif() and esp_wifi_init(), and
 * before esp_wifi_set_mode() / esp_wifi_start(): the RAM storage then keeps the mode out of
 * NVS too. Returns false when a step failed (logged), also when the port's netif wasn't
 * created.
 */
bool owlink_esp_idf_port(owlink_port_t *port);

/**
 * Call @p fn(@p arg) on each of the station's Wi-Fi events (start, stop, connected,
 * disconnected) and IP events (got or lost its address); NULL @p fn: no more calls. @p fn
 * runs in ESP-IDF's event-loop task, after the port's spinlock is released; it must return
 * at once and never block. With OpenRTOSAL's FreeRTOS adapter:
 *
 *   TaskHandle_t self = rtosal_freertos_wake_self();   // in the task that waits
 *
 *   if (self != NULL)
 *   {
 *     owlink_esp_idf_set_wake(rtosal_freertos_wake, self);
 *   }
 *   for (;;)
 *   {
 *     if (rtosal_freertos_wait(owlink_poll(&wifi)))
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * Any other signal works too (a queue, an event group). Safe from any task.
 */
void owlink_esp_idf_set_wake(owlink_wake_fn_t fn, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_H */
