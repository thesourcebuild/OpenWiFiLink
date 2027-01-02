/**
 * @file owlink_arduino_esp32.cpp
 * @brief OpenWiFiLink port for the Arduino ESP32 core, 3.0 or later (see
 *        owlink_arduino.h).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <WiFi.h>
#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "probes/esp_idf/owlink_esp_idf_dns.h"
#include "probes/esp_idf/owlink_esp_idf_http.h"
#include "probes/esp_idf/owlink_esp_idf_ping.h"
#include "owlink_map.h"
#include "owlink_arduino.h"

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || (ESP_ARDUINO_VERSION_MAJOR < 3)
#error "OpenWiFiLink needs the Arduino ESP32 core 3.0 or later (Network.begin(), WiFi.STA)."
#endif

/* owlink_map.c uses these numbers: a core that renumbers fails the build here. */
static_assert(WIFI_REASON_ASSOC_LEAVE == OWLINK_ESP_REASON_ASSOC_LEAVE,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT == OWLINK_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_BEACON_TIMEOUT == OWLINK_ESP_REASON_BEACON_TIMEOUT,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND == OWLINK_ESP_REASON_NO_AP_FOUND,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_AUTH_FAIL == OWLINK_ESP_REASON_AUTH_FAIL,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_ASSOC_FAIL == OWLINK_ESP_REASON_ASSOC_FAIL,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_HANDSHAKE_TIMEOUT == OWLINK_ESP_REASON_HANDSHAKE_TIMEOUT,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_CONNECTION_FAIL == OWLINK_ESP_REASON_CONNECTION_FAIL,
              "ESP-IDF disconnect reasons changed");
/* ESP-IDF 5.2 added 210 to 212 (core 3.0.x has 5.1, where no reason uses them). */
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
static_assert(WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ==
                  OWLINK_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ==
                  OWLINK_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE,
              "ESP-IDF disconnect reasons changed");
static_assert(WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD ==
                  OWLINK_ESP_REASON_NO_AP_FOUND_IN_RSSI,
              "ESP-IDF disconnect reasons changed");
#endif

/* What the event handler saw (owlink_map.c holds the rules), under s_mux: the
 * handler runs in the event-loop task, the reads in loop(). */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static owlink_esp_record_t s_rec;
static bool s_registered = false;

/* The scan: the core's results (_scanResult, which its event task frees and reallocates at
 * SCAN_DONE) are copied only by the poller, in scan_poll() once scanComplete() reports the
 * end, into this buffer under s_mux; scan_entry() reads only the buffer. The port never calls
 * scanDelete(): scanNetworks(true) clears the old results itself. */
#define OWLINK_ESP32_SCAN_MAX 16U
static owlink_scan_entry_t s_scan[OWLINK_ESP32_SCAN_MAX];
static uint16_t s_scan_count = 0U;
static owlink_scan_entry_t s_scan_staging[OWLINK_ESP32_SCAN_MAX]; /* the poller's own */
static bool s_scan_active = false; /* the poller's own: a scan of ours not yet ended */
static bool s_scan_done = false;   /* the poller's own: the latest scan's results are in */

/* Registered on ESP-IDF's default loop for WIFI_EVENT with ESP_EVENT_ANY_ID, not through
 * WiFi.onEvent(): those callbacks run later, from the core's own event queue, after
 * esp_netif has cleared the address. The port registers it right after Network.begin(),
 * before WiFi.mode() creates the netif and esp_netif registers its own handlers; ESP-IDF
 * runs an event's handlers in registration order, so "not associated" is recorded first.
 * It also stays registered while WIFI_OFF unregisters the core's own event bridge. */
