/**
 * @file owlink_pico_w.h
 * @brief OpenWiFiLink port for the Pico SDK on the Pico W / Pico 2 W (pico_cyw43_arch with
 *        lwIP), bare metal or under an RTOS. The port knows no RTOS.
 *
 * Call owlink_pico_w_port() after cyw43_arch_init(), before owlink_init(). Bare metal: no
 * lock, everything from the superloop. Under an RTOS: owlink_set_lock() and the port's wake
 * hook, owlink_pico_w_set_wake(). The arch modes, what blocks and the limits:
 * docs/ports.md#pico-w.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PICO_W_H
#define OWLINK_PICO_W_H

#include "owlink.h"


#ifdef __cplusplus
extern "C" {
#endif

/** Fill @p port: OWLINK_OK, or OWLINK_ERR_NULL. Enable the station interface
 *  (cyw43_arch_enable_sta_mode()) before owlink_start(). docs/ports.md#owlink_pico_w_port */
owlink_result_t owlink_pico_w_port(owlink_port_t *port);

/** Call @p fn(@p arg) on each change of the station's link or address (NULL @p fn: no more);
 *  OWLINK_ERR_UNSUPPORTED without lwIP's netif callback. docs/ports.md#owlink_pico_w_set_wake */
owlink_result_t owlink_pico_w_set_wake(owlink_wake_fn_t fn, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PICO_W_H */
