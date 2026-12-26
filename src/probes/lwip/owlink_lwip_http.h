/**
 * @file owlink_lwip_http.h
 * @brief The cyw43 ports' HTTP internet probe: a name resolved by a query of our own (UDP),
 *        then a GET over an lwIP TCP PCB, its status line read, the PCB aborted. Built with
 *        OWLINK_LWIP_HTTP (the Pico CMake) or on arduino-pico, with LWIP_UDP and LWIP_TCP.
 *
 * The caller makes each lwIP call legal and passes its now_ms() reading in, as for
 * owlink_lwip_dns.h. The poller never touches a TCP PCB once tcp_connect() returned ERR_OK on
 * it: its own callbacks abort it. docs/ports.md#internet-probes
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_LWIP_HTTP_H
#define OWLINK_LWIP_HTTP_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#if defined(OWLINK_LWIP_HTTP) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED))
#include "lwip/opt.h"
#if LWIP_UDP && LWIP_TCP
#define OWLINK_LWIP_HTTP_ON 1
#endif
#endif
#ifndef OWLINK_LWIP_HTTP_ON
#define OWLINK_LWIP_HTTP_ON 0
#endif

#if OWLINK_LWIP_HTTP_ON

#ifdef __cplusplus
extern "C" {
#endif

/** A hook of the caller's, given @p arg from owlink_lwip_http_setup(). */
typedef void (*owlink_lwip_http_hook_t)(void *arg);

/** Set the hooks before any other call, as owlink_lwip_dns_setup(). */
void owlink_lwip_http_setup(owlink_lwip_http_hook_t lock, owlink_lwip_http_hook_t unlock,
                            owlink_lwip_http_hook_t notify, void *arg);
/** GET @p path from @p host:@p port (a name asked of @p server, or a strict IPv4), closed at
 *  @p timeout_ms from @p now_ms; the last probe abandoned. False when no slot, PCB or buffer. */
bool owlink_lwip_http_start(const uint8_t server[4], const char *host, const char *path,
                            uint16_t port, uint32_t timeout_ms, uint32_t now_ms);
/** The probe at @p now_ms: OK with the status, FAILED with -1, -2 or -3, or RUNNING (also once
 *  abandoned). */
owlink_probe_read_t owlink_lwip_http_read(int32_t *code, uint32_t now_ms);
/** The deadline at @p now_ms (the port's link_status() calls it): the probe closed if it passed. */
void owlink_lwip_http_check(uint32_t now_ms);
/** Abandon the probe in flight: its PCBs closed, its result no longer counts. */
void owlink_lwip_http_abandon(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_LWIP_HTTP_ON */

#endif /* OWLINK_LWIP_HTTP_H */
