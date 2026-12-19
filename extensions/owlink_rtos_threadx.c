/**
 * @file owlink_rtos_threadx.c
 * @brief OpenWiFiLink on ThreadX (see owlink_rtos_threadx.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_rtos_threadx.h"

void owlink_threadx_lock(void *mutex, bool lock)
{
  TX_MUTEX *handle = (TX_MUTEX *)mutex;

  if (handle != NULL)
  {
    if (lock)
    {
      (void)tx_mutex_get(handle, TX_WAIT_FOREVER);
    }
    else
    {
      (void)tx_mutex_put(handle);
    }
  }
}

bool owlink_threadx_lock_enable(owlink_t *m, TX_MUTEX *mutex)
{
  bool ok = false;

  if ((m != NULL) && (mutex != NULL))
  {
    ok = owlink_set_lock(m, owlink_threadx_lock, (void *)mutex);
  }

  return ok;
}

void owlink_threadx_wake(void *sem)
{
  if (sem != NULL)
  {
    /* A ceiling of 1: a wake already pending is enough (TX_CEILING_EXCEEDED otherwise). */
    (void)tx_semaphore_ceiling_put((TX_SEMAPHORE *)sem, 1U);
  }
}

bool owlink_threadx_wait(TX_SEMAPHORE *sem, uint32_t ms)
{
  /* Ticks, rounded up, at least one, below TX_WAIT_FOREVER. */
  uint64_t ticks = (((uint64_t)ms * (uint64_t)TX_TIMER_TICKS_PER_SECOND) + 999U) / 1000U;
  bool woken = false;

  if (sem != NULL)
  {
    if (ticks == 0U)
    {
      ticks = 1U;
    }
    if (ticks >= (uint64_t)TX_WAIT_FOREVER)
    {
      ticks = (uint64_t)TX_WAIT_FOREVER - 1U;
    }
    woken = (tx_semaphore_get(sem, (ULONG)ticks) == TX_SUCCESS);
  }

  return woken;
}
