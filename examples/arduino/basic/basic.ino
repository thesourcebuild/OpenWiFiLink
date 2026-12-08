/**
 * @file basic.ino
 * @brief wifi_conn_mgr on Arduino: keeps the board on your Wi-Fi network, logs every event
 *        and prints the status lines every 30 s on Serial (115200 baud).
 *
 * Boards: ESP32 (Arduino ESP32 core 3.0 or later), Pico W / Pico 2 W (arduino-pico) and the
 * UNO R4 WiFi. Set your network in WIFI_SSID and WIFI_PASSWORD below.
 *
 * SPDX-License-Identifier: MIT
 */

/* The boards with a wifi_conn_mgr port. */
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

#include <wifi_conn_mgr.h>
#include <wifi_conn_mgr_arduino.h>
#include <wifi_conn_mgr_status.h>

/* Your network. */
#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

/* How often the status lines are printed. */
#define STATUS_PERIOD_MS 30000UL

/* How long setup() waits for a USB serial monitor. */
#define USB_WAIT_MS 3000UL

static wifi_conn_mgr_t s_wifi;
static uint32_t s_status_ms = 0;

static void wifi_event(void *user, const wifi_conn_mgr_event_t *event);
static void print_line(void *ctx, const char *line);

void setup(void) {
  wifi_conn_mgr_port_t port;
  wifi_conn_mgr_config_t config;
  uint32_t t0;

  Serial.begin(115200);
  t0 = (uint32_t)millis();
  while (!Serial && ((uint32_t)millis() - t0) < USB_WAIT_MS) {
    /* waiting for a USB serial monitor */
  }
  Serial.println();
  Serial.println("wifi_conn_mgr basic example");

  wifi_conn_mgr_config_defaults(&config);
#if defined(ARDUINO_UNOWIFIR4)
  /* Every status read is a serial round trip to the WiFi module. */
  config.poll_period_ms = 250U;
#endif
  /* The port first: it sets the core up (and, on ESP32, sees the first STA_START). */
  if (!wifi_conn_mgr_arduino_port(&port) ||
      !wifi_conn_mgr_init(&s_wifi, &port, &config, WIFI_SSID, WIFI_PASSWORD)) {
    Serial.println("WiFi manager could not start.");
  } else {
    wifi_conn_mgr_set_event_cb(&s_wifi, wifi_event, NULL);
#if !defined(ARDUINO_UNOWIFIR4)
    /* The boot bring-up (WiFiS3 has no mode(): its begin() selects station mode). After
     * repeated failures the manager restarts the radio itself. */
    WiFi.mode(WIFI_STA);
#endif
    Serial.print("Connecting to ");
    Serial.print(WIFI_SSID);
    Serial.println(" ...");
    wifi_conn_mgr_start(&s_wifi);
  }
}

void loop(void) {
  uint32_t now;

  /* Limits its own rate: on most passes it only reads the clock. */
  (void)wifi_conn_mgr_poll(&s_wifi);

  now = (uint32_t)millis();
  if ((now - s_status_ms) >= STATUS_PERIOD_MS) {
    s_status_ms = now;
    wifi_conn_mgr_status_lines(&s_wifi, print_line, NULL);
    Serial.println();
  }
}

/* The manager's events, as one log line each, and the address once connected. Runs inside
 * wifi_conn_mgr_poll(), in loop(). */
static void wifi_event(void *user, const wifi_conn_mgr_event_t *event) {
  (void)user;
  Serial.print("WIFI ");
  Serial.print(wifi_conn_mgr_event_name(event->id));
  if (event->reason != WIFI_CONN_MGR_REASON_NONE) {
    Serial.print(" reason=");
    Serial.print(wifi_conn_mgr_reason_name(event->reason));
  }
  if (event->id == WIFI_CONN_MGR_EVENT_FAILED) {
    Serial.print(" code=");
    Serial.print((long)event->raw);
    Serial.print(" retry_ms=");
    Serial.print((unsigned long)event->retry_ms);
  }
  Serial.println();

  if (event->id == WIFI_CONN_MGR_EVENT_CONNECTED) {
    Serial.print("WiFi connected. IP: ");
    Serial.println(WiFi.localIP());
  }
}

/* One status line to Serial. */
static void print_line(void *ctx, const char *line) {
  (void)ctx;
  Serial.println(line);
}
