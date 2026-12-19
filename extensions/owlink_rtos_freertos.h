/**
 * @file owlink_rtos_freertos.h
 * @brief OpenWiFiLink on FreeRTOS: the manager's lock, a wake hook for the ports, and the
 *        wait of the task that polls.
 *
 * Add owlink_rtos_freertos.c to the build (CMake: link owlink_rtos_freertos from
 * extensions/CMakeLists.txt; ESP-IDF: the owlink component already has it). It needs
 * FreeRTOS V10.4.0 or later (indexed task notifications).
 *
 * Usage, in the task that polls:
 *
 *   static StaticSemaphore_t s_mutex_buf;
 *   SemaphoreHandle_t mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
 *
 *   owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
 *   owlink_freertos_lock_enable(&wifi, mutex);        // before other tasks use it
 *   owlink_pico_w_set_wake(owlink_freertos_wake, xTaskGetCurrentTaskHandle());
 *   owlink_start(&wifi);
 *   for (;;)
 *   {
 *     uint32_t ms = owlink_poll(&wifi);
 *     if (owlink_freertos_wait(ms))                  // woken by the port's hook
 *     {
 *       owlink_wake(&wifi);
 *     }
 *   }
 *
 * The wake uses the polling task's notification OWLINK_FREERTOS_NOTIFY_INDEX (0 by
 * default). A task that uses that index for something else sets another for the whole
 * build (it must reach owlink_rtos_freertos.c): under ESP-IDF,
 * idf_build_set_property(COMPILE_DEFINITIONS "OWLINK_FREERTOS_NOTIFY_INDEX=1" APPEND) in the
 * project's CMakeLists.txt; elsewhere a definition on the target that compiles the
 * extension. It must be below configTASK_NOTIFICATION_ARRAY_ENTRIES.
 *
 * Which wake adapter: owlink_freertos_wake() where the port's hook runs in a task (ESP-IDF;
 * the Pico W with pico_cyw43_arch_lwip_sys_freertos), owlink_freertos_wake_from_isr() where
 * it runs in an interrupt. The latter requests a context switch with portYIELD_FROM_ISR()
 * before the interrupt returns, which is right on the Cortex-M, Xtensa and RISC-V ports;
 * check the port's documentation on others.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RTOS_FREERTOS_H
#define OWLINK_RTOS_FREERTOS_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#else
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#endif

/** The polling task's notification used for the wake. */
#ifndef OWLINK_FREERTOS_NOTIFY_INDEX
#define OWLINK_FREERTOS_NOTIFY_INDEX 0
#endif

#if !defined(configTASK_NOTIFICATION_ARRAY_ENTRIES)
#error "OpenWiFiLink's FreeRTOS extension needs FreeRTOS V10.4.0 or later (indexed task notifications)"
#elif (OWLINK_FREERTOS_NOTIFY_INDEX) >= (configTASK_NOTIFICATION_ARRAY_ENTRIES)
#error "OWLINK_FREERTOS_NOTIFY_INDEX must be below configTASK_NOTIFICATION_ARRAY_ENTRIES"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** The lock adapter (owlink_lock_fn_t): @p mutex is a SemaphoreHandle_t from
 *  xSemaphoreCreateMutex() or xSemaphoreCreateMutexStatic(). Waits as long as it takes. */
void owlink_freertos_lock(void *mutex, bool lock);

/** owlink_set_lock(@p m, owlink_freertos_lock, @p mutex): after owlink_init(), before other
 *  tasks use the manager. False for NULL arguments or an uninitialised manager. */
bool owlink_freertos_lock_enable(owlink_t *m, SemaphoreHandle_t mutex);

/** The wake hook (owlink_wake_fn_t) for a task context: @p task is the polling task's
 *  TaskHandle_t. */
void owlink_freertos_wake(void *task);

/** The wake hook for an interrupt context: as owlink_freertos_wake(), from an ISR. */
void owlink_freertos_wake_from_isr(void *task);

/** Block the calling task until a wake or @p ms (rounded up to ticks, at least one): true
 *  when woken. Pass it what owlink_poll() returned; call owlink_wake() when it is true. */
bool owlink_freertos_wait(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RTOS_FREERTOS_H */
