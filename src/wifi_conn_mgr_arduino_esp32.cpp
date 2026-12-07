/**
 * @file wifi_conn_mgr_arduino_esp32.cpp
 * @brief wifi_conn_mgr port for the Arduino ESP32 core, 3.0 or later (see
 *        wifi_conn_mgr_arduino.h).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <WiFi.h>
#include "esp_event.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "wifi_conn_mgr_map.h"
#include "wifi_conn_mgr_arduino.h"

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || (ESP_ARDUINO_VERSION_MAJOR < 3)
#error "wifi_conn_mgr needs the Arduino ESP32 core 3.0 or later (Network.begin(), WiFi.STA)."
#endif

/* wifi_conn_mgr_map.c uses these numbers: a core that renumbers fails the build here. */
static_assert(WIFI_REASON_ASSOC_LEAVE == WIFI_CONN_MGR_ESP_REASON_ASSOC_LEAVE,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT == WIFI_CONN_MGR_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_BEACON_TIMEOUT == WIFI_CONN_MGR_ESP_REASON_BEACON_TIMEOUT,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND == WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_AUTH_FAIL == WIFI_CONN_MGR_ESP_REASON_AUTH_FAIL,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_ASSOC_FAIL == WIFI_CONN_MGR_ESP_REASON_ASSOC_FAIL,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_HANDSHAKE_TIMEOUT == WIFI_CONN_MGR_ESP_REASON_HANDSHAKE_TIMEOUT,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_CONNECTION_FAIL == WIFI_CONN_MGR_ESP_REASON_CONNECTION_FAIL,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ==
                  WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ==
                  WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD ==
                  WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_RSSI,
              "ESP-IDF disconnect reasons changed");

/* What the event handler saw (wifi_conn_mgr_map.c holds the rules), under s_mux: the
 * handler runs in the event-loop task, the reads in loop(). */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static wifi_conn_mgr_esp_record_t s_rec;
static bool s_registered = false;

/* Registered on ESP-IDF's default loop for WIFI_EVENT with ESP_EVENT_ANY_ID, not through
 * WiFi.onEvent(): those callbacks run later, from the core's own event queue, after
 * esp_netif has cleared the address. The port registers it right after Network.begin(),
 * before WiFi.mode() creates the netif and esp_netif registers its own handlers; ESP-IDF
 * runs an event's handlers in registration order, so "not associated" is recorded first.
 * It also stays registered while WIFI_OFF unregisters the core's own event bridge. */
static void esp32_on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  const wifi_event_sta_disconnected_t *disconnected;

  (void)arg;
  (void)base;
  portENTER_CRITICAL(&s_mux);
  switch (id)
  {
  case WIFI_EVENT_STA_START:
    wifi_conn_mgr_esp_on_start(&s_rec);
    break;
  case WIFI_EVENT_STA_STOP:
    wifi_conn_mgr_esp_on_stop(&s_rec);
    break;
  case WIFI_EVENT_STA_CONNECTED:
    wifi_conn_mgr_esp_on_connected(&s_rec);
    break;
  case WIFI_EVENT_STA_DISCONNECTED:
    disconnected = (const wifi_event_sta_disconnected_t *)data;
    if (disconnected != NULL)
    {
      wifi_conn_mgr_esp_on_disconnected(&s_rec, (uint32_t)disconnected->reason);
    }
    break;
  default:
    /* Not about the station's link. */
    break;
  }
  portEXIT_CRITICAL(&s_mux);
}

static void esp32_clear_failure(void)
{
  portENTER_CRITICAL(&s_mux);
  wifi_conn_mgr_esp_clear_failure(&s_rec);
  portEXIT_CRITICAL(&s_mux);
}

/* WiFi.STA.connect() reports whether the join started. WiFi.begin() can't: on success it
 * returns the stored status, which can still be WL_CONNECT_FAILED from the last attempt. */
static bool esp32_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  esp32_clear_failure();

  return WiFi.STA.connect(ssid, password);
}

static void esp32_leave(void *ctx)
{
  (void)ctx;
  /* Cleared first: the disconnect's own event (reason 8) is then a plain DOWN. Waits up to
   * 100 ms while still associated. */
  esp32_clear_failure();
  (void)WiFi.disconnect();
}

static void esp32_link_status(void *ctx, wifi_conn_mgr_link_status_t *out)
{
  wifi_conn_mgr_esp_record_t rec;
  bool has_address;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  rec = s_rec;
  portEXIT_CRITICAL(&s_mux);

  /* Read live (esp_netif_get_ip_info()): ESP-IDF posts LOST_IP only after its lost-IP timer,
   * while lwIP removes the address the moment a lease expires. */
  has_address = (WiFi.localIP() != IPAddress(0U, 0U, 0U, 0U));
  wifi_conn_mgr_esp_link(&rec, has_address, out);
}

/* WIFI_OFF stops and deinitialises the driver, WIFI_STA brings it back. OFF is recorded
 * first, so a stale "up" can't be read before the new STA_START. Not WiFi.disconnect(true):
 * it skips turning the radio off when esp_wifi_disconnect() fails, the very case a restart
 * is for. */
static void esp32_radio_restart(void *ctx)
{
  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  wifi_conn_mgr_esp_mark_off(&s_rec);
  portEXIT_CRITICAL(&s_mux);
  (void)WiFi.mode(WIFI_OFF);
  (void)WiFi.mode(WIFI_STA);
}

static uint32_t esp32_now_ms(void *ctx)
{
  (void)ctx;
  return (uint32_t)millis();
}

static uint32_t esp32_rand32(void *ctx)
{
  (void)ctx;
  return esp_random();
}

static void esp32_info(void *ctx, wifi_conn_mgr_info_t *out)
{
  IPAddress ip = WiFi.localIP();

  (void)ctx;
  if (ip != IPAddress(0U, 0U, 0U, 0U))
  {
    out->has_ip = true;
    out->ip[0] = ip[0];
    out->ip[1] = ip[1];
    out->ip[2] = ip[2];
    out->ip[3] = ip[3];
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)WiFi.RSSI();
    out->has_channel = true;
    out->channel = (uint8_t)WiFi.channel();
  }
}

bool wifi_conn_mgr_arduino_port(wifi_conn_mgr_port_t *port)
{
  bool ok = false;

  if (port != NULL)
  {
    portENTER_CRITICAL(&s_mux);
    wifi_conn_mgr_esp_record_init(&s_rec);
    portEXIT_CRITICAL(&s_mux);

    /* The manager is the only owner: the core never rejoins by itself, except one retry on
     * the first disconnect after boot, which it makes whatever this says. */
    WiFi.setAutoReconnect(false);
    /* The driver keeps its configuration in RAM: WiFi.STA.connect() sets it on every join,
     * which would otherwise write flash each time. */
    WiFi.persistent(false);

    /* The default event loop, which WiFi.mode() would only create later. */
    if (Network.begin() && !s_registered)
    {
      s_registered = (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                          esp32_on_wifi_event, NULL,
                                                          NULL) == ESP_OK);
    }

    if (s_registered)
    {
      memset(port, 0, sizeof(*port));
      port->ctx = NULL;
      port->join = esp32_join;
      port->leave = esp32_leave;
      port->link_status = esp32_link_status;
      port->radio_restart = esp32_radio_restart;
      port->now_ms = esp32_now_ms;
      port->rand32 = esp32_rand32;
      port->lock = NULL;
      port->unlock = NULL;
      port->info = esp32_info;
      ok = true;
    }
  }

  return ok;
}

#endif /* ARDUINO_ARCH_ESP32 */
