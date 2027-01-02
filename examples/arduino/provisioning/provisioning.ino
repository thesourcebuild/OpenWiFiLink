/**
 * @file provisioning.ino
 * @brief OpenWiFiLink's provisioning on Arduino: the networks come from the board's own store.
 *        With nothing saved a setup session starts at once: join the access point
 *        OpenWiFiLink-XXXX (password AP_PASSWORD) and the setup page pops up, or send the
 *        network over Improv Wi-Fi on the serial port (115200 baud). The BOOT button (ESP32) or
 *        BOOTSEL (Pico W) starts a session, and so does a minute without a connection. The
 *        network is tried first and saved only when it joins, with the page's two fields (device
 *        name, MQTT server; none on the UNO R4, whose RAM keeps them off by default); the page
 *        also lists, reorders and forgets the saved networks.
 *
 * SPDX-License-Identifier: MIT
 */

/* The boards with an OpenWiFiLink port. */
#if !(defined(ARDUINO_ARCH_ESP32) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)) || \
      defined(ARDUINO_UNOWIFIR4))
#error "This example runs on an ESP32 (Arduino ESP32 core 4.0 or later), a Pico W / Pico 2 W (arduino-pico) or an UNO R4 WiFi."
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
#if defined(ARDUINO_ARCH_ESP32)
#include "esp_log.h"
#endif

/* owlink_arduino.h first: the IDE finds the library by a header directly in its src/. */
#include <owlink.h>
#include <owlink_arduino.h>
#include <owlink_status.h>
#include "extensions/storage/owlink_store.h"
#include "extensions/storage/arduino/owlink_store_arduino.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/arduino/owlink_prov_arduino.h"

/* The setup access point's password (8 to 63 characters; NULL would make it open). */
#define AP_PASSWORD "owlink-setup"

/* Improv's serial port: Serial, but UART0 on an ESP32 whose Serial is TinyUSB's CDC (its
 * 64-byte FIFO can't take a packet whole). */
#if defined(ARDUINO_ARCH_ESP32) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT && \
    defined(ARDUINO_USB_MODE) && !ARDUINO_USB_MODE
#define IMPROV_PORT Serial0
#else
#define IMPROV_PORT Serial
#endif

/* The button that starts a session. */
#if defined(ARDUINO_ARCH_ESP32)
#if CONFIG_IDF_TARGET_ESP32C2 || CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C5 || \
    CONFIG_IDF_TARGET_ESP32C6
#define BUTTON_PIN 9
#else
#define BUTTON_PIN 0
#endif
#endif

#define STATUS_PERIOD_MS 30000UL
#define USB_WAIT_MS 3000UL

static owlink_t s_wifi;
static owlink_config_t s_app_config; /* the firmware's configuration */
static owlink_store_t s_store;
static owlink_store_data_t s_data;
static owlink_prov_t s_prov;
static owlink_port_t s_port;
static owlink_prov_port_t s_pport;
static owlink_prov_serial_t s_serial;
static owlink_prov_config_t s_pcfg;
static owlink_prov_setup_t s_setup;
static bool s_prov_ok = false;
static bool s_was_pressed = false;
static uint32_t s_status_ms = 0;

static const char *const s_prov_events[] = {"STARTED", "TRYING", "SAVED",  "CONNECTED",
                                            "FAILED",  "STOPPED", "VALUES", "NETWORKS"};
static const char *const s_prov_fails[] = {"NONE", "JOIN", "TIMEOUT", "REFUSED", "ABANDONED"};

#if OWLINK_PROV_FIELDS_MAX >= 2
/* The setup page's two fields, saved with the networks under their keys. */
static const owlink_prov_field_t s_fields[] = {
    {"name", "Device name", OWLINK_PROV_FIELD_TEXT, 32U, true, "e.g. lamp-1"},
    {"mqtt", "MQTT server", OWLINK_PROV_FIELD_TEXT, 63U, false, "e.g. broker.local"}};

