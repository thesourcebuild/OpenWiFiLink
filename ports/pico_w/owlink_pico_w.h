/**
 * @file owlink_pico_w.h
 * @brief OpenWiFiLink port for the Pico SDK on the Pico W / Pico 2 W (pico_cyw43_arch with
 *        lwIP): bare metal, or under FreeRTOS.
 *
 * Bare metal: built and tested with pico_cyw43_arch_lwip_threadsafe_background. No lock: poll
 * the manager and read its status from the superloop.
 *
 * FreeRTOS (pico_cyw43_arch_lwip_sys_freertos, which sets PICO_CYW43_ARCH_FREERTOS): the port
 * locks the manager with a static mutex, so its status, reports and setters are safe from
 * any task. owlink_pico_w_notify_task() names the task that polls; the port wakes it
 * (xTaskNotifyGive()) when the station's link or address changes, so the task waits with
 * ulTaskNotifyTake() for the time owlink_poll() returned and calls owlink_wake() when woken
 * (examples/pico/freertos). It needs configSUPPORT_STATIC_ALLOCATION 1 in FreeRTOSConfig.h
 * and LWIP_NETIF_EXT_STATUS_CALLBACK 1 in lwipopts.h: the build stops with the line to add.
 *
 * Call owlink_pico_w_port() after cyw43_arch_init(), before owlink_init(). Blocking: only
 * radio_restart(), while the chip powers up and loads its firmware.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PICO_W_H
#define OWLINK_PICO_W_H

#include "owlink.h"

#if defined(PICO_CYW43_ARCH_FREERTOS) && (PICO_CYW43_ARCH_FREERTOS != 0)
#define OWLINK_PICO_W_FREERTOS 1
#include "FreeRTOS.h"
#include "task.h"
#else
#define OWLINK_PICO_W_FREERTOS 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Fill @p port. The station interface must be enabled (cyw43_arch_enable_sta_mode())
 *  before owlink_start(). */
void owlink_pico_w_port(owlink_port_t *port);

#if OWLINK_PICO_W_FREERTOS
/** Under FreeRTOS: wake @p task (xTaskNotifyGive()) on each change of the station netif's
 *  link or address. The first call registers an lwIP netif callback, so call it after
 *  cyw43_arch_init(); a later call names another task, NULL none. Safe from any task. */
void owlink_pico_w_notify_task(TaskHandle_t task);
#endif

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PICO_W_H */
