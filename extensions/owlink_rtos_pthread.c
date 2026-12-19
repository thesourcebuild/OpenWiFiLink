/**
 * @file owlink_rtos_pthread.c
 * @brief OpenWiFiLink with POSIX threads (see owlink_rtos_pthread.h).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L /* clock_gettime(), pthread_condattr_setclock() in C99 */
#endif

#include <errno.h>
#include <time.h>
#include "owlink_rtos_pthread.h"

#if defined(__APPLE__)
#define OWLINK_PTHREAD_CLOCK CLOCK_REALTIME /* no pthread_condattr_setclock() */
#else
#define OWLINK_PTHREAD_CLOCK CLOCK_MONOTONIC
#endif

void owlink_pthread_lock(void *mutex, bool lock)
{
  pthread_mutex_t *handle = (pthread_mutex_t *)mutex;

  if (handle != NULL)
  {
    if (lock)
    {
      (void)pthread_mutex_lock(handle);
    }
    else
    {
      (void)pthread_mutex_unlock(handle);
    }
  }
}

bool owlink_pthread_lock_enable(owlink_t *m, pthread_mutex_t *mutex)
{
  bool ok = false;

  if ((m != NULL) && (mutex != NULL))
  {
    ok = owlink_set_lock(m, owlink_pthread_lock, (void *)mutex);
  }

  return ok;
}

bool owlink_pthread_wake_init(owlink_pthread_wake_t *wake)
{
  pthread_condattr_t attr;
  bool ok = false;

  if ((wake != NULL) && (pthread_condattr_init(&attr) == 0))
  {
#if !defined(__APPLE__)
    ok = (pthread_condattr_setclock(&attr, OWLINK_PTHREAD_CLOCK) == 0);
#else
    ok = true;
#endif
    ok = ok && (pthread_mutex_init(&wake->mutex, NULL) == 0);
    ok = ok && (pthread_cond_init(&wake->cond, &attr) == 0);
    (void)pthread_condattr_destroy(&attr);
    wake->pending = false;
  }

  return ok;
}

void owlink_pthread_wake(void *wake)
{
  owlink_pthread_wake_t *w = (owlink_pthread_wake_t *)wake;

  if (w != NULL)
  {
    (void)pthread_mutex_lock(&w->mutex);
    w->pending = true;
    (void)pthread_cond_signal(&w->cond);
    (void)pthread_mutex_unlock(&w->mutex);
  }
}

bool owlink_pthread_wait(owlink_pthread_wake_t *wake, uint32_t ms)
{
  struct timespec deadline;
  uint32_t wait_ms = (ms == 0U) ? 1U : ms;
  bool woken = false;

  if ((wake != NULL) && (clock_gettime(OWLINK_PTHREAD_CLOCK, &deadline) == 0))
  {
    deadline.tv_sec += (time_t)(wait_ms / 1000U);
    deadline.tv_nsec += (long)(wait_ms % 1000U) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L)
    {
      deadline.tv_sec += 1;
      deadline.tv_nsec -= 1000000000L;
    }

    int rc = 0;

    (void)pthread_mutex_lock(&wake->mutex);
    /* Spurious wake-ups: wait again until a wake or the deadline. */
    while (!wake->pending && (rc != ETIMEDOUT))
    {
      rc = pthread_cond_timedwait(&wake->cond, &wake->mutex, &deadline);
    }
    woken = wake->pending;
    wake->pending = false;
    (void)pthread_mutex_unlock(&wake->mutex);
  }

  return woken;
}
