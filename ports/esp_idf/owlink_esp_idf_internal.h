/**
 * @file owlink_esp_idf_internal.h
 * @brief Internal to the ESP-IDF port: what its setup (owlink_esp_idf.c), link
 *        (owlink_esp_idf_radio.c) and scan (owlink_esp_idf_scan.c) files share.
 *
 * owlink_esp_idf_mux guards the link record, the scan's state and the wake hook: the event
 * handlers run in the event-loop task, the port's calls in the manager's.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ESP_IDF_INTERNAL_H
#define OWLINK_ESP_IDF_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "owlink_map.h"
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The port's spinlock (see the file comment). */
extern portMUX_TYPE owlink_esp_idf_mux;
/** What the event handlers saw (owlink_map.c holds the rules), under owlink_esp_idf_mux. */
extern owlink_esp_record_t owlink_esp_idf_record;
/** The station netif (owlink_esp_idf_create_sta_netif()), NULL before it. */
extern esp_netif_t *owlink_esp_idf_netif;

/* owlink_esp_idf_radio.c: the port's link functions. */
bool owlink_esp_idf_join(void *ctx, const char *ssid, const char *password);
bool owlink_esp_idf_join_bssid(void *ctx, const char *ssid, const char *password,
                               const uint8_t bssid[6], uint8_t channel);
void owlink_esp_idf_leave(void *ctx);
void owlink_esp_idf_link_status(void *ctx, owlink_link_status_t *out);
void owlink_esp_idf_radio_restart(void *ctx);
uint32_t owlink_esp_idf_now_ms(void *ctx);
uint32_t owlink_esp_idf_rand32(void *ctx);
void owlink_esp_idf_info(void *ctx, owlink_info_t *out);

/* owlink_esp_idf_scan.c: the scan functions. */
bool owlink_esp_idf_scan_start(void *ctx);
owlink_scan_poll_t owlink_esp_idf_scan_poll(void *ctx);
bool owlink_esp_idf_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out);
/** Abandon a scan still running (leave(), join()). */
void owlink_esp_idf_scan_abandon(void);
/** WIFI_EVENT_SCAN_DONE, in the event-loop task, outside owlink_esp_idf_mux. */
void owlink_esp_idf_scan_done(const wifi_event_sta_scan_done_t *done);
/** At STA_START and STA_STOP, under owlink_esp_idf_mux: the scan counts start over. */
void owlink_esp_idf_scan_reset_locked(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_INTERNAL_H */
