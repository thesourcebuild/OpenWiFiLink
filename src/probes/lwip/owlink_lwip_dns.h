/**
 * @file owlink_lwip_dns.h
 * @brief The cyw43 ports' DNS internet probe: one query of our own at a time over an lwIP UDP
 *        PCB (not lwIP's resolver, so a cached name never passes). Built with OWLINK_LWIP_DNS
 *        (the Pico CMake) or on arduino-pico, when lwIP has LWIP_UDP (OWLINK_LWIP_DNS_ON).
 *
 * The caller makes each lwIP call legal (Pico SDK: under cyw43_arch_lwip_begin(); arduino-pico:
 * the core wraps them) and passes its now_ms() reading in. The module's state sits behind the
 * caller's lock and unlock hooks, never held across an lwIP call. docs/ports.md#internet-probes
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_LWIP_DNS_H
#define OWLINK_LWIP_DNS_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#if defined(OWLINK_LWIP_DNS) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED))
#include "lwip/opt.h"
#if LWIP_UDP
#define OWLINK_LWIP_DNS_ON 1
#endif
#endif
#ifndef OWLINK_LWIP_DNS_ON
#define OWLINK_LWIP_DNS_ON 0
#endif

#if OWLINK_LWIP_DNS_ON

#ifdef __cplusplus
extern "C" {
#endif

/** A hook of the caller's, given @p arg from owlink_lwip_dns_setup(). */
typedef void (*owlink_lwip_dns_hook_t)(void *arg);

/** Set the hooks before any other call: @p lock / @p unlock guard the state (no lwIP call
 *  inside); @p notify (NULL: none) runs inside them when a query ends. */
void owlink_lwip_dns_setup(owlink_lwip_dns_hook_t lock, owlink_lwip_dns_hook_t unlock,
                           owlink_lwip_dns_hook_t notify, void *arg);
/** Ask @p server (never 0.0.0.0: the port resolves it) for @p name's address, closed at
 *  @p timeout_ms from @p now_ms; the last query abandoned. False when no PCB or buffer. */
bool owlink_lwip_dns_start(const uint8_t server[4], const char *name, uint32_t timeout_ms,
                           uint32_t now_ms);
/** The query at @p now_ms: OK with its RCODE, FAILED with -1, -2 or -3, or RUNNING (also once
 *  abandoned); the PCB is freed once it ended. */
owlink_probe_read_t owlink_lwip_dns_read(int32_t *code, uint32_t now_ms);
/** The deadline at @p now_ms (the port's link_status() calls it): the PCB freed if it passed. */
void owlink_lwip_dns_check(uint32_t now_ms);
/** Abandon the query in flight: its PCB freed, its answer no longer counts. */
void owlink_lwip_dns_abandon(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_LWIP_DNS_ON */

#endif /* OWLINK_LWIP_DNS_H */
