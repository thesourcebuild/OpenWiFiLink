/**
 * @file owlink_rtos_cmsis.h
 * @brief OpenWiFiLink on CMSIS-RTOS2 (RTX5, or any RTOS with a CMSIS-RTOS2 layer): the
 *        manager's lock, a wake hook for the ports, and the wait of the thread that polls.
 *
 * Add owlink_rtos_cmsis.c and this folder to the build (CMake: link owlink_rtos_cmsis from
 * extensions/CMakeLists.txt), next to the core and a port.
 *
 * Usage, in the thread that polls:
 *
 *   osMutexId_t mutex = osMutexNew(NULL);   // static: an osMutexAttr_t with cb_mem
 *
 *   owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
 *   owlink_cmsis_lock_enable(&wifi, mutex);       // before other threads use it
 *   <port>_set_wake(owlink_cmsis_wake, osThreadGetId());
 *   owlink_start(&wifi);
 *   for (;;)
 *   {
 *     if (owlink_cmsis_wait(owlink_poll(&wifi)))
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * The wake sets the thread flag OWLINK_CMSIS_WAKE_FLAG (0x1 by default; a build-wide
 * definition picks another) on the polling thread; osThreadFlagsSet() is allowed from an
 * interrupt, so the same adapter serves both contexts.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RTOS_CMSIS_H
#define OWLINK_RTOS_CMSIS_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"
#include "cmsis_os2.h"

/** The polling thread's flag used for the wake. */
#ifndef OWLINK_CMSIS_WAKE_FLAG
#define OWLINK_CMSIS_WAKE_FLAG 0x00000001U
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** The lock adapter (owlink_lock_fn_t): @p mutex is an osMutexId_t. Waits forever. */
void owlink_cmsis_lock(void *mutex, bool lock);

/** owlink_set_lock(@p m, owlink_cmsis_lock, @p mutex): after owlink_init(), before other
 *  threads use the manager. False for NULL arguments or an uninitialised manager. */
bool owlink_cmsis_lock_enable(owlink_t *m, osMutexId_t mutex);

/** The wake hook (owlink_wake_fn_t): @p thread is the polling thread's osThreadId_t. From a
 *  thread or an interrupt. */
void owlink_cmsis_wake(void *thread);

/** Block the calling thread until a wake or @p ms (rounded up to kernel ticks, at least
 *  one): true when woken. Pass it what owlink_poll() returned. */
bool owlink_cmsis_wait(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RTOS_CMSIS_H */
