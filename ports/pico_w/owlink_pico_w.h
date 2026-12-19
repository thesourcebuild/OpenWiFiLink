/**
 * @file owlink_pico_w.h
 * @brief OpenWiFiLink port for the Pico SDK on the Pico W / Pico 2 W (pico_cyw43_arch with
 *        lwIP), bare metal or under an RTOS. The port knows no RTOS.
 *
 * Bare metal: built and tested with pico_cyw43_arch_lwip_threadsafe_background. No lock:
 * poll the manager and read its status from the superloop.
 *
 * Under an RTOS the application guards the manager with owlink_set_lock() and can name a
 * wake hook with owlink_pico_w_set_wake(): the port calls it when the station's link or
 * address changes, so the polling task, waiting for the time owlink_poll() returned, wakes
 * early and calls owlink_wake(). OpenRTOSAL (lib/OpenRTOSAL) has both for FreeRTOS
 * (rtosal_freertos_lock, rtosal_freertos_wake);
 * a FreeRTOS application uses pico_cyw43_arch_lwip_sys_freertos (examples/pico/freertos).
 *
 * Call owlink_pico_w_port() after cyw43_arch_init(), before owlink_init(). Blocking: only
 * radio_restart(), while the chip powers up and loads its firmware.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PICO_W_H
#define OWLINK_PICO_W_H

#include "owlink.h"


#ifdef __cplusplus
extern "C" {
#endif

/** Fill @p port. The station interface must be enabled (cyw43_arch_enable_sta_mode())
 *  before owlink_start(). */
void owlink_pico_w_port(owlink_port_t *port);

/**
 * Call @p fn(@p arg) on each change of the station netif's link or address (link up or down,
 * the old network's disassociation included; the DHCP bind, also of the same address; the
 * netif removed and added by a radio restart); NULL @p fn: no more calls. The first call
 * registers lwIP's netif callback, under the cyw43 lock: call it after cyw43_arch_init().
 * Returns false, doing nothing, without #define LWIP_NETIF_EXT_STATUS_CALLBACK 1 in
 * lwipopts.h.
 *
 * Where @p fn runs, with lwIP's lock held (so it must return at once and never block): in
 * every arch mode also synchronously inside the port's own calls, on the polling task
 * (join(), radio_restart(), cyw43_arch_enable_sta_mode()); a wake of the polling task by
 * itself is harmless. Beyond that, by the cyw43 arch library:
 * - pico_cyw43_arch_lwip_sys_freertos: tasks only, so rtosal_freertos_wake() fits. The mode
 *   for a FreeRTOS application.
 * - pico_cyw43_arch_lwip_threadsafe_background: the async context's low-priority interrupt
 *   or any task that releases the outermost cyw43 lock, so @p fn can't know its context:
 *   bare metal sets a flag; under FreeRTOS no adapter of the extension fits.
 * - pico_cyw43_arch_lwip_poll: inside cyw43_arch_poll(), wherever the application calls it.
 */
bool owlink_pico_w_set_wake(owlink_wake_fn_t fn, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PICO_W_H */
