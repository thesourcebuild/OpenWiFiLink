/**
 * @file main.c
 * @brief OpenWiFiLink on the Pico W / Pico 2 W (Pico SDK): keeps the board on your Wi-Fi
 *        network, logs every event and prints the status lines every 30 s over USB serial.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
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
/* The optional second network, which older wifi_credentials.h files don't have. */
#ifndef WIFI_SSID2
#define WIFI_SSID2 ""
#endif
#ifndef WIFI_PASSWORD2
#define WIFI_PASSWORD2 ""
#endif
#include "owlink.h"
#include "owlink_pico_w.h"
#include "owlink_status.h"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000U

/* How long main() waits for a USB serial monitor. */
#define USB_WAIT_MS 3000U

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

static uint32_t now_ms(void)
{
  return to_ms_since_boot(get_absolute_time());
}

/* The manager's events, as one log line each, and the address once connected. Runs inside
 * owlink_poll(), in the superloop. */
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

int main(void)
{
  int exit_code = -1; /* main() returns only when the WiFi chip or the manager can't start */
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
  printf("\nOpenWiFiLink basic example\n");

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
  else
  {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
    cyw43_arch_enable_sta_mode();
    printf("Connecting to %s ...\n", WIFI_SSID);
    (void)owlink_start(&s_wifi);

    /* Superloop: nothing blocks (owlink_poll() limits its own rate). */
    status_ms = now_ms();
    while (true)
    {
      (void)owlink_poll(&s_wifi);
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
