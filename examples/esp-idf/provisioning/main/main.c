/**
 * @file main.c
 * @brief OpenWiFiLink's provisioning example on ESP-IDF: the networks come from the store in
 *        NVS. With nothing saved a setup session starts at once: join the access point
 *        OpenWiFiLink-XXXX (password AP_PASSWORD) and the setup page pops up, or send the
 *        network over Improv Wi-Fi on the console's serial port. The BOOT button starts a
 *        session, and so does a minute without a connection. The network is tried first and
 *        saved only when it joins, with the page's two fields (device name, MQTT server); the
 *        page also lists, reorders and forgets the saved networks.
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
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "owlink.h"
#include "owlink_esp_idf.h"
#include "owlink_status.h"
#include "rtosal_freertos.h"
#include "extensions/storage/owlink_store.h"
#include "extensions/storage/esp_idf/owlink_store_nvs.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/esp_idf/owlink_prov_esp_idf.h"

/* The setup access point's password (8 to 63 characters; NULL would make it open). */
#define AP_PASSWORD "owlink-setup"

/* The BOOT button. */
#if CONFIG_IDF_TARGET_ESP32C2 || CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C5 ||     \
    CONFIG_IDF_TARGET_ESP32C6 || CONFIG_IDF_TARGET_ESP32C61
#define BUTTON_GPIO GPIO_NUM_9
#else
#define BUTTON_GPIO GPIO_NUM_0
#endif

/* Improv on the console's port: USB-Serial-JTAG where it carries the console, else the console
 * UART. -DEXAMPLE_IMPROV_UART=1 takes the console UART on any chip. */
#ifndef EXAMPLE_IMPROV_UART
#if SOC_USB_SERIAL_JTAG_SUPPORTED && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#define EXAMPLE_IMPROV_UART 0
#else
#define EXAMPLE_IMPROV_UART 1
#endif
#endif
#ifndef CONFIG_ESP_CONSOLE_UART_NUM
#define CONFIG_ESP_CONSOLE_UART_NUM 0
#endif

#define STATUS_PERIOD_MS 30000U
#define WIFI_TASK_STACK_BYTES 6144
#define WIFI_TASK_PRIORITY 5

static owlink_t s_wifi;
static owlink_config_t s_app_config; /* the firmware's configuration */
static owlink_store_t s_store;
static owlink_store_data_t s_data;
static owlink_store_nvs_t s_nvs;
static owlink_prov_t s_prov;
static owlink_prov_esp_idf_t s_pctx;
static owlink_prov_esp_idf_serial_t s_serial_ctx;
static owlink_prov_serial_t s_serial;
static owlink_prov_config_t s_pcfg;
static owlink_prov_setup_t s_setup;
static owlink_port_t s_port;
static owlink_prov_port_t s_pport;
static rtosal_freertos_mutex_t s_wifi_mutex;
static volatile bool s_button_pressed; /* set by the BOOT button's interrupt */

static const char *const s_prov_events[] = {"STARTED", "TRYING", "SAVED",  "CONNECTED",
                                            "FAILED",  "STOPPED", "VALUES", "NETWORKS"};
static const char *const s_prov_reasons[] = {"NONE", "APP", "CANT_CONNECT"};
static const char *const s_prov_fails[] = {"NONE", "JOIN", "TIMEOUT", "REFUSED", "ABANDONED"};

/* The setup page's two fields, saved with the networks under their keys. */
static const owlink_prov_field_t s_fields[] = {
    {"name", "Device name", OWLINK_PROV_FIELD_TEXT, 32U, true, "e.g. lamp-1"},
    {"mqtt", "MQTT server", OWLINK_PROV_FIELD_TEXT, 63U, false, "e.g. broker.local"}};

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

/* The manager's events (in the provisioning task, inside owlink_poll()). */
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

/* The handler's events (inside owlink_prov_poll(), the same task). */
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

/* The BOOT button's falling edge: the press kept for the task, however long it waits. */
static void button_isr(void *arg)
{
  (void)arg;
  s_button_pressed = true;
}

/* The manager's lock and event hook: before it starts, whichever way it was initialised. */
static void manager_setup(owlink_t *m)
{
  (void)owlink_set_lock(m, rtosal_freertos_lock,
                        rtosal_freertos_mutex_create_static(&s_wifi_mutex));
  (void)owlink_set_event_cb(m, wifi_event, NULL);
}

/* Called once when the handler initialises the manager itself (nothing was saved). */
static void on_ready(owlink_t *m, void *user)
{
  (void)user;
  manager_setup(m);
}

static void print_line(void *ctx, const char *line)
{
  (void)ctx;
  printf("%s\n", line);
}

/* The provisioning task: the manager, then the handler, then a wait for the smaller of their
 * two waits (or the port's wake), on every pass. */
