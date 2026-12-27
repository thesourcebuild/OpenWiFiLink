/**
 * @file storage.ino
 * @brief OpenWiFiLink's store on Arduino: the networks and the configuration live in the board's
 *        own storage (NVS on the ESP32, flash on the Pico W / Pico 2 W, data flash on the UNO R4).
 *        With nothing saved, the manager runs on the defaults (WIFI_SSID and WIFI_PASSWORD
 *        below), which the store never saves by itself: type s in the Serial Monitor to save
 *        them, e to erase (a factory reset). Status lines every 30 s (115200 baud).
 *
 * A provisioning step would save what the user entered instead. Set your network below.
 *
 * SPDX-License-Identifier: MIT
 */

/* The boards with an OpenWiFiLink port. */
#if !(defined(ARDUINO_ARCH_ESP32) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)) || \
      defined(ARDUINO_UNOWIFIR4))
#error "This example runs on an ESP32 (Arduino ESP32 core 3.0 or later), a Pico W / Pico 2 W (arduino-pico) or an UNO R4 WiFi."
#endif

#include <Arduino.h>
#if defined(USE_TINYUSB)
#include <Adafruit_TinyUSB.h>
#endif
#if defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h>
#else
#include <WiFi.h>
#endif

/* owlink_arduino.h first: the IDE finds the library by a header directly in its src/. */
#include <owlink.h>
#include <owlink_arduino.h>
#include <owlink_status.h>
#include "extensions/storage/owlink_store.h"
#include "extensions/storage/arduino/owlink_store_arduino.h"

/* Your network. */
#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000UL

/* How long setup() waits for a USB serial monitor. */
#define USB_WAIT_MS 3000UL

static owlink_t s_wifi;
static owlink_store_t s_store;
static owlink_store_data_t s_data; /* a record or the defaults: the manager borrows it */
static bool s_store_ok;            /* the store opened: s and e work */
static uint32_t s_status_ms = 0;

static void wifi_event(void *user, const owlink_event_t *event);
static void print_line(void *ctx, const char *line);

/* The application's defaults: your network and the default configuration. */
static owlink_result_t app_owlink_store_load_default(void *user, owlink_store_data_t *out) {
  static const owlink_network_t builtin[1] = {{WIFI_SSID, WIFI_PASSWORD}};
  owlink_config_t cfg;

  (void)user;
  (void)owlink_config_defaults(&cfg);
#if defined(ARDUINO_UNOWIFIR4)
  /* Every status read is a serial round trip to the WiFi module. */
  cfg.poll_period_ms = 250U;
#endif
  return owlink_store_data_fill(out, builtin, NULL, 1U, &cfg);
}

/* A key from the Serial Monitor: s saves what the manager runs with, e erases. */
static void store_command(int key) {
  owlink_result_t result;

  if ((key == 's') || (key == 'e')) {
    if (!s_store_ok) {
      Serial.println("STORE unavailable");
    } else if (key == 's') {
      result = owlink_store_save(&s_store, s_data.networks, s_data.bssids, s_data.count,
                                 s_data.has_config ? &s_data.config : NULL);
      Serial.print("STORE save: ");
      Serial.println(owlink_result_name(result));
    } else {
      result = owlink_store_erase(&s_store);
      Serial.print("STORE erase: ");
      Serial.print(owlink_result_name(result));
      Serial.println(" (the next boot runs on the defaults)");
    }
  }
}

void setup(void) {
  owlink_port_t port;
  owlink_store_backend_t backend;
  owlink_result_t result;
  uint32_t t0;

  Serial.begin(115200);
  t0 = (uint32_t)millis();
  while (!Serial && ((uint32_t)millis() - t0) < USB_WAIT_MS) {
    /* waiting for a USB serial monitor */
  }
  Serial.println();
  Serial.println("OpenWiFiLink storage example");

  /* The store first: what the manager starts with. */
  result = owlink_store_arduino(&backend);
  if (result == OWLINK_OK) {
    result = owlink_store_open(&s_store, &backend, app_owlink_store_load_default, NULL, &s_data);
  }
  s_store_ok = (result == OWLINK_OK) || (result == OWLINK_ERR_NO_ENTRY);
  if (result == OWLINK_OK) {
    Serial.print("STORE loaded record ");
    Serial.print((unsigned long)s_data.sequence);
    Serial.println(" (e erases)");
  } else if (s_store_ok && (s_data.count > 0U)) {
    Serial.println("STORE empty: running on the defaults (s saves them, e erases)");
  } else {
    /* The store can't be used (or the defaults failed): the defaults, without the store. */
    Serial.print("STORE unavailable: ");
    Serial.println(owlink_result_name(result));
    (void)app_owlink_store_load_default(NULL, &s_data);
  }

  /* The port first: it sets the core up (and, on ESP32, sees the first STA_START). */
  result = owlink_arduino_port(&port);
  if (result == OWLINK_OK) {
    result = owlink_init_networks_bssid(&s_wifi, &port, &s_data.config, s_data.networks,
                                        s_data.bssids, s_data.count);
  }
  if (result != OWLINK_OK) {
    Serial.print("WiFi manager could not start: ");
    Serial.println(owlink_result_name(result));
  } else {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
#if !defined(ARDUINO_UNOWIFIR4)
    WiFi.mode(WIFI_STA);
#endif
    (void)owlink_start(&s_wifi);
  }
}

void loop(void) {
  uint32_t now;

  (void)owlink_poll(&s_wifi);
  if (Serial.available() > 0) {  /* never waits */
    store_command(Serial.read());
  }
  now = (uint32_t)millis();
  if ((now - s_status_ms) >= STATUS_PERIOD_MS) {
    s_status_ms = now;
    (void)owlink_status_lines(&s_wifi, print_line, NULL);
    Serial.println();
  }
}

/* The manager's events, one log line each. Runs inside owlink_poll(), in loop(). */
static void wifi_event(void *user, const owlink_event_t *event) {
  (void)user;
  Serial.print("WIFI ");
  Serial.print(owlink_event_name(event->id));
  if (event->reason != OWLINK_REASON_NONE) {
    Serial.print(" reason=");
    Serial.print(owlink_reason_name(event->reason));
  }
  Serial.print(" ssid=");
  Serial.println(event->ssid);
  if (event->id == OWLINK_EVENT_CONNECTED) {
    Serial.print("WiFi connected. IP: ");
    Serial.println(WiFi.localIP());
  }
}

/* One status line to Serial. */
static void print_line(void *ctx, const char *line) {
  (void)ctx;
  Serial.println(line);
}
