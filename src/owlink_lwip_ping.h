/**
 * @file owlink_lwip_ping.h
 * @brief The cyw43 ports' health probe: one ICMP echo at a time over an lwIP raw PCB. Built
 *        with OWLINK_LWIP_PING (the Pico CMake) or on arduino-pico, when lwIP has LWIP_RAW
 *        and LWIP_ICMP (OWLINK_LWIP_PING_ON 1; else 0, and the port offers no probe).
 *
 * The caller makes each lwIP call legal (Pico SDK: under cyw43_arch_lwip_begin(); arduino-pico:
 * the core wraps them). The module's own result sits behind the caller's lock and unlock
 * hooks, never held across an lwIP call. docs/ports.md#probes
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_LWIP_PING_H
#define OWLINK_LWIP_PING_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#if defined(OWLINK_LWIP_PING) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED))
#include "lwip/opt.h"
#if LWIP_RAW && LWIP_ICMP
#define OWLINK_LWIP_PING_ON 1
#endif
#endif
#ifndef OWLINK_LWIP_PING_ON
#define OWLINK_LWIP_PING_ON 0
#endif

#if OWLINK_LWIP_PING_ON

#ifdef __cplusplus
extern "C" {
#endif

/** A hook of the caller's, given @p arg from owlink_lwip_ping_setup(). */
typedef void (*owlink_lwip_ping_hook_t)(void *arg);

/** Set the hooks before any other call: @p lock / @p unlock guard the result (recursive, no
 *  lwIP call inside); @p notify (NULL: none) runs inside them when a probe ends. */
void owlink_lwip_ping_setup(owlink_lwip_ping_hook_t lock, owlink_lwip_ping_hook_t unlock,
                            owlink_lwip_ping_hook_t notify, void *arg);
/** Send an echo to @p target (never 0.0.0.0: the port resolves the gateway). False when no
 *  PCB or buffer could be had; a send error is true, then FAILED. */
bool owlink_lwip_ping_start(const uint8_t target[4]);
/** The latest probe: RUNNING (also once abandoned), OK or FAILED. */
owlink_probe_read_t owlink_lwip_ping_read(void);
/** Abandon the probe in flight: its reply no longer counts. */
void owlink_lwip_ping_abandon(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_LWIP_PING_ON */

#endif /* OWLINK_LWIP_PING_H */
