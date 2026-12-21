/**
 * @file basic.ino
 * @brief OpenWiFiLink on Arduino: keeps the board on your Wi-Fi network, logs every event
 *        and prints the status lines every 30 s on Serial (115200 baud).
 *
 * Boards: ESP32 (Arduino ESP32 core 3.0 or later), Pico W / Pico 2 W (arduino-pico) and the
 * UNO R4 WiFi. Set your network in WIFI_SSID and WIFI_PASSWORD below.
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
/* Adafruit TinyUSB stack (RP2040 "USB Stack: Adafruit TinyUSB"): Serial comes from its
 * library, which is linked only when the sketch includes it. */
#include <Adafruit_TinyUSB.h>
#endif
#if defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h> /* UNO R4 WiFi: WiFi through the board's ESP32-S3 module */
#else
#include <WiFi.h>
#endif

#include <owlink.h>
#include <owlink_arduino.h>
#include <owlink_status.h>

/* Your network. */
#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000UL

/* How long setup() waits for a USB serial monitor. */
#define USB_WAIT_MS 3000UL

static owlink_t s_wifi;
static uint32_t s_status_ms = 0;

static void wifi_event(void *user, const owlink_event_t *event);
static void print_line(void *ctx, const char *line);

void setup(void) {
  owlink_port_t port;
  owlink_config_t config;
  owlink_result_t result;
  uint32_t t0;

  Serial.begin(115200);
  t0 = (uint32_t)millis();
  while (!Serial && ((uint32_t)millis() - t0) < USB_WAIT_MS) {
    /* waiting for a USB serial monitor */
  }
  Serial.println();
  Serial.println("OpenWiFiLink basic example");

  (void)owlink_config_defaults(&config);
#if defined(ARDUINO_UNOWIFIR4)
  /* Every status read is a serial round trip to the WiFi module. */
  config.poll_period_ms = 250U;
#endif
  /* The port first: it sets the core up (and, on ESP32, sees the first STA_START). */
  result = owlink_arduino_port(&port);
  if (result == OWLINK_OK) {
    result = owlink_init(&s_wifi, &port, &config, WIFI_SSID, WIFI_PASSWORD);
  }
  if (result != OWLINK_OK) {
    Serial.print("WiFi manager could not start: ");
    Serial.println(owlink_result_name(result));
  } else {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
#if !defined(ARDUINO_UNOWIFIR4)
    /* The boot bring-up (WiFiS3 has no mode(): its begin() selects station mode). After
     * repeated failures the manager restarts the radio itself. */
    WiFi.mode(WIFI_STA);
#endif
    Serial.print("Connecting to ");
    Serial.print(WIFI_SSID);
    Serial.println(" ...");
    (void)owlink_start(&s_wifi);
  }
}

void loop(void) {
  uint32_t now;

  /* Limits its own rate: on most passes it only reads the clock. */
  (void)owlink_poll(&s_wifi);

  now = (uint32_t)millis();
  if ((now - s_status_ms) >= STATUS_PERIOD_MS) {
    s_status_ms = now;
    (void)owlink_status_lines(&s_wifi, print_line, NULL);
    Serial.println();
  }
}

/* The manager's events, as one log line each, and the address once connected. Runs inside
 * owlink_poll(), in loop(). */
static void wifi_event(void *user, const owlink_event_t *event) {
  (void)user;
  Serial.print("WIFI ");
  Serial.print(owlink_event_name(event->id));
  if (event->reason != OWLINK_REASON_NONE) {
    Serial.print(" reason=");
    Serial.print(owlink_reason_name(event->reason));
  }
  if (event->id == OWLINK_EVENT_FAILED) {
    Serial.print(" code=");
    Serial.print((long)event->raw);
    Serial.print(" retry_ms=");
    Serial.print((unsigned long)event->retry_ms);
  }
  Serial.print(" ssid=");
  Serial.println(event->ssid);  // the network the event concerns; never NULL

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
