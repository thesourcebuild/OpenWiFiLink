/**
 * @file owlink_rtos_zephyr.h
 * @brief OpenWiFiLink on Zephyr: the manager's lock, a wake hook for the ports, and the wait
 *        of the thread that polls.
 *
 * Add owlink_rtos_zephyr.c and this folder to the application (CMake:
 * target_sources(app PRIVATE <OpenWiFiLink>/extensions/owlink_rtos_zephyr.c) and
 * target_include_directories(app PRIVATE <OpenWiFiLink>/extensions), next to the core and a
 * port).
 *
 * Usage:
 *
 *   K_MUTEX_DEFINE(s_mutex);
 *   K_SEM_DEFINE(s_wake, 0, 1);                   // limit 1: wakes never pile up
 *
 *   owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
 *   owlink_zephyr_lock_enable(&wifi, &s_mutex);   // before other threads use it
 *   <port>_set_wake(owlink_zephyr_wake, &s_wake);
 *   owlink_start(&wifi);
 *   for (;;)                                      // in the thread that polls
 *   {
 *     if (owlink_zephyr_wait(&s_wake, owlink_poll(&wifi)))
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * k_sem_give() is allowed from an interrupt, so the same adapter serves both contexts. A
 * k_mutex is recursive; the manager never nests its lock anyway.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RTOS_ZEPHYR_H
#define OWLINK_RTOS_ZEPHYR_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The lock adapter (owlink_lock_fn_t): @p mutex is a struct k_mutex *. Waits forever. */
void owlink_zephyr_lock(void *mutex, bool lock);

/** owlink_set_lock(@p m, owlink_zephyr_lock, @p mutex): after owlink_init(), before other
 *  threads use the manager. False for NULL arguments or an uninitialised manager. */
bool owlink_zephyr_lock_enable(owlink_t *m, struct k_mutex *mutex);

/** The wake hook (owlink_wake_fn_t): @p sem is the struct k_sem * the polling thread waits
 *  on. From a thread or an interrupt. */
void owlink_zephyr_wake(void *sem);

/** Block the calling thread on @p sem until a wake or @p ms (at least 1; rounded up to
 *  ticks by Zephyr): true when woken. Pass it what owlink_poll() returned. */
bool owlink_zephyr_wait(struct k_sem *sem, uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RTOS_ZEPHYR_H */
