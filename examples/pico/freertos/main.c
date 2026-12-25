/**
 * @file main.c
 * @brief OpenWiFiLink on the Pico W / Pico 2 W under FreeRTOS (Pico SDK): keeps the board on
 *        your Wi-Fi network, logs every event and prints the status lines every 30 s over USB
 *        serial. The manager is guarded by a static mutex and its task sleeps on its task
 *        notification, both through OpenRTOSAL's FreeRTOS adapter: the port's wake
 *        hook wakes the task when the station's link or address changes, and otherwise it
 *        sleeps until the time owlink_poll() returned. Nothing here waits with vTaskDelay()
 *        or sleep_ms().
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
/* The optional second network, which older wifi_credentials.h files don't have. */
#ifndef WIFI_SSID2
#define WIFI_SSID2 ""
#endif
#ifndef WIFI_PASSWORD2
#define WIFI_PASSWORD2 ""
#endif
#include "owlink.h"
#include "owlink_pico_w.h"
#include "rtosal_freertos.h"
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

/* Your networks: the second only when WIFI_SSID2 is set. */
static const owlink_network_t s_networks[2] = {{WIFI_SSID, WIFI_PASSWORD},
                                               {WIFI_SSID2, WIFI_PASSWORD2}};

/* A scan came before the coming join (the callback prints its results then). */
static bool s_scanned = false;

/* The defaults, with a scan first and the stronger network joined, and a ping to the gateway
 * every 30 s while connected (lwipopts.h needs LWIP_RAW). */
static const owlink_config_t *example_config(void)
{
  static owlink_config_t cfg;

  (void)owlink_config_defaults(&cfg);
  cfg.select = (uint8_t)OWLINK_SELECT_STRONGEST;
  cfg.health_period_ms = 30000U;
  return &cfg;
}

/* The scan the choice of network came from (owlink_get_scan_entry() takes no lock). */
static void print_scan(void)
{
  owlink_scan_entry_t entry;
  uint16_t i = 0U;

  while (owlink_get_scan_entry(&s_wifi, i, &entry) == OWLINK_OK)
  {
    printf("SCAN %s %d dBm channel %u\n", (entry.ssid[0] != '\0') ? entry.ssid : "(hidden)",
           (int)entry.rssi_dbm, (unsigned int)entry.channel);
    i++;
  }
}
static StackType_t s_wifi_stack[WIFI_TASK_STACK_WORDS];
static StaticTask_t s_wifi_tcb;
static rtosal_freertos_mutex_t s_wifi_mutex; /* the manager's lock, in our memory */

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
  if (event->id == OWLINK_EVENT_SCANNING)
  {
    s_scanned = true;
  }
  else if ((event->id == OWLINK_EVENT_JOINING) && s_scanned)
  {
    s_scanned = false;
    print_scan();
  }
  else
  {
    /* No scan to show. */
  }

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

/* The manager's own task. cyw43_arch_init() runs here: under FreeRTOS it needs the scheduler.
 * The task blocks until the time owlink_poll() returns (rtosal_freertos_wait(): rounded up
 * to ticks, at least one, so it never spins), or until the port's wake hook signals a change
 * of the station's link or address; then owlink_wake() makes the next poll run at once, so
 * the manager reacts without waiting for its poll period. The status lines are due every
 * STATUS_PERIOD_US on the SDK's microsecond clock, checked on each pass: no task sleeps for
 * them. */
static void wifi_task(void *arg)
{
  owlink_port_t port;
  owlink_result_t result;
  TaskHandle_t self;
  uint32_t wait_ms;
  uint64_t status_due_us;

  (void)arg;
  if (cyw43_arch_init() != 0)
  {
    printf("cyw43_arch_init failed\n");
  }
  else if ((result = owlink_pico_w_port(&port)) != OWLINK_OK)
  {
    printf("owlink_pico_w_port failed: %s\n", owlink_result_name(result));
  }
  else if ((result = owlink_init_networks(&s_wifi, &port, example_config(), s_networks,
                                          (WIFI_SSID2[0] != '\0') ? 2U : 1U)) != OWLINK_OK)
  {
    printf("owlink_init_networks failed: %s\n", owlink_result_name(result));
  }
  /* The lock before any other task can see the manager (here only this one uses it, but
   * owlink_status_lines() from another task would be safe too). OpenRTOSAL's adapter is the
   * hook itself; owlink_set_lock() tries it once, from this running task (a NULL from
   * rtosal_freertos_mutex_create_static() fails that try: OWLINK_ERR_LOCK). */
  else if ((result = owlink_set_lock(&s_wifi, rtosal_freertos_lock,
                                     rtosal_freertos_mutex_create_static(&s_wifi_mutex))) !=
           OWLINK_OK)
  {
    printf("owlink_set_lock failed: %s\n", owlink_result_name(result));
  }
  else
  {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
    cyw43_arch_enable_sta_mode();
    /* The wake: lwIP's netif callback runs in tasks here (pico_cyw43_arch_lwip_sys_freertos).
     * It wakes this task, which waits below. */
    self = rtosal_freertos_wake_self();
    if (self == NULL)
    {
      printf("no task handle: polling only\n");
    }
    else if ((result = owlink_pico_w_set_wake(rtosal_freertos_wake, self)) != OWLINK_OK)
    {
      printf("no wake hook (%s): LWIP_NETIF_EXT_STATUS_CALLBACK is off; polling only\n",
             owlink_result_name(result));
    }
    printf("Connecting to %s ...\n", WIFI_SSID);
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
      if (rtosal_freertos_wait(wait_ms))
      {
        printf("WIFI WAKE\n"); /* woken by the port, not by the poll's time */
        (void)owlink_wake(&s_wifi);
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
