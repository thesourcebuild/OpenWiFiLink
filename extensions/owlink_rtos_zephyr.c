/**
 * @file owlink_rtos_zephyr.c
 * @brief OpenWiFiLink on Zephyr (see owlink_rtos_zephyr.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_rtos_zephyr.h"

void owlink_zephyr_lock(void *mutex, bool lock)
{
  struct k_mutex *handle = (struct k_mutex *)mutex;

  if (handle != NULL)
  {
    if (lock)
    {
      (void)k_mutex_lock(handle, K_FOREVER);
    }
    else
    {
      (void)k_mutex_unlock(handle);
    }
  }
}

bool owlink_zephyr_lock_enable(owlink_t *m, struct k_mutex *mutex)
{
  bool ok = false;

  if ((m != NULL) && (mutex != NULL))
  {
    ok = owlink_set_lock(m, owlink_zephyr_lock, (void *)mutex);
  }

  return ok;
}

void owlink_zephyr_wake(void *sem)
{
  if (sem != NULL)
  {
    k_sem_give((struct k_sem *)sem);
  }
}

bool owlink_zephyr_wait(struct k_sem *sem, uint32_t ms)
{
  uint64_t wait_ms = (ms == 0U) ? 1U : (uint64_t)ms;
  bool woken = false;

  if (sem != NULL)
  {
#if !defined(CONFIG_TIMEOUT_64BIT)
    /* 32-bit timeouts are a signed tick count: keep the ticks below INT32_MAX. */
    const uint64_t max_ms =
        (((uint64_t)INT32_MAX - 1U) * 1000U) / (uint64_t)CONFIG_SYS_CLOCK_TICKS_PER_SEC;

    if (wait_ms > max_ms)
    {
      wait_ms = max_ms;
    }
#endif
    woken = (k_sem_take(sem, K_MSEC((int64_t)wait_ms)) == 0);
  }

  return woken;
}
