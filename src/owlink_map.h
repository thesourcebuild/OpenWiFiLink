/**
 * @file owlink_map.h
 * @brief The ports' rules as pure functions, with no platform headers, so the host tests
 *        run the code the ports use: the platform code mappings, the ESP32 link record,
 *        the cyw43 join tracker and the UNO R4 status read.
 *
 * The numbers are the platforms' own; each port checks at compile time that its SDK's
 * names still have them. The rules in full: docs/ports.md#port-rules.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_MAP_H
#define OWLINK_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ESP-IDF disconnect reasons (wifi_err_reason_t), as used by the ESP-IDF and Arduino ESP32
 * ports. */
#define OWLINK_ESP_REASON_ASSOC_LEAVE                   8U
#define OWLINK_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT        15U
#define OWLINK_ESP_REASON_BEACON_TIMEOUT                200U
#define OWLINK_ESP_REASON_NO_AP_FOUND                   201U
#define OWLINK_ESP_REASON_AUTH_FAIL                     202U
#define OWLINK_ESP_REASON_ASSOC_FAIL                    203U
#define OWLINK_ESP_REASON_HANDSHAKE_TIMEOUT             204U
#define OWLINK_ESP_REASON_CONNECTION_FAIL               205U
#define OWLINK_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC  210U
#define OWLINK_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE       211U
#define OWLINK_ESP_REASON_NO_AP_FOUND_IN_RSSI           212U

/* cyw43 link codes (CYW43_LINK_*), as used by the Pico SDK and arduino-pico ports. */
#define OWLINK_CYW43_LINK_BADAUTH (-3)
#define OWLINK_CYW43_LINK_NONET   (-2)
#define OWLINK_CYW43_LINK_FAIL    (-1)
#define OWLINK_CYW43_LINK_DOWN    0
#define OWLINK_CYW43_LINK_JOIN    1
#define OWLINK_CYW43_LINK_NOIP    2
#define OWLINK_CYW43_LINK_UP      3

/* Arduino wl_status_t values (WL_*), as used by the UNO R4 port. */
#define OWLINK_WL_IDLE_STATUS     0
#define OWLINK_WL_NO_SSID_AVAIL   1
#define OWLINK_WL_SCAN_COMPLETED  2
#define OWLINK_WL_CONNECTED       3
#define OWLINK_WL_CONNECT_FAILED  4
#define OWLINK_WL_CONNECTION_LOST 5
#define OWLINK_WL_DISCONNECTED    6
#define OWLINK_WL_NO_MODULE       255

/** An ESP-IDF disconnect reason as a link reading: 8 (our own leave) is DOWN, the others
 *  FAILED with the table's reason (reasons not in the table are LINK_LOST). */
void owlink_map_esp_reason(uint32_t reason, owlink_link_status_t *out);

/** The ESP32 link record: what the event handlers saw, kept under the port's spinlock. Its
 *  rules (kept failures, the SSID filter, a pending leave): docs/ports.md#esp32-link-record */
typedef struct
{
  bool started;
  bool associated;
  bool failure_kept;
  uint32_t reason;
  uint8_t ssid[OWLINK_SSID_MAX_LEN]; /* the SSID of the port's latest join, not terminated */
  uint8_t ssid_len;                  /* 0 after leave(): no join */
  bool leaving;                      /* leave() of an association, its DISCONNECTED not yet seen */
} owlink_esp_record_t;

void owlink_esp_record_init(owlink_esp_record_t *rec);    /* OFF */
void owlink_esp_on_start(owlink_esp_record_t *rec);       /* STA_START */
void owlink_esp_on_stop(owlink_esp_record_t *rec);        /* STA_STOP */
/** STA_CONNECTED, with the event's SSID (wifi_event_sta_connected_t). */
void owlink_esp_on_connected(owlink_esp_record_t *rec, const uint8_t *ssid,
                             size_t ssid_len);
/** STA_DISCONNECTED, with the event's SSID and reason (wifi_event_sta_disconnected_t). */
void owlink_esp_on_disconnected(owlink_esp_record_t *rec, const uint8_t *ssid,
                                size_t ssid_len, uint32_t reason);
/** Before the port's own radio stop: OFF until the next STA_START. */
void owlink_esp_mark_off(owlink_esp_record_t *rec);
/** In the port's join(), before the driver call: not associated, no kept failure, no leave
 *  pending, and @p ssid (at most OWLINK_SSID_MAX_LEN bytes are kept) is the SSID joined. */
void owlink_esp_on_join(owlink_esp_record_t *rec, const char *ssid);
/** In the port's leave(), before the driver call: not associated, no kept failure, no SSID
 *  joined; pending until a DISCONNECTED comes when it was associated. */
void owlink_esp_on_leave(owlink_esp_record_t *rec);
/** True while a leave() of an association waits for its DISCONNECTED (the link then reads
 *  LEAVING). */
bool owlink_esp_leave_pending(const owlink_esp_record_t *rec);
/** The link reading, with the address read live by the port: LEAVING while a leave is
 *  pending. */
void owlink_esp_link(const owlink_esp_record_t *rec, bool has_address,
                     owlink_link_status_t *out);

/** The cyw43 join tracker: an attempt that ends without a code, a previous network's address
 *  and a pending leave, told apart. docs/ports.md#cyw43-join-tracker */
typedef struct
{
  bool armed;
  bool leaving;                              /* leave() of an association, not yet DOWN */
  bool distrust;                             /* join_ssid differs from bound_ssid */
  char join_ssid[OWLINK_SSID_MAX_LEN + 1U];  /* the SSID of the port's latest join */
  char bound_ssid[OWLINK_SSID_MAX_LEN + 1U]; /* the SSID the address last counted on */
} owlink_cyw43_join_t;

/** The port's join(), before the driver call: armed, @p ssid (at most OWLINK_SSID_MAX_LEN
 *  bytes kept) the SSID joined; another SSID than the address's distrusts the address. */
void owlink_cyw43_arm(owlink_cyw43_join_t *join, const char *ssid);
/** Disarmed: the port's radio restart, after which no event follows. */
void owlink_cyw43_disarm(owlink_cyw43_join_t *join);
/** The port's leave(): disarmed; @p associated (a disassociation event will come) makes the
 *  tracker read LEAVING until the code falls to DOWN. */
void owlink_cyw43_leave(owlink_cyw43_join_t *join, bool associated);
/** True after a join of another SSID than the address last counted on, until it counts. */
bool owlink_cyw43_distrusts(const owlink_cyw43_join_t *join);
/** Whether code 3 counts as UP: not while distrusted with DHCP running and not yet bound.
 *  Changes nothing (for the port's info()). */
bool owlink_cyw43_counts_up(const owlink_cyw43_join_t *join, int32_t code,
                            bool dhcp_running, bool dhcp_bound);
/** A cyw43 link code as a link reading (outside -3..3: DOWN); @p dhcp_running / @p dhcp_bound:
 *  DHCP runs on / has bound the station netif. docs/ports.md#cyw43-join-tracker */
void owlink_cyw43_link(owlink_cyw43_join_t *join, int32_t code, bool dhcp_running,
                       bool dhcp_bound, owlink_link_status_t *out);

/** A UNO R4 status (the bridge firmware's cached value) and the live address as a link
 *  reading: 3 UP or NO_IP, 1/4/5/255 FAILED, the rest DOWN. docs/ports.md#uno-r4-status */
void owlink_wl_link(int32_t status, bool has_address, owlink_link_status_t *out);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_MAP_H */
