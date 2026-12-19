/**
 * @file owlink_rtos_pthread.h
 * @brief OpenWiFiLink with POSIX threads (Linux, macOS, other POSIX hosts): the manager's
 *        lock, a wake hook for the ports, and the wait of the thread that polls.
 *
 * Add owlink_rtos_pthread.c and this folder to the build (CMake: link owlink_rtos_pthread
 * from extensions/CMakeLists.txt, which adds the threads library). A file that includes this
 * header in a strict C99 build defines _POSIX_C_SOURCE 200809L before any include.
 *
 * Usage:
 *
 *   static pthread_mutex_t s_mutex = PTHREAD_MUTEX_INITIALIZER;
 *   static owlink_pthread_wake_t s_wake;
 *
 *   owlink_pthread_wake_init(&s_wake);
 *   owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
 *   owlink_pthread_lock_enable(&wifi, &s_mutex);   // before other threads use it
 *   <port>_set_wake(owlink_pthread_wake, &s_wake);
 *   owlink_start(&wifi);
 *   for (;;)                                       // in the thread that polls
 *   {
 *     if (owlink_pthread_wait(&s_wake, owlink_poll(&wifi)))
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * The wait times out on CLOCK_MONOTONIC. macOS has no pthread_condattr_setclock(): there it
 * uses CLOCK_REALTIME, so a step of the wall clock can lengthen or shorten one wait (the
 * next poll puts it right). Tested on Linux.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RTOS_PTHREAD_H
#define OWLINK_RTOS_PTHREAD_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** What the polling thread waits on: a wake sets pending and signals. */
typedef struct
{
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  bool pending;
} owlink_pthread_wake_t;

/** The lock adapter (owlink_lock_fn_t): @p mutex is a pthread_mutex_t *. Waits as long as
 *  it takes. */
void owlink_pthread_lock(void *mutex, bool lock);

/** owlink_set_lock(@p m, owlink_pthread_lock, @p mutex): after owlink_init(), before other
 *  threads use the manager. False for NULL arguments or an uninitialised manager. */
bool owlink_pthread_lock_enable(owlink_t *m, pthread_mutex_t *mutex);

/** Prepare @p wake once, before it is used. False when a pthread call failed. */
bool owlink_pthread_wake_init(owlink_pthread_wake_t *wake);

/** The wake hook (owlink_wake_fn_t): @p wake is the owlink_pthread_wake_t * the polling
 *  thread waits on. */
void owlink_pthread_wake(void *wake);

/** Block the calling thread until a wake or @p ms (at least 1): true when woken. Pass it
 *  what owlink_poll() returned. */
bool owlink_pthread_wait(owlink_pthread_wake_t *wake, uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RTOS_PTHREAD_H */
