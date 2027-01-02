/**
 * @file owlink_map.h
 * @brief The ports' rules as pure functions, with no platform headers, so the host tests
 *        run the code the ports use: the platform code mappings, the ESP32 link record,
 *        the cyw43 join tracker, the UNO R4 status read, the scan buffer, the ICMP echo, the
 *        UNO R4 firmware check, and the internet probe's DNS and HTTP bytes and its checks.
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

/** The cyw43 join tracker: an attempt that ends without a code and a pending leave, told
 *  apart. docs/ports.md#cyw43-join-tracker */
typedef struct
{
  bool armed;
  bool leaving; /* leave() of an association, not yet DOWN */
} owlink_cyw43_join_t;

/** The port's join(), before the driver call: armed. */
void owlink_cyw43_arm(owlink_cyw43_join_t *join);
/** Disarmed: the port's radio restart, after which no event follows. */
void owlink_cyw43_disarm(owlink_cyw43_join_t *join);
/** The port's leave(): disarmed; @p associated (a disassociation event will come) makes the
 *  tracker read LEAVING until the code falls to DOWN. */
void owlink_cyw43_leave(owlink_cyw43_join_t *join, bool associated);
/** Whether code 3 counts as UP: not while leaving, nor while DHCP runs unbound (lwIP keeps the
 *  address across a link-down, then confirms it). Changes nothing (for the port's info()). */
bool owlink_cyw43_counts_up(const owlink_cyw43_join_t *join, int32_t code,
                            bool dhcp_running, bool dhcp_bound);
/** A cyw43 link code as a link reading (outside -3..3: DOWN); @p dhcp_running / @p dhcp_bound:
 *  DHCP runs on / has bound the station netif. docs/ports.md#cyw43-join-tracker */
void owlink_cyw43_link(owlink_cyw43_join_t *join, int32_t code, bool dhcp_running,
                       bool dhcp_bound, owlink_link_status_t *out);

/** A UNO R4 status (the bridge firmware's cached value) and the live address as a link
 *  reading: 3 UP or NO_IP, 1/4/5/255 FAILED, the rest DOWN. docs/ports.md#uno-r4-status */
void owlink_wl_link(int32_t status, bool has_address, owlink_link_status_t *out);

/** Copy @p len bytes of @p ssid (at most OWLINK_SSID_MAX_LEN; not terminated, as cyw43 gives
 *  it) into @p entry's SSID, terminated. */
void owlink_scan_set_ssid(owlink_scan_entry_t *entry, const uint8_t *ssid, size_t len);
/** Keep @p entry in a port's scan buffer (@p count of @p cap): one per BSSID, the stronger; a
 *  full buffer swaps its weakest for a stronger one. docs/ports.md#scanning */
void owlink_scan_keep(owlink_scan_entry_t *entries, uint16_t cap, uint16_t *count,
                      const owlink_scan_entry_t *entry);
/** cyw43: whether a scan may start, from cyw43_wifi_scan_active() (@p active) and when the
 *  last scan started: an abandoned one still active blocks it for @p stale_ms. */
bool owlink_cyw43_scan_may_start(bool active, uint32_t started_ms, uint32_t now_ms,
                                 uint32_t stale_ms);
/** cyw43: a scan result's control channel (ctl_ch, byte 100 of the driver's record at @p result)
 *  when the record says it has that layout (version 109, length 89 or more); else 0. */
uint8_t owlink_cyw43_record_ctl_ch(const uint8_t *result);
/** cyw43: a scan result's channel: @p ctl_ch when both are 1 to 14 and it equals @p chanspec_ch
 *  or is 2 away (a 40 MHz access point's primary; the driver gives its centre), else chanspec. */
uint8_t owlink_cyw43_scan_channel(uint8_t chanspec_ch, uint8_t ctl_ch);

/** An ICMP echo request's size: 8 bytes of header, 8 of payload. */
#define OWLINK_ICMP_ECHO_SIZE 16U
/** The bytes a port copies of a received packet to match it: a 60-byte IPv4 header at most,
 *  then the echo. */
#define OWLINK_ICMP_COPY_MAX 96U

/** Build an echo request with @p id and @p seq, its checksum filled in. */
void owlink_icmp_echo_build(uint8_t out[OWLINK_ICMP_ECHO_SIZE], uint16_t id, uint16_t seq);
/** Whether @p packet (@p len bytes from the IPv4 header on) is the echo reply to @p id and
 *  @p seq. The type, id and sequence are checked, not the checksum. */
