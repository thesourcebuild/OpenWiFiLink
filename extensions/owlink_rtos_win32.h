/**
 * @file owlink_rtos_win32.h
 * @brief OpenWiFiLink with Win32 threads (Windows): the manager's lock, a wake hook for the
 *        ports, and the wait of the thread that polls.
 *
 * Add owlink_rtos_win32.c and this folder to the build (CMake: link owlink_rtos_win32 from
 * extensions/CMakeLists.txt). Windows Vista or later (SRW locks).
 *
 * Usage:
 *
 *   static SRWLOCK s_lock = SRWLOCK_INIT;
 *   HANDLE wake = CreateEventW(NULL, FALSE, FALSE, NULL);   // auto-reset
 *
 *   owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
 *   owlink_win32_lock_enable(&wifi, &s_lock);    // before other threads use it
 *   <port>_set_wake(owlink_win32_wake, wake);
 *   owlink_start(&wifi);
 *   for (;;)                                     // in the thread that polls
 *   {
 *     if (owlink_win32_wait(wake, owlink_poll(&wifi)))
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * An SRW lock is not recursive; the manager never nests its lock.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RTOS_WIN32_H
#define OWLINK_RTOS_WIN32_H

#include <stdbool.h>
#include <stdint.h>
#include <windows.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The lock adapter (owlink_lock_fn_t): @p lock_object is an SRWLOCK *. */
void owlink_win32_lock(void *lock_object, bool lock);

/** owlink_set_lock(@p m, owlink_win32_lock, @p lock_object): after owlink_init(), before
 *  other threads use the manager. False for NULL arguments or an uninitialised manager. */
bool owlink_win32_lock_enable(owlink_t *m, SRWLOCK *lock_object);

/** The wake hook (owlink_wake_fn_t): @p event is the auto-reset event HANDLE the polling
 *  thread waits on. */
void owlink_win32_wake(void *event);

/** Block the calling thread until a wake or @p ms (at least 1, below INFINITE): true when
 *  woken. Pass it what owlink_poll() returned. */
bool owlink_win32_wait(HANDLE event, uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RTOS_WIN32_H */
