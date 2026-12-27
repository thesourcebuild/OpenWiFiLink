/**
 * @file main.c
 * @brief OpenWiFiLink's storage example on the Pico W / Pico 2 W, bare metal (Pico SDK): the
 *        networks and the configuration come from the store on the board's flash, or the
 *        defaults (example_store.c); then the board stays on your network, logs every event
 *        and prints the status lines every 30 s over USB serial. Type s to save, e to erase.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/cyw43_arch.h"
#include "owlink.h"
#include "owlink_pico_w.h"
#include "owlink_status.h"
#include "example_store.h"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000U

/* How long main() waits for a USB serial monitor. */
#define USB_WAIT_MS 3000U

static owlink_t s_wifi;

static uint32_t now_ms(void)
{
  return to_ms_since_boot(get_absolute_time());
}

/* The manager's events, one log line each. Runs inside owlink_poll(), in the superloop. */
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

int main(void)
{
  int exit_code = -1; /* main() returns only when the WiFi chip or the manager can't start */
  example_setup_t setup;
  owlink_result_t result;
  owlink_port_t port;
  uint32_t start;
  uint32_t status_ms;

  stdio_init_all();
  start = now_ms();
  while (!stdio_usb_connected() && ((now_ms() - start) < USB_WAIT_MS))
  {
    /* waiting for a USB serial monitor */
  }
  printf("\nOpenWiFiLink storage example\n");

  /* The store first: what the manager starts with. */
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
  else
  {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    cyw43_arch_enable_sta_mode();
    (void)owlink_start(&s_wifi);

    /* Superloop: nothing blocks (owlink_poll() limits its own rate; the key read returns at
     * once). */
    status_ms = now_ms();
    while (true)
    {
      int key;

      (void)owlink_poll(&s_wifi);
      key = getchar_timeout_us(0U);
      if (key != PICO_ERROR_TIMEOUT)
      {
        example_store_command(key);
      }
      if ((now_ms() - status_ms) >= STATUS_PERIOD_MS)
      {
        status_ms = now_ms();
        (void)owlink_status_lines(&s_wifi, print_line, NULL);
        printf("\n");
      }
    }
  }

  return exit_code;
}
