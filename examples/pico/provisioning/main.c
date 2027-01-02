/**
 * @file main.c
 * @brief OpenWiFiLink's provisioning example on the Pico W / Pico 2 W, bare metal (Pico SDK): the
 *        networks come from the store on the board's flash. With nothing saved a setup session
 *        starts at once: join the access point OpenWiFiLink-XXXX (password AP_PASSWORD) and the
 *        setup page pops up, or send the network over Improv Wi-Fi on the USB serial port (the
 *        owlink_provisioning_uart target: on uart1, GP4 TX, GP5 RX). A button from GP15 to GND
 *        starts a session, and so does a minute without a connection. The network is tried
 *        first and saved only when it joins, with the page's two fields (device name, MQTT
 *        server); the page also lists, reorders and forgets the saved networks.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "owlink.h"
#include "owlink_pico_w.h"
#include "owlink_status.h"
#include "extensions/storage/owlink_store.h"
#include "extensions/storage/pico_sdk/owlink_store_pico_flash.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/pico_sdk/owlink_prov_pico.h"
#if defined(OWLINK_EXAMPLE_IMPROV_UART) && OWLINK_EXAMPLE_IMPROV_UART
#include "extensions/provisioning/serial/owlink_prov_uart_rp2.h"
#else
#include "pico/stdio_usb.h"
#define OWLINK_EXAMPLE_IMPROV_UART 0
#endif
#ifndef OWLINK_DEBUG_PROV_TRACE
#define OWLINK_DEBUG_PROV_TRACE 0
#endif

/* The setup access point's password (8 to 63 characters; NULL would make it open). */
#define AP_PASSWORD "owlink-setup"

/* A button from this GPIO to GND starts a session. */
#define BUTTON_GPIO 15U

/* How often the status lines are printed, and how long main() waits for a USB monitor. */
#define STATUS_PERIOD_MS 30000U
#define USB_WAIT_MS 3000U

static owlink_t s_wifi;
static owlink_config_t s_app_config; /* the firmware's configuration */
static owlink_store_t s_store;
static owlink_store_data_t s_data;
static owlink_store_pico_flash_t s_flash;
static owlink_prov_t s_prov;
static owlink_prov_pico_t s_pico;
#if OWLINK_EXAMPLE_IMPROV_UART
static owlink_prov_uart_rp2_t s_uart;
#endif

static const char *const s_prov_events[] = {"STARTED", "TRYING", "SAVED",  "CONNECTED",
                                            "FAILED",  "STOPPED", "VALUES", "NETWORKS"};
static const char *const s_prov_reasons[] = {"NONE", "APP", "CANT_CONNECT"};
static const char *const s_prov_fails[] = {"NONE", "JOIN", "TIMEOUT", "REFUSED", "ABANDONED"};

/* The setup page's two fields, saved with the networks under their keys. */
static const owlink_prov_field_t s_fields[] = {
    {"name", "Device name", OWLINK_PROV_FIELD_TEXT, 32U, true, "e.g. lamp-1"},
    {"mqtt", "MQTT server", OWLINK_PROV_FIELD_TEXT, 63U, false, "e.g. broker.local"}};

static uint32_t now_ms(void)
{
  return to_ms_since_boot(get_absolute_time());
}

/* The application's check of the fields, in the poll (it never blocks): the device name becomes
 * a host name. NULL accepts; a message refuses, shown for field *bad. */
