/**
 * @file main.c
 * @brief wifi_conn_mgr on ESP-IDF: keeps the board on your Wi-Fi network, logs every event
 *        and prints the status lines every 30 s on the console.
 *
 * SPDX-License-Identifier: MIT
 */

#include "soc/soc_caps.h"

#if !SOC_WIFI_SUPPORTED
#error "This example needs a target with WiFi (e.g. ESP32, ESP32-S2/S3, ESP32-C3/C6): this target has none."
#endif

#include <stdbool.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
/* Your network, in a file git ignores: copy wifi_credentials.example.h to wifi_credentials.h. */
#if defined(__has_include)
#if !__has_include("wifi_credentials.h")
#error "Copy wifi_credentials.example.h to wifi_credentials.h and set your network"
#endif
#endif
#include "wifi_credentials.h"
#include "wifi_conn_mgr.h"
#include "wifi_conn_mgr_esp_idf.h"
#include "wifi_conn_mgr_status.h"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000U

/* The manager's task. Its stack holds the event callback's printf(). */
#ifndef WIFI_TASK_STACK_BYTES
#define WIFI_TASK_STACK_BYTES 4096
#endif
#ifndef WIFI_TASK_PRIORITY
#define WIFI_TASK_PRIORITY 5
#endif

static wifi_conn_mgr_t s_wifi;

/* The manager's events, as one log line each, and the address once connected. Runs in the
 * manager's task (inside wifi_conn_mgr_poll()). */
static void wifi_event(void *user, const wifi_conn_mgr_event_t *event)
{
  wifi_conn_mgr_info_t info;

  (void)user;
  printf("WIFI %s", wifi_conn_mgr_event_name(event->id));
  if (event->reason != WIFI_CONN_MGR_REASON_NONE)
  {
    printf(" reason=%s", wifi_conn_mgr_reason_name(event->reason));
  }
  if (event->id == WIFI_CONN_MGR_EVENT_FAILED)
  {
    printf(" code=%ld retry_ms=%lu", (long)event->raw, (unsigned long)event->retry_ms);
  }
  printf("\n");

  if (event->id == WIFI_CONN_MGR_EVENT_CONNECTED)
  {
    wifi_conn_mgr_get_info(&s_wifi, &info);
    printf("WiFi connected. IP: %u.%u.%u.%u\n", (unsigned int)info.ip[0],
           (unsigned int)info.ip[1], (unsigned int)info.ip[2], (unsigned int)info.ip[3]);
  }
}

/* The manager's own task: sleep the time wifi_conn_mgr_poll() asks for, at least one tick
 * (pdMS_TO_TICKS() of a few ms can be 0, which would spin). */
static void wifi_task(void *arg)
{
  TickType_t ticks;

  (void)arg;
  for (;;)
  {
    ticks = pdMS_TO_TICKS(wifi_conn_mgr_poll(&s_wifi));
    vTaskDelay((ticks == 0U) ? 1U : ticks);
  }
}

/* One status line to the console. */
static void print_line(void *ctx, const char *line)
{
  (void)ctx;
  printf("%s\n", line);
}

void app_main(void)
{
  wifi_conn_mgr_port_t port;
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
  (void)wifi_conn_mgr_esp_idf_create_sta_netif();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  /* Right after esp_wifi_init(): the WiFi configuration (the mode included) stays in RAM.
   * It fails if the netif wasn't created. */
  if (!wifi_conn_mgr_esp_idf_port(&port))
  {
    printf("WiFi port init failed\n");
  }
  else if (!wifi_conn_mgr_init(&s_wifi, &port, NULL, WIFI_SSID, WIFI_PASSWORD))
  {
    printf("wifi_conn_mgr_init failed\n");
  }
  else
  {
    wifi_conn_mgr_set_event_cb(&s_wifi, wifi_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
    ESP_ERROR_CHECK(esp_wifi_start());
    printf("Connecting to %s ...\n", WIFI_SSID);
    wifi_conn_mgr_start(&s_wifi);
    wifi_running = (xTaskCreate(wifi_task, "wifi_conn_mgr", WIFI_TASK_STACK_BYTES, NULL,
                                WIFI_TASK_PRIORITY, NULL) == pdPASS);
    if (!wifi_running)
    {
      printf("WiFi task could not start\n");
    }
  }

  /* The status lines read the manager under its lock, so this task can print them while the
   * manager's task runs it. */
  while (wifi_running)
  {
    vTaskDelay(pdMS_TO_TICKS(STATUS_PERIOD_MS));
    wifi_conn_mgr_status_lines(&s_wifi, print_line, NULL);
    printf("\n");
  }
}
