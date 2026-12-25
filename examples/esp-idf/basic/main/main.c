/**
 * @file main.c
 * @brief OpenWiFiLink on ESP-IDF: keeps the board on your Wi-Fi network, logs every event
 *        and prints the status lines every 30 s on the console.
 *
 * SPDX-License-Identifier: MIT
 */

#include "soc/soc_caps.h"

#if !SOC_WIFI_SUPPORTED
#error "This example needs a target with WiFi (e.g. ESP32, ESP32-S2/S3, ESP32-C3/C6): this target has none."
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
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
#include "owlink_esp_idf.h"
#include "rtosal_freertos.h"
#include "owlink_status.h"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000U

/* The manager's task. Its stack holds the event callback's and the status lines' printf(). */
#ifndef WIFI_TASK_STACK_BYTES
#define WIFI_TASK_STACK_BYTES 4096
#endif
#ifndef WIFI_TASK_PRIORITY
#define WIFI_TASK_PRIORITY 5
#endif

static owlink_t s_wifi;

/* Your networks: the second only when WIFI_SSID2 is set. */
static const owlink_network_t s_networks[2] = {{WIFI_SSID, WIFI_PASSWORD},
                                               {WIFI_SSID2, WIFI_PASSWORD2}};

/* A scan came before the coming join (the callback prints its results then). */
static bool s_scanned = false;

/* The defaults, with a scan first and the stronger network joined, and a ping to the gateway
 * every 30 s while connected. */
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

/* One status line to the console. */
static void print_line(void *ctx, const char *line)
{
  (void)ctx;
  printf("%s\n", line);
}

/* The manager's own task. It blocks until the time owlink_poll() returns
 * (rtosal_freertos_wait(): rounded up to ticks, at least one, so it never spins), or until
 * the port's wake hook signals a Wi-Fi or IP event; then owlink_wake() makes the next poll
 * run at once, so the manager reacts to the event without waiting for its poll period. The
 * status lines are due every STATUS_PERIOD_MS on esp_timer's clock, checked on each pass:
 * no task sleeps for them. */
static void wifi_task(void *arg)
{
  uint32_t wait_ms;
  int64_t status_due_us = esp_timer_get_time() + ((int64_t)STATUS_PERIOD_MS * 1000);
  TaskHandle_t self = rtosal_freertos_wake_self(); /* this task: it waits below */

  (void)arg;
  /* The hook runs in ESP-IDF's event-loop task: the task variant of the wake. Without a
   * handle the task still polls on the poll's time, only never woken early. */
  if (self != NULL)
  {
    owlink_esp_idf_set_wake(rtosal_freertos_wake, self);
  }
  for (;;)
  {
    wait_ms = owlink_poll(&s_wifi);
    if (esp_timer_get_time() >= status_due_us)
    {
      (void)owlink_status_lines(&s_wifi, print_line, NULL);
      printf("\n");
      status_due_us += (int64_t)STATUS_PERIOD_MS * 1000;
    }
    if (rtosal_freertos_wait(wait_ms))
    {
      (void)owlink_wake(&s_wifi);
    }
  }
}

void app_main(void)
{
  owlink_port_t port;
  owlink_result_t result;
  bool wifi_running = false;

  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
  {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  /* The station netif, created by the port after its own event handler: the port then sees
   * a disconnect before the netif clears the address. */
  (void)owlink_esp_idf_create_sta_netif();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  /* Right after esp_wifi_init(): the WiFi configuration (the mode included) stays in RAM.
   * OWLINK_ERR_NOT_INIT if the netif wasn't created or esp_wifi_init() wasn't called. */
  if ((result = owlink_esp_idf_port(&port)) != OWLINK_OK)
  {
    printf("owlink_esp_idf_port failed: %s\n", owlink_result_name(result));
  }
  else if ((result = owlink_init_networks(&s_wifi, &port, example_config(), s_networks,
                                          (WIFI_SSID2[0] != '\0') ? 2U : 1U)) != OWLINK_OK)
  {
    printf("owlink_init_networks failed: %s\n", owlink_result_name(result));
  }
  /* The lock before the manager's task starts: app_main sets it up, that task polls, and
   * owlink_status_lines() would be safe from any other task too. OpenRTOSAL's adapter is the
   * hook itself; owlink_set_lock() tries it once (app_main runs in a task), and a NULL from
   * rtosal_freertos_mutex_create_static() fails that try: OWLINK_ERR_LOCK. */
  else if ((result = owlink_set_lock(&s_wifi, rtosal_freertos_lock,
                                     rtosal_freertos_mutex_create_static(&s_wifi_mutex))) !=
           OWLINK_OK)
  {
    printf("owlink_set_lock failed: %s\n", owlink_result_name(result));
  }
  else
  {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
    ESP_ERROR_CHECK(esp_wifi_start());
    printf("Connecting to %s ...\n", WIFI_SSID);
    (void)owlink_start(&s_wifi);
    wifi_running = (xTaskCreate(wifi_task, "owlink", WIFI_TASK_STACK_BYTES, NULL,
                                WIFI_TASK_PRIORITY, NULL) == pdPASS);
    if (!wifi_running)
    {
      printf("WiFi task could not start\n");
    }
  }
  /* app_main returns: the manager's task runs on (it prints the status lines too). */
}