static void esp32_on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  const wifi_event_sta_connected_t *connected;
  const wifi_event_sta_disconnected_t *disconnected;

  (void)arg;
  (void)base;
  portENTER_CRITICAL(&s_mux);
  switch (id)
  {
  case WIFI_EVENT_STA_START:
    owlink_esp_on_start(&s_rec);
    break;
  case WIFI_EVENT_STA_STOP:
    owlink_esp_on_stop(&s_rec);
    break;
  case WIFI_EVENT_STA_CONNECTED:
    /* With its SSID: a late event of the previous network changes nothing. */
    connected = (const wifi_event_sta_connected_t *)data;
    if (connected != NULL)
    {
      owlink_esp_on_connected(&s_rec, connected->ssid, (size_t)connected->ssid_len);
    }
    break;
  case WIFI_EVENT_STA_DISCONNECTED:
    disconnected = (const wifi_event_sta_disconnected_t *)data;
    if (disconnected != NULL)
    {
      owlink_esp_on_disconnected(&s_rec, disconnected->ssid, (size_t)disconnected->ssid_len,
                                 (uint32_t)disconnected->reason);
    }
    break;
  default:
    /* Not about the station's link. */
    break;
  }
  portEXIT_CRITICAL(&s_mux);
}

/* An echo to @p target, or (0.0.0.0) to the station's gateway, through the shared esp_ping
 * module (owlink_esp_idf_ping.h); false (skipped) without a gateway, at the session cap, or
 * when no session could be made. */
static bool esp32_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  uint8_t to[4];

  (void)ctx;
  (void)memcpy(to, target, sizeof(to));
  if ((to[0] == 0U) && (to[1] == 0U) && (to[2] == 0U) && (to[3] == 0U))
  {
    IPAddress gw = WiFi.gatewayIP();

    to[0] = gw[0];
    to[1] = gw[1];
    to[2] = gw[2];
    to[3] = gw[3];
  }

  return owlink_esp_idf_ping_start(to, timeout_ms);
}

static owlink_probe_read_t esp32_probe_read(void *ctx)
{
  (void)ctx;
  return owlink_esp_idf_ping_read();
}

/* The internet probe's DNS server, or (0.0.0.0) the station's first; false without one. */
static bool esp32_dns_server(const owlink_inet_probe_t *probe, uint8_t out[4])
{
  (void)memcpy(out, probe->dns_server, 4U);
  if ((out[0] == 0U) && (out[1] == 0U) && (out[2] == 0U) && (out[3] == 0U))
  {
    IPAddress dns = WiFi.dnsIP(0);

    out[0] = dns[0];
    out[1] = dns[1];
    out[2] = dns[2];
    out[3] = dns[3];
  }

  return (out[0] != 0U) || (out[1] != 0U) || (out[2] != 0U) || (out[3] != 0U);
}

/* The internet probes over sockets (owlink_esp_idf_dns.h, owlink_esp_idf_http.h): every call
 * from the polling task, so no lock. */
static bool esp32_dns_start(void *ctx, const owlink_inet_probe_t *probe)
{
  uint8_t server[4];

  (void)ctx;
  return esp32_dns_server(probe, server) &&
         owlink_esp_idf_dns_start(server, 53U, probe->host, probe->timeout_ms,
                                  (uint32_t)millis());
}

static owlink_probe_read_t esp32_dns_read(void *ctx, int32_t *code)
{
  (void)ctx;
  return owlink_esp_idf_dns_read(code, (uint32_t)millis());
}

static bool esp32_http_start(void *ctx, const owlink_inet_probe_t *probe)
{
  uint8_t server[4];
  bool have = esp32_dns_server(probe, server);

  (void)ctx;
  /* A strict IPv4 host needs no DNS server. */
  return (have || owlink_inet_ipv4_parse(probe->host, NULL)) &&
         owlink_esp_idf_http_start(server, 53U, probe->host, probe->path, probe->port,
                                   probe->timeout_ms, (uint32_t)millis());
}

static owlink_probe_read_t esp32_http_read(void *ctx, int32_t *code)
{
  (void)ctx;
  return owlink_esp_idf_http_read(code, (uint32_t)millis());
}

/* Abandon a scan of ours still running (leave(), join()): esp_wifi_connect() fails while the
 * driver scans, and scanDelete() alone stops nothing. */
static void esp32_scan_abandon(void)
{
  if (s_scan_active)
  {
    s_scan_active = false;
    (void)esp_wifi_scan_stop();
  }
}

/* WiFi.STA.connect() reports whether the join started. WiFi.begin() can't: on success it
 * returns the stored status, which can still be WL_CONNECT_FAILED from the last attempt. */