static const char *check_fields(void *user, const char *const values[], uint8_t count,
                                uint8_t *bad)
{
  const char *name = values[0];
  const char *why = NULL;
  size_t i;

  (void)user;
  (void)count;
  for (i = 0U; (name[i] != '\0') && (why == NULL); i++)
  {
    char c = name[i];

    if (!(((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
          ((c >= '0') && (c <= '9')) || ((c == '-') && (i > 0U))))
    {
      why = "letters, digits and - only";
      *bad = 0U;
    }
  }
  return why;
}

/* The fields' values as the handler holds them (the store's, current). */
static void print_values(void)
{
  const char *name = owlink_prov_value(&s_prov, "name");
  const char *mqtt = owlink_prov_value(&s_prov, "mqtt");

  printf("values: name=%s mqtt=%s\n", (name != NULL) ? name : "(none)",
         (mqtt != NULL) ? mqtt : "(none)");
}

#if OWLINK_DEBUG_PROV_TRACE
/* The trace build (CMake -DOWLINK_DEBUG_PROV_TRACE=ON) also prints the setup page's connections
 * and the devices on the access point, when they change. */
static void trace_counts(void)
{
  static uint32_t last_ms;
  static owlink_prov_lwip_stats_t last;
  static int last_stas = -1;
  static uint8_t macs[10U * 6U];
  owlink_prov_lwip_stats_t st;
  int stas = 10;

  if ((now_ms() - last_ms) >= 500U)
  {
    last_ms = now_ms();
    cyw43_arch_lwip_begin();
    cyw43_wifi_ap_get_stas(&cyw43_state, &stas, macs);
    cyw43_arch_lwip_end();
    if ((owlink_prov_lwip_stats(&s_pico.lwip, &st) == OWLINK_OK) &&
        ((memcmp(&st, &last, sizeof(st)) != 0) || (stas != last_stas)))
    {
      last = st;
      last_stas = stas;
      printf("PROV net: %d on the access point; connections %lu accepted, %lu refused, "
             "%lu closed, %lu aborted, %lu reset\n", stas, (unsigned long)st.accepted,
             (unsigned long)st.refused, (unsigned long)st.closed, (unsigned long)st.aborted,
             (unsigned long)st.reset);
    }
  }
}
#endif

/* The manager's events, one log line each (inside owlink_poll(), in the superloop). */
static void wifi_event(void *user, const owlink_event_t *event)
{
  (void)user;
  printf("WIFI %s", owlink_event_name(event->id));
  if (event->reason != OWLINK_REASON_NONE)
  {
    printf(" reason=%s", owlink_reason_name(event->reason));
  }
  printf(" ssid=%s\n", event->ssid);
}

/* The handler's events (inside owlink_prov_poll(), in the superloop). */
static void prov_event(const owlink_prov_event_t *e, void *user)
{
  (void)user;
  printf("PROV %s", s_prov_events[e->id]);
  if (e->id == OWLINK_PROV_EVENT_STARTED)
  {
    printf(" reason=%s", s_prov_reasons[e->reason]);
  }
  if (e->ssid != NULL)
  {
    printf(" ssid=%s", e->ssid);
  }
  if (e->id == OWLINK_PROV_EVENT_FAILED)
  {
    printf(" why=%s", s_prov_fails[e->fail]);
    if (e->fail == OWLINK_PROV_FAIL_JOIN)
    {
      printf(" reason=%s", owlink_reason_name(e->join_reason));
    }
  }
  if ((e->id == OWLINK_PROV_EVENT_CONNECTED) || (e->id == OWLINK_PROV_EVENT_STOPPED) ||
      (e->id == OWLINK_PROV_EVENT_VALUES) || (e->id == OWLINK_PROV_EVENT_NETWORKS))
  {
    printf(" result=%s", owlink_result_name(e->result));
  }
  printf("\n");
  if (e->id == OWLINK_PROV_EVENT_VALUES)
  {
    print_values();
  }
}

/* Called once when the handler initialises the manager itself (nothing was saved). */
static void on_ready(owlink_t *m, void *user)
{
  (void)user;
  (void)owlink_set_event_cb(m, wifi_event, NULL);
}

static void print_line(void *ctx, const char *line)
{
  (void)ctx;
  printf("%s\n", line);
}

int main(void)
{
  int exit_code = -1; /* main() returns only when the WiFi chip or the handler can't start */
  owlink_store_backend_t backend;
  owlink_port_t port;
  owlink_prov_port_t pport;
  owlink_prov_serial_t serial;
  owlink_prov_config_t pcfg;
  owlink_prov_setup_t setup = {0};
  owlink_result_t result;
  owlink_result_t stored;
  bool saved;
  bool was_pressed = false;
  uint32_t start;
  uint32_t status_ms;

  stdio_init_all();
#if !OWLINK_EXAMPLE_IMPROV_UART
  start = now_ms();
  while (!stdio_usb_connected() && ((now_ms() - start) < USB_WAIT_MS))
  {
    /* waiting for a USB serial monitor */
  }
#endif
  printf("\nOpenWiFiLink provisioning example\n");
  gpio_init(BUTTON_GPIO);
  gpio_set_dir(BUTTON_GPIO, GPIO_IN);
  gpio_pull_up(BUTTON_GPIO);
  (void)owlink_config_defaults(&s_app_config);
  s_app_config.inet_period_ms = 30000U; /* a DNS probe every 30 s: INTERNET_UP / _DOWN */
  s_app_config.inet_host = "example.com";

  /* The store: what the manager starts with, if anything was saved. */
  (void)owlink_store_pico_flash(&backend, &s_flash, OWLINK_STORE_PICO_FLASH_OFFSET);
  stored = owlink_store_open(&s_store, &backend, NULL, NULL, &s_data);
  saved = (stored == OWLINK_OK);
  printf("store: %s\n", owlink_result_name(stored));

  if (cyw43_arch_init() != 0)
  {
    printf("cyw43_arch_init failed\n");
  }
  else if ((result = owlink_pico_w_port(&port)) != OWLINK_OK)
  {
    printf("owlink_pico_w_port failed: %s\n", owlink_result_name(result));
  }
  else if (saved && ((result = owlink_init_networks_bssid(
                          &s_wifi, &port, s_data.has_config ? &s_data.config : &s_app_config,
                          s_data.networks, s_data.bssids, s_data.count)) != OWLINK_OK))
  {
    printf("owlink_init_networks_bssid failed: %s\n", owlink_result_name(result));
  }
  else
  {
    cyw43_arch_enable_sta_mode();
    if (saved)
    {
      (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
      (void)owlink_start(&s_wifi);
    }
    (void)owlink_prov_pico_port(&s_pico, &pport);
#if OWLINK_EXAMPLE_IMPROV_UART
    result = owlink_prov_uart_rp2_init(&s_uart, &serial, uart1, 4U, 5U, 115200U);
#else
    result = owlink_prov_serial_pico_usb(&serial);
#endif
    (void)owlink_prov_config_defaults(&pcfg);
    pcfg.ap_password = AP_PASSWORD;
    pcfg.cant_connect_ms = 60000U;
    pcfg.timeout_ms = 600000U;
    /* A minute after a join: the Pico W's chip can stall a phone's traffic for about 30 s as the
     * station joins, and the page catches up once the phone reconnects. */
    pcfg.ap_linger_ms = 60000U;
    pcfg.page_title = "OpenWiFiLink example";
    pcfg.fields = s_fields;
    pcfg.field_count = (uint8_t)(sizeof(s_fields) / sizeof(s_fields[0]));
    pcfg.check = check_fields;
    setup.m = &s_wifi;
    setup.port = &port;
    setup.config = s_data.has_config ? &s_data.config : &s_app_config;
    setup.networks = saved ? s_data.networks : NULL;
    setup.bssids = saved ? s_data.bssids : NULL;
    setup.count = saved ? s_data.count : 0U;
    setup.store = ((stored == OWLINK_OK) || (stored == OWLINK_ERR_NO_ENTRY)) ? &s_store : NULL;
    setup.prov_port = &pport;
    setup.serial = (result == OWLINK_OK) ? &serial : NULL;
    setup.cfg = &pcfg;
    setup.ready = on_ready;
    if ((result = owlink_prov_init(&s_prov, &setup)) != OWLINK_OK)
    {
      printf("owlink_prov_init failed: %s\n", owlink_result_name(result));
    }
    else
    {
      (void)owlink_prov_set_event_cb(&s_prov, prov_event, NULL);
      print_values();
      if (!saved)
      {
        (void)owlink_prov_start(&s_prov); /* nothing saved: a session at once */
      }

      /* Superloop: nothing blocks. The handler is polled right after the manager, every pass. */
      status_ms = now_ms();
      while (true)
      {
        bool pressed = !gpio_get(BUTTON_GPIO);

        (void)owlink_poll(&s_wifi);
        (void)owlink_prov_poll(&s_prov);
#if OWLINK_DEBUG_PROV_TRACE
        trace_counts();
#endif
        if (pressed && !was_pressed)
        {
          (void)owlink_prov_start(&s_prov);
        }
        was_pressed = pressed;
        if ((now_ms() - status_ms) >= STATUS_PERIOD_MS)
        {
          status_ms = now_ms();
          if (owlink_status_lines(&s_wifi, print_line, NULL) == OWLINK_OK)
          {
            printf("\n");
          }
        }
      }
    }
  }

  return exit_code;
}
