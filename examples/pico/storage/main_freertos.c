/**
 * @file main_freertos.c
 * @brief OpenWiFiLink's storage example on the Pico W / Pico 2 W under FreeRTOS SMP (Pico SDK):
 *        as main.c, in the manager's task. The store's flash calls (s saves, e erases) run
 *        from that task, once the scheduler runs (the backend refuses them before); the
 *        manager's lock and wake come from OpenRTOSAL's FreeRTOS adapter, as in
 *        examples/pico/freertos.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "FreeRTOS.h"
#include "task.h"
#include "owlink.h"
#include "owlink_pico_w.h"
#include "rtosal_freertos.h"
#include "owlink_status.h"
#include "example_store.h"

/* How often the status lines are printed. */
#define STATUS_PERIOD_US (30000ULL * 1000ULL)

/* The manager's task, static. Its stack holds the event callback's and the status lines'
 * printf(). */
#ifndef WIFI_TASK_STACK_WORDS
#define WIFI_TASK_STACK_WORDS 1024U
#endif
#ifndef WIFI_TASK_PRIORITY
#define WIFI_TASK_PRIORITY (tskIDLE_PRIORITY + 1U)
#endif

static owlink_t s_wifi;
static StackType_t s_wifi_stack[WIFI_TASK_STACK_WORDS];
static StaticTask_t s_wifi_tcb;
static rtosal_freertos_mutex_t s_wifi_mutex; /* the manager's lock, in our memory */

/* The manager's events, one log line each. Runs in the manager's task. */
static void wifi_event(void *user, const owlink_event_t *event)
{
  owlink_info_t info;

  (void)user;
  printf("WIFI %s", owlink_event_name(event->id));
  if (event->reason != OWLINK_REASON_NONE)
  {
    printf(" reason=%s", owlink_reason_name(event->reason));
  }
  if (event->id == OWLINK_EVENT_FAILED)
  {
    printf(" code=%ld retry_ms=%lu", (long)event->raw, (unsigned long)event->retry_ms);
  }
  printf(" ssid=%s\n", event->ssid);
  if (event->id == OWLINK_EVENT_CONNECTED)
  {
    (void)owlink_get_info(&s_wifi, &info);
    printf("WiFi connected. IP: %u.%u.%u.%u\n", (unsigned int)info.ip[0],
           (unsigned int)info.ip[1], (unsigned int)info.ip[2], (unsigned int)info.ip[3]);
  }
}

/* One status line to the serial output. */
static void print_line(void *ctx, const char *line)
{
  (void)ctx;
  printf("%s\n", line);
}

/* The manager's task: the store first, then the chip and the manager, as examples/pico/freertos
 * (it sleeps until the time owlink_poll() returned, or the port's wake). */
static void wifi_task(void *arg)
{
  example_setup_t setup;
  owlink_port_t port;
  owlink_result_t result;
  TaskHandle_t self;
  uint32_t wait_ms;
  uint64_t status_due_us;
  int key;

  (void)arg;
  example_store_setup(&setup);
  if (cyw43_arch_init() != 0)
  {
    printf("cyw43_arch_init failed\n");
  }
  else if ((result = owlink_pico_w_port(&port)) != OWLINK_OK)
  {
    printf("owlink_pico_w_port failed: %s\n", owlink_result_name(result));
  }
  else if ((result = owlink_init_networks_bssid(&s_wifi, &port, setup.config, setup.networks,
                                                setup.bssids, setup.count)) != OWLINK_OK)
  {
    printf("owlink_init_networks_bssid failed: %s\n", owlink_result_name(result));
  }
  else if ((result = owlink_set_lock(&s_wifi, rtosal_freertos_lock,
                                     rtosal_freertos_mutex_create_static(&s_wifi_mutex))) !=
           OWLINK_OK)
  {
    printf("owlink_set_lock failed: %s\n", owlink_result_name(result));
  }
  else
  {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    cyw43_arch_enable_sta_mode();
    self = rtosal_freertos_wake_self();
    if ((self != NULL) && (owlink_pico_w_set_wake(rtosal_freertos_wake, self) != OWLINK_OK))
    {
      printf("no wake hook: polling only\n");
    }
    (void)owlink_start(&s_wifi);

    status_due_us = time_us_64() + STATUS_PERIOD_US;
    for (;;)
    {
      wait_ms = owlink_poll(&s_wifi);
      if (time_us_64() >= status_due_us)
      {
        (void)owlink_status_lines(&s_wifi, print_line, NULL);
        printf("\n");
        status_due_us += STATUS_PERIOD_US;
      }
      key = getchar_timeout_us(0U); /* returns at once; the wait below is at most a poll period */
      if (key != PICO_ERROR_TIMEOUT)
      {
        example_store_command(key);
      }
      if (rtosal_freertos_wait(wait_ms))
      {
        (void)owlink_wake(&s_wifi);
      }
    }
  }
  vTaskDelete(NULL); /* only when the chip or the manager could not start */
}

int main(void)
{
  stdio_init_all();
  printf("\nOpenWiFiLink storage example (FreeRTOS)\n");

  if (xTaskCreateStatic(wifi_task, "owlink", WIFI_TASK_STACK_WORDS, NULL, WIFI_TASK_PRIORITY,
                        s_wifi_stack, &s_wifi_tcb) == NULL)
  {
    printf("WiFi task could not start\n");
  }
  else
  {
    vTaskStartScheduler(); /* does not return */
  }

  return -1;
}
