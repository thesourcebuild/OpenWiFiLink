/**
 * @file owlink_rtos_win32.c
 * @brief OpenWiFiLink with Win32 threads (see owlink_rtos_win32.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_rtos_win32.h"

void owlink_win32_lock(void *lock_object, bool lock)
{
  PSRWLOCK handle = (PSRWLOCK)lock_object;

  if (handle != NULL)
  {
    if (lock)
    {
      AcquireSRWLockExclusive(handle);
    }
    else
    {
      ReleaseSRWLockExclusive(handle);
    }
  }
}

bool owlink_win32_lock_enable(owlink_t *m, SRWLOCK *lock_object)
{
  bool ok = false;

  if ((m != NULL) && (lock_object != NULL))
  {
    ok = owlink_set_lock(m, owlink_win32_lock, (void *)lock_object);
  }

  return ok;
}

void owlink_win32_wake(void *event)
{
  if (event != NULL)
  {
    (void)SetEvent((HANDLE)event);
  }
}

bool owlink_win32_wait(HANDLE event, uint32_t ms)
{
  DWORD wait_ms = (DWORD)ms;
  bool woken = false;

  if (event != NULL)
  {
    if (wait_ms == 0U)
    {
      wait_ms = 1U;
    }
    if (wait_ms >= INFINITE)
    {
      wait_ms = INFINITE - 1U;
    }
    woken = (WaitForSingleObject(event, wait_ms) == WAIT_OBJECT_0);
  }

  return woken;
}
