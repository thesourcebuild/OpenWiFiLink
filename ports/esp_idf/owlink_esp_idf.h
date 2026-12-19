/**
 * @file owlink_esp_idf.h
 * @brief OpenWiFiLink port for ESP-IDF (FreeRTOS, esp_wifi station).
 *
 * The event handlers only record what they see, under a spinlock; the manager runs in its
 * own task, which blocks until the time owlink_poll() returns (at least one tick) or until
 * the port wakes it on a Wi-Fi or IP event (owlink_esp_idf_notify_task()). The manager's
 * lock is a FreeRTOS mutex. The Wi-Fi configuration is kept in RAM only
 * (esp_wifi_set_storage(WIFI_STORAGE_RAM)): no join writes NVS. Blocking: esp_wifi_stop()
 * and esp_wifi_start() in radio_restart(), in the manager's task only.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ESP_IDF_H
#define OWLINK_ESP_IDF_H

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
 * Wake @p task (xTaskNotifyGive()) on each of the station's Wi-Fi events (start, stop,
 * connected, disconnected) and IP events (got or lost its address); NULL for none. Give it
 * the task that runs owlink_poll(), which waits with ulTaskNotifyTake() instead of a fixed
 * sleep and calls owlink_wake() when woken, so it reacts to an event at once and otherwise
 * sleeps until the time owlink_poll() returns:
 *
 *   owlink_esp_idf_notify_task(xTaskGetCurrentTaskHandle());
 *   for (;;)
 *   {
 *     TickType_t ticks = pdMS_TO_TICKS(owlink_poll(&wifi));
 *     if (ulTaskNotifyTake(pdTRUE, (ticks == 0U) ? 1U : ticks) != 0U)
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * Safe from any task. The notification is the task's default one (index 0): a task that
 * also uses it for something else gives that up.
 */
void owlink_esp_idf_notify_task(TaskHandle_t task);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_H */