/* The application's check of the fields, in the poll (it never blocks): the device name becomes
 * a host name. NULL accepts; a message refuses, shown for field *bad. */
static const char *check_fields(void *user, const char *const values[], uint8_t count,
                                uint8_t *bad) {
  const char *name = values[0];
  const char *why = NULL;
  size_t i;

  (void)user;
  (void)count;
  for (i = 0U; (name[i] != '\0') && (why == NULL); i++) {
    char c = name[i];

    if (!(((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
          ((c >= '0') && (c <= '9')) || ((c == '-') && (i > 0U)))) {
      why = "letters, digits and - only";
      *bad = 0U;
    }
  }
  return why;
}

/* The fields' values as the handler holds them (the store's, current). */
static void print_values(void) {
  const char *name = owlink_prov_value(&s_prov, "name");
  const char *mqtt = owlink_prov_value(&s_prov, "mqtt");

  IMPROV_PORT.print("VALUES name=");
  IMPROV_PORT.print((name != NULL) ? name : "(none)");
  IMPROV_PORT.print(" mqtt=");
  IMPROV_PORT.println((mqtt != NULL) ? mqtt : "(none)");
}
#endif

/* The manager's events (inside owlink_poll(), from loop()). */
static void wifi_event(void *user, const owlink_event_t *event) {
  (void)user;
  IMPROV_PORT.print("WIFI ");
  IMPROV_PORT.print(owlink_event_name(event->id));
  if (event->reason != OWLINK_REASON_NONE) {
    IMPROV_PORT.print(" reason=");
    IMPROV_PORT.print(owlink_reason_name(event->reason));
  }
  IMPROV_PORT.print(" ssid=");
  IMPROV_PORT.println(event->ssid);
}

/* The handler's events (inside owlink_prov_poll(), from loop()). */
static void prov_event(const owlink_prov_event_t *e, void *user) {
  (void)user;
  IMPROV_PORT.print("PROV ");
  IMPROV_PORT.print(s_prov_events[e->id]);
  if (e->ssid != NULL) {
    IMPROV_PORT.print(" ssid=");
    IMPROV_PORT.print(e->ssid);
  }
  if (e->id == OWLINK_PROV_EVENT_FAILED) {
    IMPROV_PORT.print(" why=");
    IMPROV_PORT.print(s_prov_fails[e->fail]);
    if (e->fail == OWLINK_PROV_FAIL_JOIN) {
      IMPROV_PORT.print(" reason=");
      IMPROV_PORT.print(owlink_reason_name(e->join_reason));
    }
  }
  if ((e->id == OWLINK_PROV_EVENT_CONNECTED) || (e->id == OWLINK_PROV_EVENT_STOPPED) ||
      (e->id == OWLINK_PROV_EVENT_VALUES) || (e->id == OWLINK_PROV_EVENT_NETWORKS)) {
    IMPROV_PORT.print(" result=");
    IMPROV_PORT.print(owlink_result_name(e->result));
  }
  IMPROV_PORT.println();
#if OWLINK_PROV_FIELDS_MAX >= 2
  if (e->id == OWLINK_PROV_EVENT_VALUES) {
    print_values();
  }
#endif
}

/* Called once when the handler initialises the manager itself (nothing was saved). */
static void on_ready(owlink_t *m, void *user) {
  (void)user;
  (void)owlink_set_event_cb(m, wifi_event, NULL);
}

static void print_line(void *ctx, const char *line) {
  (void)ctx;
  IMPROV_PORT.println(line);
}

static bool button_pressed(void) {
#if defined(ARDUINO_ARCH_ESP32)
  return digitalRead(BUTTON_PIN) == LOW;
#elif defined(ARDUINO_ARCH_RP2040)
  return BOOTSEL;
#else
  return false;
#endif
}

void setup(void) {
  owlink_store_backend_t backend;
  owlink_result_t result;
  owlink_result_t stored;
  owlink_result_t serial_result;
  bool saved;
  uint32_t t0;

#if defined(ARDUINO_ARCH_ESP32)
  /* Rings that take a whole packet (the core's defaults don't), and no log line inside one. */
  IMPROV_PORT.setTxBufferSize(1024);
  IMPROV_PORT.setRxBufferSize(512);
  esp_log_level_set("*", ESP_LOG_NONE);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
#endif
  IMPROV_PORT.begin(115200);
  t0 = (uint32_t)millis();
  while (!IMPROV_PORT && ((uint32_t)millis() - t0) < USB_WAIT_MS) {
    /* waiting for a USB serial monitor */
  }
  IMPROV_PORT.println();
  IMPROV_PORT.println("OpenWiFiLink provisioning example");
  (void)owlink_config_defaults(&s_app_config);
#if defined(ARDUINO_UNOWIFIR4)
  s_app_config.poll_period_ms = 250U; /* every status read is a round trip to the module */
#endif

  /* The store: what the manager starts with, if anything was saved. */
  stored = owlink_store_arduino(&backend);
  if (stored == OWLINK_OK) {
    stored = owlink_store_open(&s_store, &backend, NULL, NULL, &s_data);
  }
  saved = (stored == OWLINK_OK);
  IMPROV_PORT.print("STORE ");
  IMPROV_PORT.println(owlink_result_name(stored));

  /* The ports first: owlink_arduino_port() sets the core up. */
  result = owlink_arduino_port(&s_port);
  if (result == OWLINK_OK) {
    result = owlink_prov_arduino_port(&s_pport);
  }
  if ((result == OWLINK_OK) && saved) {
    result = owlink_init_networks_bssid(&s_wifi, &s_port,
                                        s_data.has_config ? &s_data.config : &s_app_config,
                                        s_data.networks, s_data.bssids, s_data.count);
  }
  if (result != OWLINK_OK) {
    IMPROV_PORT.print("could not start: ");
    IMPROV_PORT.println(owlink_result_name(result));
    return;
  }
#if !defined(ARDUINO_UNOWIFIR4)
  WiFi.mode(WIFI_STA);
#endif
  if (saved) {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    (void)owlink_start(&s_wifi);
  }
  serial_result = owlink_prov_serial_arduino(&s_serial, IMPROV_PORT);
  (void)owlink_prov_config_defaults(&s_pcfg);
  s_pcfg.ap_password = AP_PASSWORD;
  s_pcfg.cant_connect_ms = 60000UL;
  s_pcfg.timeout_ms = 600000UL;
  s_pcfg.page_title = "OpenWiFiLink example";
#if OWLINK_PROV_FIELDS_MAX >= 2
  s_pcfg.fields = s_fields;
  s_pcfg.field_count = (uint8_t)(sizeof(s_fields) / sizeof(s_fields[0]));
  s_pcfg.check = check_fields;
#endif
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
  result = owlink_prov_init(&s_prov, &s_setup);
  if (result != OWLINK_OK) {
    IMPROV_PORT.print("provisioning could not start: ");
    IMPROV_PORT.println(owlink_result_name(result));
    return;
  }
  (void)owlink_prov_set_event_cb(&s_prov, prov_event, NULL);
  s_prov_ok = true;
#if OWLINK_PROV_FIELDS_MAX >= 2
  print_values();
#endif
  if (!saved) {
    (void)owlink_prov_start(&s_prov); /* nothing saved: a session at once */
  }
}

void loop(void) {
  bool pressed;
  uint32_t now;

  if (!s_prov_ok) {
    return;
  }
  /* The handler right after the manager, on every pass; nothing waits. */
  (void)owlink_poll(&s_wifi);
  (void)owlink_prov_poll(&s_prov);
  pressed = button_pressed();
  if (pressed && !s_was_pressed) {
    (void)owlink_prov_start(&s_prov);
  }
  s_was_pressed = pressed;
  now = (uint32_t)millis();
  if ((now - s_status_ms) >= STATUS_PERIOD_MS) {
    s_status_ms = now;
    if (owlink_status_lines(&s_wifi, print_line, NULL) == OWLINK_OK) {
      IMPROV_PORT.println();
    }
  }
}