/* join() and join_bssid(): @p bssid NULL for any access point; @p channel 0 for no hint. */
static bool esp32_join_ap(const char *ssid, const char *password, const uint8_t *bssid,
                          uint8_t channel)
{
  esp32_scan_abandon();
  /* Not associated, no kept failure, no leave pending, and this SSID joined, before the
   * core's call: the previous association (or the core's own retry) and late events never
   * count as this join's. There is no waiting here: while our leave()'s DISCONNECTED hasn't
   * come, link_status() reads LEAVING and the manager holds this join, on its own clock. */
  portENTER_CRITICAL(&s_mux);
  owlink_esp_on_join(&s_rec, ssid);
  portEXIT_CRITICAL(&s_mux);

  return WiFi.STA.connect(ssid, password, (int32_t)channel, bssid);
}

static bool esp32_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  return esp32_join_ap(ssid, password, NULL, 0U);
}

static bool esp32_join_bssid(void *ctx, const char *ssid, const char *password,
                             const uint8_t bssid[6], uint8_t channel)
{
  (void)ctx;
  return esp32_join_ap(ssid, password, bssid, channel);
}

static void esp32_leave(void *ctx)
{
  (void)ctx;
  /* Recorded first: not associated, no kept failure, no SSID joined, so the disconnect's own
   * event (reason 8) and any late event change nothing. Waits up to 100 ms while still
   * associated. */
  portENTER_CRITICAL(&s_mux);
  owlink_esp_on_leave(&s_rec);
  portEXIT_CRITICAL(&s_mux);
  owlink_esp_idf_ping_abandon();
  owlink_esp_idf_dns_abandon();
  owlink_esp_idf_http_abandon();
  esp32_scan_abandon();
  (void)WiFi.disconnect();
}

/* Not while the core still scans (an abandoned scan's SCAN_DONE hasn't reached it): the
 * round then goes in list order. scanNetworks(true) also answers WIFI_SCAN_RUNNING in the
 * moment a scan is ending; that scan's results then count, seconds old. */
static bool esp32_scan_start(void *ctx)
{
  bool started = false;

  (void)ctx;
  s_scan_done = false;
  if (WiFi.scanComplete() != WIFI_SCAN_RUNNING)
  {
    portENTER_CRITICAL(&s_mux);
    s_scan_count = 0U;
    portEXIT_CRITICAL(&s_mux);
    started = (WiFi.scanNetworks(true) == WIFI_SCAN_RUNNING);
  }
  s_scan_active = started;

  return started;
}

/* From the poller only: at the end, the core's results are copied into the buffer. */
static owlink_scan_poll_t esp32_scan_poll(void *ctx)
{
  owlink_scan_poll_t result = OWLINK_SCAN_FAILED;
  owlink_scan_entry_t entry;
  uint16_t staged = 0U;
  int16_t n;
  int16_t i;
  uint8_t *bssid;

  (void)ctx;
  if (s_scan_active)
  {
    n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING)
    {
      result = OWLINK_SCAN_RUNNING;
    }
    else if (n < 0)
    {
      s_scan_active = false;
    }
    else
    {
      for (i = 0; i < n; i++)
      {
        String ssid = WiFi.SSID((uint8_t)i);

        (void)memset(&entry, 0, sizeof(entry));
        owlink_scan_set_ssid(&entry, (const uint8_t *)ssid.c_str(), ssid.length());
        bssid = WiFi.BSSID((uint8_t)i);
        if (bssid != NULL)
        {
          (void)memcpy(entry.bssid, bssid, sizeof(entry.bssid));
        }
        entry.rssi_dbm = (int16_t)WiFi.RSSI((uint8_t)i);
        entry.channel = (uint8_t)WiFi.channel((uint8_t)i);
        entry.open = (WiFi.encryptionType((uint8_t)i) == WIFI_AUTH_OPEN);
        owlink_scan_keep(s_scan_staging, OWLINK_ESP32_SCAN_MAX, &staged, &entry);
      }
      portENTER_CRITICAL(&s_mux);
      (void)memcpy(s_scan, s_scan_staging, sizeof(s_scan));
      s_scan_count = staged;
      portEXIT_CRITICAL(&s_mux);
      s_scan_active = false;
      s_scan_done = true;
    }
  }
  if (s_scan_done)
  {
    result = OWLINK_SCAN_DONE;
  }

  return result;
}

