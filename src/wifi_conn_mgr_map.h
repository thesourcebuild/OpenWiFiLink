/**
 * @file wifi_conn_mgr_map.h
 * @brief The ports' rules as pure functions, with no platform headers, so the host tests
 *        run the code the ports use: the platform code mappings, the ESP32 link record,
 *        the cyw43 join tracker and the UNO R4 status read.
 *
 * The numbers are the platforms' own; each port checks at compile time that its SDK's
 * names still have them (see README.md).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIFI_CONN_MGR_MAP_H
#define WIFI_CONN_MGR_MAP_H

#include <stdbool.h>
#include <stdint.h>
#include "wifi_conn_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ESP-IDF disconnect reasons (wifi_err_reason_t), as used by the ESP-IDF and Arduino ESP32
 * ports. */
#define WIFI_CONN_MGR_ESP_REASON_ASSOC_LEAVE                   8U
#define WIFI_CONN_MGR_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT        15U
#define WIFI_CONN_MGR_ESP_REASON_BEACON_TIMEOUT                200U
#define WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND                   201U
#define WIFI_CONN_MGR_ESP_REASON_AUTH_FAIL                     202U
#define WIFI_CONN_MGR_ESP_REASON_ASSOC_FAIL                    203U
#define WIFI_CONN_MGR_ESP_REASON_HANDSHAKE_TIMEOUT             204U
#define WIFI_CONN_MGR_ESP_REASON_CONNECTION_FAIL               205U
#define WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC  210U
#define WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE       211U
#define WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_RSSI           212U

/* cyw43 link codes (CYW43_LINK_*), as used by the Pico SDK and arduino-pico ports. */
#define WIFI_CONN_MGR_CYW43_LINK_BADAUTH (-3)
#define WIFI_CONN_MGR_CYW43_LINK_NONET   (-2)
#define WIFI_CONN_MGR_CYW43_LINK_FAIL    (-1)
#define WIFI_CONN_MGR_CYW43_LINK_DOWN    0
#define WIFI_CONN_MGR_CYW43_LINK_JOIN    1
#define WIFI_CONN_MGR_CYW43_LINK_NOIP    2
#define WIFI_CONN_MGR_CYW43_LINK_UP      3

/* Arduino wl_status_t values (WL_*), as used by the UNO R4 port. */
#define WIFI_CONN_MGR_WL_IDLE_STATUS     0
#define WIFI_CONN_MGR_WL_NO_SSID_AVAIL   1
#define WIFI_CONN_MGR_WL_SCAN_COMPLETED  2
#define WIFI_CONN_MGR_WL_CONNECTED       3
#define WIFI_CONN_MGR_WL_CONNECT_FAILED  4
#define WIFI_CONN_MGR_WL_CONNECTION_LOST 5
#define WIFI_CONN_MGR_WL_DISCONNECTED    6
#define WIFI_CONN_MGR_WL_NO_MODULE       255

/** An ESP-IDF disconnect reason as a link reading: 8 (our own leave) is DOWN, the others
 *  FAILED with the table's reason (reasons not in the table are LINK_LOST). */
void wifi_conn_mgr_map_esp_reason(uint32_t reason, wifi_conn_mgr_link_status_t *out);

/**
 * The ESP32 link record: what the event handlers saw, kept under the port's spinlock.
 * Rules: an 8 never replaces a kept failure (only the port's own join() / leave() clear
 * it); while OFF only STA_START changes anything; UP needs an association and an address.
 */
typedef struct
{
  bool started;
  bool associated;
  bool failure_kept;
  uint32_t reason;
} wifi_conn_mgr_esp_record_t;

void wifi_conn_mgr_esp_record_init(wifi_conn_mgr_esp_record_t *rec);    /* OFF */
void wifi_conn_mgr_esp_on_start(wifi_conn_mgr_esp_record_t *rec);       /* STA_START */
void wifi_conn_mgr_esp_on_stop(wifi_conn_mgr_esp_record_t *rec);        /* STA_STOP */
void wifi_conn_mgr_esp_on_connected(wifi_conn_mgr_esp_record_t *rec);   /* STA_CONNECTED */
void wifi_conn_mgr_esp_on_disconnected(wifi_conn_mgr_esp_record_t *rec, uint32_t reason);
/** Before the port's own radio stop: OFF until the next STA_START. */
void wifi_conn_mgr_esp_mark_off(wifi_conn_mgr_esp_record_t *rec);
/** In the port's join() and leave(). */
void wifi_conn_mgr_esp_clear_failure(wifi_conn_mgr_esp_record_t *rec);
/** The link reading, with the address read live by the port. */
void wifi_conn_mgr_esp_link(const wifi_conn_mgr_esp_record_t *rec, bool has_address,
                            wifi_conn_mgr_link_status_t *out);

/**
 * The cyw43 join tracker. cyw43_wifi_join() sets the join state before it returns, but an
 * attempt can end back at 0 without a failure code staying visible (after a bad password
 * the driver disassociates). So from the port's own join() until UP, DOWN means the
 * attempt ended: FAILED with CONNECT_FAILED. After UP, DOWN is DOWN.
 */
typedef struct
{
  bool armed;
} wifi_conn_mgr_cyw43_join_t;

void wifi_conn_mgr_cyw43_arm(wifi_conn_mgr_cyw43_join_t *join);    /* the port's join() */
void wifi_conn_mgr_cyw43_disarm(wifi_conn_mgr_cyw43_join_t *join); /* leave(), restart */
/** A cyw43 link code as a link reading (codes outside -3..3 are DOWN). */
void wifi_conn_mgr_cyw43_link(wifi_conn_mgr_cyw43_join_t *join, int32_t code,
                              wifi_conn_mgr_link_status_t *out);

/**
 * A UNO R4 status (the bridge firmware's cached value) and the live address as a link
 * reading: 3 is UP with an address, NO_IP without; 1 AP_NOT_FOUND, 4 CONNECT_FAILED,
 * 5 LINK_LOST, 255 DRIVER_ERROR (all FAILED); 0, 6 and the rest are DOWN.
 */
void wifi_conn_mgr_wl_link(int32_t status, bool has_address, wifi_conn_mgr_link_status_t *out);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_CONN_MGR_MAP_H */
