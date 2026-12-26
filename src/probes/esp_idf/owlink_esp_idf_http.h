/**
 * @file owlink_esp_idf_http.h
 * @brief The ESP32 ports' HTTP internet probe: a name resolved by a query of our own (UDP),
 *        then a GET over a non-blocking TCP socket, its status line read, the socket closed.
 *        Built as owlink_esp_idf_dns.h.
 *
 * No task and no callback: each read advances every stage that is ready (select() with a zero
 * timeout), so every call comes from the polling task. docs/ports.md#internet-probes
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ESP_IDF_HTTP_H
#define OWLINK_ESP_IDF_HTTP_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** GET @p path from @p host:@p port (a name asked of @p server on @p dns_port, or a strict
 *  IPv4), closed at @p timeout_ms from @p now_ms; the last probe abandoned. False: no socket. */
bool owlink_esp_idf_http_start(const uint8_t server[4], uint16_t dns_port, const char *host,
                               const char *path, uint16_t port, uint32_t timeout_ms,
                               uint32_t now_ms);
/** The probe at @p now_ms, advanced: OK with the status, FAILED with -1, -2 or -3, or RUNNING
 *  (also once abandoned); the sockets closed once it ended. */
owlink_probe_read_t owlink_esp_idf_http_read(int32_t *code, uint32_t now_ms);
/** The deadline at @p now_ms (the port's link_status() calls it): the sockets closed if passed. */
void owlink_esp_idf_http_check(uint32_t now_ms);
/** Abandon the probe in flight: its sockets closed, its result no longer counts. */
void owlink_esp_idf_http_abandon(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_HTTP_H */
