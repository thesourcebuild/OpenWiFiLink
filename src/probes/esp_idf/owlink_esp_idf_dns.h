/**
 * @file owlink_esp_idf_dns.h
 * @brief The ESP32 ports' DNS internet probe: one query of our own at a time over a
 *        non-blocking UDP socket. Built with ESP_PLATFORM (ESP-IDF and the Arduino ESP32 core),
 *        or on a POSIX host with OWLINK_SOCKET_HOST_TEST (the host test).
 *
 * No task and no callback: each read advances the query, so every call comes from the polling
 * task, which passes its now_ms() reading in. docs/ports.md#internet-probes
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ESP_IDF_DNS_H
#define OWLINK_ESP_IDF_DNS_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Ask @p server (never 0.0.0.0: the port resolves it) on @p dns_port (53) for @p name's
 *  address, closed at @p timeout_ms from @p now_ms; the last query abandoned. False: no socket. */
bool owlink_esp_idf_dns_start(const uint8_t server[4], uint16_t dns_port, const char *name,
                              uint32_t timeout_ms, uint32_t now_ms);
/** The query at @p now_ms, advanced: OK with its RCODE, FAILED with -1, -2 or -3, or RUNNING
 *  (also once abandoned); the socket closed once it ended. */
owlink_probe_read_t owlink_esp_idf_dns_read(int32_t *code, uint32_t now_ms);
/** The deadline at @p now_ms (the port's link_status() calls it): the socket closed if passed. */
void owlink_esp_idf_dns_check(uint32_t now_ms);
/** Abandon the query in flight: its socket closed, its answer no longer counts. */
void owlink_esp_idf_dns_abandon(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_DNS_H */
