/**
 * @file owlink_rtos_threadx.h
 * @brief OpenWiFiLink on ThreadX (Eclipse ThreadX): the manager's lock, a wake hook for the
 *        ports, and the wait of the thread that polls.
 *
 * Add owlink_rtos_threadx.c and this folder to the build (CMake: link owlink_rtos_threadx
 * from extensions/CMakeLists.txt), next to the core and a port.
 *
 * Usage:
 *
 *   static TX_MUTEX s_mutex;
 *   static TX_SEMAPHORE s_wake;
 *
 *   tx_mutex_create(&s_mutex, "owlink", TX_NO_INHERIT);
 *   tx_semaphore_create(&s_wake, "owlink wake", 0);
 *   owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
 *   owlink_threadx_lock_enable(&wifi, &s_mutex);   // before other threads use it
 *   <port>_set_wake(owlink_threadx_wake, &s_wake);
 *   owlink_start(&wifi);
 *   for (;;)                                       // in the thread that polls
 *   {
 *     if (owlink_threadx_wait(&s_wake, owlink_poll(&wifi)))
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * The wake puts the semaphore with a ceiling of 1 (tx_semaphore_ceiling_put()), so wakes
 * never pile up; it is allowed from an interrupt. The wait converts milliseconds with
 * TX_TIMER_TICKS_PER_SECOND (100 unless the build defines it): it must match the rate the
 * port really ticks at.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RTOS_THREADX_H
#define OWLINK_RTOS_THREADX_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"
#include "tx_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The lock adapter (owlink_lock_fn_t): @p mutex is a TX_MUTEX *. Waits forever. */
void owlink_threadx_lock(void *mutex, bool lock);

/** owlink_set_lock(@p m, owlink_threadx_lock, @p mutex): after owlink_init(), before other
 *  threads use the manager. False for NULL arguments or an uninitialised manager. */
bool owlink_threadx_lock_enable(owlink_t *m, TX_MUTEX *mutex);

/** The wake hook (owlink_wake_fn_t): @p sem is the TX_SEMAPHORE * the polling thread waits
 *  on. From a thread or an interrupt. */
void owlink_threadx_wake(void *sem);

/** Block the calling thread on @p sem until a wake or @p ms (rounded up to ticks, at least
 *  one): true when woken. Pass it what owlink_poll() returned. */
bool owlink_threadx_wait(TX_SEMAPHORE *sem, uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RTOS_THREADX_H */
