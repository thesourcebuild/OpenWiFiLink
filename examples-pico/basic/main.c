/**
 * @file main.c
 * @brief wifi_conn_mgr on the Pico W / Pico 2 W (Pico SDK): keeps the board on your Wi-Fi
 *        network, logs every event and prints the status lines every 30 s over USB serial.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/cyw43_arch.h"
/* Your network, in a file git ignores: copy wifi_credentials.example.h to wifi_credentials.h. */
#if defined(__has_include)
#if !__has_include("wifi_credentials.h")
#error "Copy wifi_credentials.example.h to wifi_credentials.h and set your network"
#endif
#endif
#include "wifi_credentials.h"
#include "wifi_conn_mgr.h"
#include "wifi_conn_mgr_pico_w.h"
#include "wifi_conn_mgr_status.h"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000U

/* How long main() waits for a USB serial monitor. */
#define USB_WAIT_MS 3000U

static wifi_conn_mgr_t s_wifi;

static uint32_t now_ms(void)
{
  return to_ms_since_boot(get_absolute_time());
}

/* The manager's events, as one log line each, and the address once connected. Runs inside
 * wifi_conn_mgr_poll(), in the superloop. */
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

/* One status line to the serial output. */
static void print_line(void *ctx, const char *line)
{
  (void)ctx;
  printf("%s\n", line);
}

int main(void)
{
  int result = -1; /* main() returns only when the WiFi chip could not be initialised */
  wifi_conn_mgr_port_t port;
  uint32_t start;
  uint32_t status_ms;

  stdio_init_all();
  start = now_ms();
  while (!stdio_usb_connected() && ((now_ms() - start) < USB_WAIT_MS))
  {
    /* waiting for a USB serial monitor */
  }
  printf("\nwifi_conn_mgr basic example\n");

  if (cyw43_arch_init() != 0)
  {
    printf("cyw43_arch_init failed\n");
  }
  else
  {
    wifi_conn_mgr_pico_w_port(&port);
    if (!wifi_conn_mgr_init(&s_wifi, &port, NULL, WIFI_SSID, WIFI_PASSWORD))
    {
      printf("wifi_conn_mgr_init failed\n");
    }
    else
    {
      wifi_conn_mgr_set_event_cb(&s_wifi, wifi_event, NULL);
      /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
      cyw43_arch_enable_sta_mode();
      printf("Connecting to %s ...\n", WIFI_SSID);
      wifi_conn_mgr_start(&s_wifi);

      /* Superloop: nothing blocks (wifi_conn_mgr_poll() limits its own rate). */
      status_ms = now_ms();
      while (true)
      {
        (void)wifi_conn_mgr_poll(&s_wifi);
        if ((now_ms() - status_ms) >= STATUS_PERIOD_MS)
        {
          status_ms = now_ms();
          wifi_conn_mgr_status_lines(&s_wifi, print_line, NULL);
          printf("\n");
        }
      }
    }
  }

  return result;
}
