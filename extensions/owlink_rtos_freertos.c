/**
 * @file owlink_rtos_freertos.c
 * @brief OpenWiFiLink on FreeRTOS (see owlink_rtos_freertos.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_rtos_freertos.h"

void owlink_freertos_lock(void *mutex, bool lock)
{
  SemaphoreHandle_t handle = (SemaphoreHandle_t)mutex;

  if (handle != NULL)
  {
    if (lock)
    {
      /* With INCLUDE_vTaskSuspend 0, portMAX_DELAY is a finite wait: take again. Each call
       * blocks, so this never spins. */
      while (xSemaphoreTake(handle, portMAX_DELAY) != pdTRUE)
      {
      }
    }
    else
    {
      (void)xSemaphoreGive(handle);
    }
  }
}

bool owlink_freertos_lock_enable(owlink_t *m, SemaphoreHandle_t mutex)
{
  bool ok = false;

  if ((m != NULL) && (mutex != NULL))
  {
    ok = owlink_set_lock(m, owlink_freertos_lock, (void *)mutex);
  }

  return ok;
}

void owlink_freertos_wake(void *task)
{
  if (task != NULL)
  {
    (void)xTaskNotifyGiveIndexed((TaskHandle_t)task, OWLINK_FREERTOS_NOTIFY_INDEX);
  }
}

void owlink_freertos_wake_from_isr(void *task)
{
  BaseType_t woken = pdFALSE;

  if (task != NULL)
  {
    vTaskNotifyGiveIndexedFromISR((TaskHandle_t)task, OWLINK_FREERTOS_NOTIFY_INDEX, &woken);
    portYIELD_FROM_ISR(woken);
  }
}

bool owlink_freertos_wait(uint32_t ms)
{
  /* Rounded up (pdMS_TO_TICKS() rounds down), at least one tick, below portMAX_DELAY. */
  uint64_t ticks = (((uint64_t)ms * (uint64_t)configTICK_RATE_HZ) + 999U) / 1000U;

  if (ticks == 0U)
  {
    ticks = 1U;
  }
  if (ticks >= (uint64_t)portMAX_DELAY)
  {
    ticks = (uint64_t)portMAX_DELAY - 1U;
  }

  return ulTaskNotifyTakeIndexed(OWLINK_FREERTOS_NOTIFY_INDEX, pdTRUE, (TickType_t)ticks) != 0U;
}