static void prov_task(void *arg)
{
  int64_t status_due_us = esp_timer_get_time() + ((int64_t)STATUS_PERIOD_MS * 1000);
  TaskHandle_t self = rtosal_freertos_wake_self();

  (void)arg;
  if (self != NULL)
  {
    owlink_esp_idf_set_wake(rtosal_freertos_wake, self);
  }
  for (;;)
  {
    uint32_t a = owlink_poll(&s_wifi);
    uint32_t b = owlink_prov_poll(&s_prov);

    if (s_button_pressed)
    {
      s_button_pressed = false;
      (void)owlink_prov_start(&s_prov);
    }
    if (esp_timer_get_time() >= status_due_us)
    {
      if (owlink_status_lines(&s_wifi, print_line, NULL) == OWLINK_OK)
      {
        printf("\n");
      }
      status_due_us += (int64_t)STATUS_PERIOD_MS * 1000;
    }
    if (rtosal_freertos_wait((a < b) ? a : b))
    {
      (void)owlink_wake(&s_wifi);
    }
  }
}

void app_main(void)
{
  owlink_store_backend_t backend;
  owlink_result_t result;
  owlink_result_t stored;
  owlink_result_t serial_result;
  bool saved;

  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
  {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  /* The station netif first (its port's handler ahead of ESP-IDF's), then the access point's. */
  (void)owlink_esp_idf_create_sta_netif();
  (void)owlink_prov_esp_idf_create_ap_netif();
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  gpio_reset_pin(BUTTON_GPIO);
  gpio_set_direction(BUTTON_GPIO, GPIO_MODE_INPUT);
  gpio_set_pull_mode(BUTTON_GPIO, GPIO_PULLUP_ONLY);
  gpio_set_intr_type(BUTTON_GPIO, GPIO_INTR_NEGEDGE);
  if (gpio_install_isr_service(0) == ESP_OK)
  {
    (void)gpio_isr_handler_add(BUTTON_GPIO, button_isr, NULL);
  }
  (void)owlink_config_defaults(&s_app_config);
  s_app_config.inet_period_ms = 30000U; /* a DNS probe every 30 s: INTERNET_UP / _DOWN */
  s_app_config.inet_host = "example.com";

  /* The store: what the manager starts with, if anything was saved. */
  (void)owlink_store_nvs(&backend, &s_nvs, NULL);
  stored = owlink_store_open(&s_store, &backend, NULL, NULL, &s_data);
  saved = (stored == OWLINK_OK);
  printf("store: %s\n", owlink_result_name(stored));

  if ((result = owlink_esp_idf_port(&s_port)) != OWLINK_OK)
  {
    printf("owlink_esp_idf_port failed: %s\n", owlink_result_name(result));
  }
  else if ((result = owlink_prov_esp_idf_port(&s_pctx, &s_pport)) != OWLINK_OK)
  {
    printf("owlink_prov_esp_idf_port failed: %s\n", owlink_result_name(result));
  }
  else if (saved && ((result = owlink_init_networks_bssid(
                          &s_wifi, &s_port, s_data.has_config ? &s_data.config : &s_app_config,
                          s_data.networks, s_data.bssids, s_data.count)) != OWLINK_OK))
  {
    printf("owlink_init_networks_bssid failed: %s\n", owlink_result_name(result));
  }
  else
  {
    if (saved)
    {
      manager_setup(&s_wifi);
    }
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    if (saved)
    {
      (void)owlink_start(&s_wifi);
    }
#if EXAMPLE_IMPROV_UART
    serial_result = owlink_prov_serial_esp_idf(&s_serial_ctx, &s_serial, OWLINK_PROV_ESP_IDF_UART,
                                               CONFIG_ESP_CONSOLE_UART_NUM);
#else
    serial_result = owlink_prov_serial_esp_idf(&s_serial_ctx, &s_serial,
                                               OWLINK_PROV_ESP_IDF_USB_SERIAL_JTAG, 0);
#endif
    printf("Improv's serial port: %s\n", owlink_result_name(serial_result));
    (void)owlink_prov_config_defaults(&s_pcfg);
    s_pcfg.ap_password = AP_PASSWORD;
    s_pcfg.cant_connect_ms = 60000U;
    s_pcfg.timeout_ms = 600000U;
    s_pcfg.page_title = "OpenWiFiLink example";
    s_pcfg.fields = s_fields;
    s_pcfg.field_count = (uint8_t)(sizeof(s_fields) / sizeof(s_fields[0]));
    s_pcfg.check = check_fields;
    s_setup.m = &s_wifi;
    s_setup.port = &s_port;
    s_setup.config = s_data.has_config ? &s_data.config : &s_app_config;
    s_setup.networks = saved ? s_data.networks : NULL;
    s_setup.bssids = saved ? s_data.bssids : NULL;
    s_setup.count = saved ? s_data.count : 0U;
    s_setup.store = ((stored == OWLINK_OK) || (stored == OWLINK_ERR_NO_ENTRY)) ? &s_store : NULL;
    s_setup.prov_port = &s_pport;
    s_setup.serial = (serial_result == OWLINK_OK) ? &s_serial : NULL;
    s_setup.cfg = &s_pcfg;
    s_setup.ready = on_ready;
    if ((result = owlink_prov_init(&s_prov, &s_setup)) != OWLINK_OK)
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
      if (xTaskCreate(prov_task, "owlink", WIFI_TASK_STACK_BYTES, NULL, WIFI_TASK_PRIORITY,
                      NULL) != pdPASS)
      {
        printf("the provisioning task could not start\n");
      }
    }
  }
  /* app_main returns: the provisioning task runs on. */
}