bool owlink_icmp_echo_match(const uint8_t *packet, size_t len, uint16_t id, uint16_t seq);

/** Whether a BSSID a driver gave is set: not six zero bytes (a failed read the ports zeroed). */
bool owlink_bssid_set(const uint8_t bssid[6]);

/** The UNO R4 bridge firmware, as its +FWVERSION answer tells it. */
typedef enum
{
  OWLINK_UNOR4_FW_UNKNOWN = 0, /**< empty or not a version (a module not answering) */
  OWLINK_UNOR4_FW_NO_PING,     /**< below 0.5.0: no +PING */
  OWLINK_UNOR4_FW_PING         /**< 0.5.0 or later */
} owlink_unor4_fw_t;

/** Whether the bridge firmware @p version ("0.5.0") has +PING. */
owlink_unor4_fw_t owlink_unor4_fw_has_ping(const char *version);
/** A +PING answer as a probe result: 0 or more (the round trip) is a reply; WL_PING_TIMEOUT,
 *  _DEST_UNREACHABLE and _ERROR (-1 to -4) are not. */
bool owlink_unor4_ping_ok(int32_t result);

/** A DNS query's longest size: the header, a 253-byte name (255 bytes encoded), type, class. */
#define OWLINK_DNS_QUERY_MAX 271U
/** The longest DNS reply the probes read (a UDP reply without EDNS). */
#define OWLINK_DNS_REPLY_MAX 512U
/** An HTTP request's longest size: a 253-byte host, ":65535" and an OWLINK_INET_PATH_MAX path. */
#define OWLINK_HTTP_REQUEST_MAX 457U
/** The bytes of a response the HTTP probes keep: "HTTP/1.x NNN" and the byte after it fit. */
#define OWLINK_HTTP_STATUS_MAX 16U
/** The internet probe's own codes (docs/api.md#internet-probe): no answer, no address, and a
 *  malformed response. */
#define OWLINK_INET_NO_ANSWER    (-1)
#define OWLINK_INET_NO_ADDRESS   (-2)
#define OWLINK_INET_BAD_RESPONSE (-3)

/** owlink_dns_answer_parse()'s outcome. */
typedef enum
{
  OWLINK_DNS_FOREIGN = 0, /**< not the response to our query (another id or question): ignored */
  OWLINK_DNS_ANSWER,      /**< the response: its RCODE, and the first A record's address */
  OWLINK_DNS_MALFORMED    /**< our id, QR and question, but the rest doesn't parse */
} owlink_dns_parse_t;

/** A DNS response as owlink_dns_answer_parse() reads it. */
typedef struct
{
  uint8_t rcode;   /**< the response code (0: no error, 3: no such name) */
  bool has_addr;   /**< an A record came */
  uint8_t addr[4]; /**< the first one's address */
} owlink_dns_answer_t;

/** Build a query for @p name's A record (recursion desired) with @p id into @p out: its length,
 *  0 when it doesn't fit in @p size or @p name isn't a valid name. */
size_t owlink_dns_query_build(uint8_t *out, size_t size, uint16_t id, const char *name);
/** Read @p packet (@p len bytes) as the response to query @p id for @p name. Names are skipped,
 *  never followed: the walk is bounded by @p len. docs/ports.md#internet-probes */
owlink_dns_parse_t owlink_dns_answer_parse(const uint8_t *packet, size_t len, uint16_t id,
                                           const char *name, owlink_dns_answer_t *out);
/** Build the GET of @p path from @p host (":port" unless 80) into @p out, not terminated: its
 *  length, 0 when it doesn't fit in @p size. */
size_t owlink_http_request_build(char *out, size_t size, const char *host, uint16_t port,
                                 const char *path);
/** Whether a response's first @p len bytes decide its status line: then *status is the code
 *  (100 to 599), or OWLINK_INET_BAD_RESPONSE for a malformed line. */
bool owlink_http_status_parse(const uint8_t *data, size_t len, int32_t *status);
/** Whether @p text is a strict dotted IPv4 address (four parts of 0 to 255, no sign, no leading
 *  zero, nothing else), into @p addr (NULL: only checked). */
bool owlink_inet_ipv4_parse(const char *text, uint8_t addr[4]);
/** Whether @p host suits @p kind (an owlink_inet_t): a name, or for HTTP also a strict IPv4. */
bool owlink_inet_host_valid(const char *host, uint8_t kind);
/** Whether @p path is valid: from "/", visible ASCII but #, OWLINK_INET_PATH_MAX bytes at most. */
bool owlink_inet_path_valid(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_MAP_H */
