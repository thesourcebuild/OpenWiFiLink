/**
 * @file owlink_rtos_cmsis.c
 * @brief OpenWiFiLink on CMSIS-RTOS2 (see owlink_rtos_cmsis.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_rtos_cmsis.h"

void owlink_cmsis_lock(void *mutex, bool lock)
{
  osMutexId_t id = (osMutexId_t)mutex;

  if (id != NULL)
  {
    if (lock)
    {
      (void)osMutexAcquire(id, osWaitForever);
    }
    else
    {
      (void)osMutexRelease(id);
    }
  }
}

bool owlink_cmsis_lock_enable(owlink_t *m, osMutexId_t mutex)
{
  bool ok = false;

  if ((m != NULL) && (mutex != NULL))
  {
    ok = owlink_set_lock(m, owlink_cmsis_lock, (void *)mutex);
  }

  return ok;
}

void owlink_cmsis_wake(void *thread)
{
  if (thread != NULL)
  {
    (void)osThreadFlagsSet((osThreadId_t)thread, OWLINK_CMSIS_WAKE_FLAG);
  }
}

bool owlink_cmsis_wait(uint32_t ms)
{
  /* Kernel ticks, rounded up, at least one, below osWaitForever. */
  uint64_t ticks = (((uint64_t)ms * (uint64_t)osKernelGetTickFreq()) + 999U) / 1000U;
  uint32_t flags;

  if (ticks == 0U)
  {
    ticks = 1U;
  }
  if (ticks >= (uint64_t)osWaitForever)
  {
    ticks = (uint64_t)osWaitForever - 1U;
  }
  flags = osThreadFlagsWait(OWLINK_CMSIS_WAKE_FLAG, osFlagsWaitAny, (uint32_t)ticks);

  /* An error (osFlagsErrorTimeout included) has the top bit set. */
  return (flags & osFlagsError) == 0U;
}