static bool esp32_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool found;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  found = index < s_scan_count;
  if (found)
  {
    *out = s_scan[index];
  }
  portEXIT_CRITICAL(&s_mux);

  return found;
}

static void esp32_link_status(void *ctx, owlink_link_status_t *out)
{
  owlink_esp_record_t rec;
  bool has_address;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  rec = s_rec;
  portEXIT_CRITICAL(&s_mux);

  /* Read live (esp_netif_get_ip_info()): ESP-IDF posts LOST_IP only after its lost-IP timer,
   * while lwIP removes the address the moment a lease expires. */
  has_address = (WiFi.localIP() != IPAddress(0U, 0U, 0U, 0U));
  owlink_esp_link(&rec, has_address, out);
  /* The internet probe's deadline: nothing stays open once the core stops reading. */
  owlink_esp_idf_dns_check((uint32_t)millis());
  owlink_esp_idf_http_check((uint32_t)millis());
}

/* WIFI_OFF stops and deinitialises the driver, WIFI_STA brings it back. OFF is recorded
 * first, so a stale "up" can't be read before the new STA_START. Not WiFi.disconnect(true):
 * it skips turning the radio off when esp_wifi_disconnect() fails, the very case a restart
 * is for. */
static void esp32_radio_restart(void *ctx)
{
  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  owlink_esp_mark_off(&s_rec);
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

static void esp32_info(void *ctx, owlink_info_t *out)
{
  owlink_esp_record_t rec;
  IPAddress ip;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  rec = s_rec;
  portEXIT_CRITICAL(&s_mux);

  /* The address only while associated (read outside the critical section): between our
   * leave() or join() and the disconnect's event, the netif still holds the previous one. */
  if (rec.started && rec.associated)
  {
    ip = WiFi.localIP();
  }
  if (ip != IPAddress(0U, 0U, 0U, 0U))
  {
    out->has_ip = true;
    out->ip[0] = ip[0];
    out->ip[1] = ip[1];
    out->ip[2] = ip[2];
    out->ip[3] = ip[3];
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)WiFi.RSSI();
    /* The joined access point's primary channel (WiFi.channel() is the radio's, which a scan
     * moves). */
    wifi_ap_record_t ap;
    if ((esp_wifi_sta_get_ap_info(&ap) == ESP_OK) && (ap.primary >= 1U) && (ap.primary <= 14U))
    {
      out->has_channel = true;
      out->channel = ap.primary;
    }
    /* Zeroed first: the core writes nothing when the station isn't started. */
    uint8_t bssid[6] = {0U, 0U, 0U, 0U, 0U, 0U};
    (void)WiFi.BSSID(bssid);
    if (owlink_bssid_set(bssid))
    {
      out->has_bssid = true;
      (void)memcpy(out->bssid, bssid, sizeof(out->bssid));
    }
  }
}

owlink_result_t owlink_arduino_port(owlink_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    portENTER_CRITICAL(&s_mux);
    owlink_esp_record_init(&s_rec);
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
      owlink_esp_idf_ping_setup(NULL, NULL); /* no wake hook on this port */
      memset(port, 0, sizeof(*port));
      port->ctx = NULL;
      port->join = esp32_join;
      port->leave = esp32_leave;
      port->link_status = esp32_link_status;
      port->radio_restart = esp32_radio_restart;
      port->now_ms = esp32_now_ms;
      port->rand32 = esp32_rand32;
      port->info = esp32_info;
      port->scan_start = esp32_scan_start;
      port->scan_poll = esp32_scan_poll;
      port->scan_entry = esp32_scan_entry;
      port->probe_start = esp32_probe_start;
      port->probe_read = esp32_probe_read;
      port->join_bssid = esp32_join_bssid;
      port->dns_start = esp32_dns_start;
      port->dns_read = esp32_dns_read;
      port->http_start = esp32_http_start;
      port->http_read = esp32_http_read;
      result = OWLINK_OK;
    }
    else
    {
      result = OWLINK_ERR_PLATFORM; /* Network.begin() or the registration refused */
    }
  }

  return result;
}

#endif /* ARDUINO_ARCH_ESP32 */
