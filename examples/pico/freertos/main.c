/**
 * @file main.c
 * @brief OpenWiFiLink on the Pico W / Pico 2 W under FreeRTOS (Pico SDK): keeps the board on
 *        your Wi-Fi network, logs every event and prints the status lines every 30 s over USB
 *        serial. The manager's task sleeps on its task notification: the port wakes it when
 *        the station's link or address changes, and otherwise it sleeps until the time
 *        owlink_poll() returned. Nothing here waits with vTaskDelay() or sleep_ms().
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
/* Your network, in a file git ignores: copy wifi_credentials.example.h to wifi_credentials.h. */
#if defined(__has_include)
#if !__has_include("wifi_credentials.h")
#error "Copy wifi_credentials.example.h to wifi_credentials.h and set your network"
#endif
#endif
#include "wifi_credentials.h"
#include "owlink.h"
#include "owlink_pico_w.h"
#include "owlink_status.h"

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

/* The manager's events, as one log line each, and the address once connected. Runs in the
 * manager's task (inside owlink_poll()). */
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
  printf(" ssid=%s\n", event->ssid); /* the network the event concerns; never NULL */

  if (event->id == OWLINK_EVENT_CONNECTED)
  {
    owlink_get_info(&s_wifi, &info);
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

/* The manager's own task. cyw43_arch_init() runs here: under FreeRTOS it needs the scheduler.
 * The task blocks on its task notification until the time owlink_poll() returns (at least one
 * tick: pdMS_TO_TICKS() of a few ms can be 0, which would spin), or until the port wakes it on
 * a change of the station's link or address; then owlink_wake() makes the next poll run at
 * once, so the manager reacts without waiting for its poll period. The status lines are due
 * every STATUS_PERIOD_US on the SDK's microsecond clock, checked on each pass: no task sleeps
 * for them. */
static void wifi_task(void *arg)
{
  owlink_port_t port;
  TickType_t ticks;
  uint64_t status_due_us;

  (void)arg;
  if (cyw43_arch_init() != 0)
  {
    printf("cyw43_arch_init failed\n");
  }
  else
  {
    owlink_pico_w_port(&port);
    if (!owlink_init(&s_wifi, &port, NULL, WIFI_SSID, WIFI_PASSWORD))
    {
      printf("owlink_init failed\n");
    }
    else
    {
      owlink_set_event_cb(&s_wifi, wifi_event, NULL);
      /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
      cyw43_arch_enable_sta_mode();
      owlink_pico_w_notify_task(xTaskGetCurrentTaskHandle());
      printf("Connecting to %s ...\n", WIFI_SSID);
      owlink_start(&s_wifi);

      status_due_us = time_us_64() + STATUS_PERIOD_US;
      for (;;)
      {
        ticks = pdMS_TO_TICKS(owlink_poll(&s_wifi));
        if (time_us_64() >= status_due_us)
        {
          owlink_status_lines(&s_wifi, print_line, NULL);
          printf("\n");
          status_due_us += STATUS_PERIOD_US;
        }
        if (ulTaskNotifyTake(pdTRUE, (ticks == 0U) ? 1U : ticks) != 0U)
        {
          printf("WIFI WAKE\n"); /* woken by the port, not by the poll's time */
          owlink_wake(&s_wifi);
        }
      }
    }
  }
  vTaskDelete(NULL); /* only when the chip or the manager could not start */
}

int main(void)
{
  stdio_init_all();
  printf("\nOpenWiFiLink FreeRTOS example\n");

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
