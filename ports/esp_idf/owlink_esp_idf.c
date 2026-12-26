/**
 * @file owlink_esp_idf.c
 * @brief OpenWiFiLink port for ESP-IDF (see owlink_esp_idf.h): the setup, the event handlers,
 *        the wake hook and the health probe's glue. The link functions are in
 *        owlink_esp_idf_radio.c, the scan in owlink_esp_idf_scan.c.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "probes/esp_idf/owlink_esp_idf_dns.h"
#include "probes/esp_idf/owlink_esp_idf_http.h"
#include "probes/esp_idf/owlink_esp_idf_ping.h"
#include "owlink_map.h"
#include "owlink_esp_idf.h"
#include "owlink_esp_idf_internal.h"

/* owlink_map.c uses these numbers: an ESP-IDF that renumbers fails the build here. */
_Static_assert(WIFI_REASON_ASSOC_LEAVE == OWLINK_ESP_REASON_ASSOC_LEAVE,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT == OWLINK_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_BEACON_TIMEOUT == OWLINK_ESP_REASON_BEACON_TIMEOUT,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND == OWLINK_ESP_REASON_NO_AP_FOUND,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_AUTH_FAIL == OWLINK_ESP_REASON_AUTH_FAIL,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_ASSOC_FAIL == OWLINK_ESP_REASON_ASSOC_FAIL,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_HANDSHAKE_TIMEOUT == OWLINK_ESP_REASON_HANDSHAKE_TIMEOUT,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_CONNECTION_FAIL == OWLINK_ESP_REASON_CONNECTION_FAIL,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ==
                   OWLINK_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ==
                   OWLINK_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD ==
                   OWLINK_ESP_REASON_NO_AP_FOUND_IN_RSSI,
               "ESP-IDF disconnect reasons changed");

static const char *TAG = "owlink";

/* What the event handlers saw (owlink_map.c holds the rules), under owlink_esp_idf_mux: the
 * handlers run in the event-loop task, the reads in the manager's task. */
portMUX_TYPE owlink_esp_idf_mux = portMUX_INITIALIZER_UNLOCKED;
owlink_esp_record_t owlink_esp_idf_record;

esp_netif_t *owlink_esp_idf_netif = NULL;
static bool s_registered = false;
static bool s_ip_registered = false;

/* The wake hook for the station's Wi-Fi and IP events (owlink_esp_idf_set_wake()), or
 * NULL; under owlink_esp_idf_mux. */
static owlink_wake_fn_t s_wake_fn = NULL;
static void *s_wake_arg = NULL;

/* Call the wake hook: the event handlers call this after their critical section, in the
 * event-loop task. */
static void esp_notify(void)
{
  owlink_wake_fn_t fn;
  void *arg;

  portENTER_CRITICAL(&owlink_esp_idf_mux);
  fn = s_wake_fn;
  arg = s_wake_arg;
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
  if (fn != NULL)
  {
    fn(arg);
  }
}

/* Registered before the station netif is created (owlink_esp_idf_create_sta_netif()):
 * ESP-IDF runs an event's handlers in registration order, so this runs before esp_netif's
 * disconnect handler and the port records "not associated" before the address is cleared. */
static void esp_on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  const wifi_event_sta_connected_t *connected;
  const wifi_event_sta_disconnected_t *disconnected;

  (void)arg;
  (void)base;
  if (id == WIFI_EVENT_SCAN_DONE)
  {
    /* Not in the critical section: it reads the driver's list. */
    owlink_esp_idf_scan_done((const wifi_event_sta_scan_done_t *)data);
  }
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  switch (id)
  {
  case WIFI_EVENT_STA_START:
  case WIFI_EVENT_STA_STOP:
    if (id == WIFI_EVENT_STA_START)
    {
      owlink_esp_on_start(&owlink_esp_idf_record);
    }
    else
    {
      owlink_esp_on_stop(&owlink_esp_idf_record);
    }
    owlink_esp_idf_scan_reset_locked();
    break;
  case WIFI_EVENT_STA_CONNECTED:
    /* With its SSID: a late event of the previous network changes nothing. */
    connected = (const wifi_event_sta_connected_t *)data;
    if (connected != NULL)
    {
      owlink_esp_on_connected(&owlink_esp_idf_record, connected->ssid, (size_t)connected->ssid_len);
    }
    break;
  case WIFI_EVENT_STA_DISCONNECTED:
    disconnected = (const wifi_event_sta_disconnected_t *)data;
    if (disconnected != NULL)
    {
      owlink_esp_on_disconnected(&owlink_esp_idf_record, disconnected->ssid,
                                 (size_t)disconnected->ssid_len, (uint32_t)disconnected->reason);
    }
    break;
  default:
    /* Not about the station's link. */
    break;
  }
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
  if ((id == WIFI_EVENT_STA_START) || (id == WIFI_EVENT_STA_STOP) ||
      (id == WIFI_EVENT_STA_CONNECTED) || (id == WIFI_EVENT_STA_DISCONNECTED) ||
      (id == WIFI_EVENT_SCAN_DONE))
  {
    esp_notify();
  }
}

/* The station got or lost its address: nothing to record (the address is read live), but
 * the manager's task is woken to read it now. */
static void esp_on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  (void)arg;
  (void)base;
  (void)data;
  if ((id == IP_EVENT_STA_GOT_IP) || (id == IP_EVENT_STA_LOST_IP))
  {
    esp_notify();
  }
}

void owlink_esp_idf_set_wake(owlink_wake_fn_t fn, void *arg)
{
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  s_wake_fn = fn;
  s_wake_arg = (fn != NULL) ? arg : NULL;
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
}

/* The esp_ping module's notify hook: the end of a probe wakes the manager's task. */
static void esp_ping_notify(void *arg)
{
  (void)arg;
  esp_notify();
}

/* An echo to @p target, or (0.0.0.0) to the station's gateway, through the shared esp_ping
 * module; false (skipped) without a gateway, at the session cap, or when no session could be
 * made. */
static bool esp_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  esp_netif_ip_info_t ip;
  uint8_t to[4];

  (void)ctx;
  (void)memcpy(to, target, sizeof(to));
  if ((to[0] == 0U) && (to[1] == 0U) && (to[2] == 0U) && (to[3] == 0U) &&
      (esp_netif_get_ip_info(owlink_esp_idf_netif, &ip) == ESP_OK))
  {
    to[0] = esp_ip4_addr1(&ip.gw);
    to[1] = esp_ip4_addr2(&ip.gw);
    to[2] = esp_ip4_addr3(&ip.gw);
    to[3] = esp_ip4_addr4(&ip.gw);
  }

  return owlink_esp_idf_ping_start(to, timeout_ms);
}

static owlink_probe_read_t esp_probe_read(void *ctx)
{
  (void)ctx;
  return owlink_esp_idf_ping_read();
}

/* The internet probe's DNS server, or (0.0.0.0) the station's main one, an IPv4 address only;
 * false without one. */
static bool esp_dns_server(const owlink_inet_probe_t *probe, uint8_t out[4])
{
  esp_netif_dns_info_t dns;

  (void)memcpy(out, probe->dns_server, 4U);
  if ((out[0] == 0U) && (out[1] == 0U) && (out[2] == 0U) && (out[3] == 0U) &&
      (esp_netif_get_dns_info(owlink_esp_idf_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK) &&
      (dns.ip.type == ESP_IPADDR_TYPE_V4))
  {
    out[0] = esp_ip4_addr1(&dns.ip.u_addr.ip4);
    out[1] = esp_ip4_addr2(&dns.ip.u_addr.ip4);
    out[2] = esp_ip4_addr3(&dns.ip.u_addr.ip4);
    out[3] = esp_ip4_addr4(&dns.ip.u_addr.ip4);
  }

  return (out[0] != 0U) || (out[1] != 0U) || (out[2] != 0U) || (out[3] != 0U);
}

/* The internet probes over sockets (owlink_esp_idf_dns.h, owlink_esp_idf_http.h): every call
 * from the polling task, so no lock. */
static bool esp_dns_start(void *ctx, const owlink_inet_probe_t *probe)
{
  uint8_t server[4];

  (void)ctx;
  return esp_dns_server(probe, server) &&
         owlink_esp_idf_dns_start(server, 53U, probe->host, probe->timeout_ms,
                                  owlink_esp_idf_now_ms(NULL));
}

static owlink_probe_read_t esp_dns_read(void *ctx, int32_t *code)
{
  (void)ctx;
  return owlink_esp_idf_dns_read(code, owlink_esp_idf_now_ms(NULL));
}

static bool esp_http_start(void *ctx, const owlink_inet_probe_t *probe)
{
  uint8_t server[4];
  bool have = esp_dns_server(probe, server);

  (void)ctx;
  /* A strict IPv4 host needs no DNS server. */
  return (have || owlink_inet_ipv4_parse(probe->host, NULL)) &&
         owlink_esp_idf_http_start(server, 53U, probe->host, probe->path, probe->port,
                                   probe->timeout_ms, owlink_esp_idf_now_ms(NULL));
}

static owlink_probe_read_t esp_http_read(void *ctx, int32_t *code)
{
  (void)ctx;
  return owlink_esp_idf_http_read(code, owlink_esp_idf_now_ms(NULL));
}

esp_netif_t *owlink_esp_idf_create_sta_netif(void)
{
  esp_err_t err = ESP_OK;

  if (owlink_esp_idf_netif == NULL)
  {
    portENTER_CRITICAL(&owlink_esp_idf_mux);
    owlink_esp_record_init(&owlink_esp_idf_record);
    portEXIT_CRITICAL(&owlink_esp_idf_mux);
    if (!s_registered)
    {
      err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, esp_on_wifi_event,
                                                NULL, NULL);
      s_registered = (err == ESP_OK);
    }
    if ((err == ESP_OK) && !s_ip_registered)
    {
      /* Only wakes the manager's task: its order among IP_EVENT's handlers doesn't matter. */
      err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, esp_on_ip_event,
                                                NULL, NULL);
      s_ip_registered = (err == ESP_OK);
    }
    if (err == ESP_OK)
    {
      /* Registers esp_netif's own Wi-Fi handlers: after the port's. */
      owlink_esp_idf_netif = esp_netif_create_default_wifi_sta();
    }
    if (owlink_esp_idf_netif == NULL)
    {
      ESP_LOGE(TAG, "station netif not created: %s", esp_err_to_name(err));
    }
  }

  return owlink_esp_idf_netif;
}

owlink_result_t owlink_esp_idf_port(owlink_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  esp_err_t err = ESP_ERR_INVALID_ARG;

  if (port != NULL)
  {
    if (owlink_esp_idf_netif == NULL)
    {
      err = ESP_ERR_INVALID_STATE; /* owlink_esp_idf_create_sta_netif() first */
      result = OWLINK_ERR_NOT_INIT;
    }
    else
    {
      err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
      if (err == ESP_OK)
      {
        result = OWLINK_OK;
      }
      else if (err == ESP_ERR_WIFI_NOT_INIT)
      {
        result = OWLINK_ERR_NOT_INIT; /* esp_wifi_init() first */
      }
      else
      {
        result = OWLINK_ERR_PLATFORM;
      }
    }

    if (result == OWLINK_OK)
    {
      owlink_esp_idf_ping_setup(esp_ping_notify, NULL);
      (void)memset(port, 0, sizeof(*port));
      port->ctx = NULL;
      port->join = owlink_esp_idf_join;
      port->leave = owlink_esp_idf_leave;
      port->link_status = owlink_esp_idf_link_status;
      port->radio_restart = owlink_esp_idf_radio_restart;
      port->now_ms = owlink_esp_idf_now_ms;
      port->rand32 = owlink_esp_idf_rand32;
      port->info = owlink_esp_idf_info;
      port->scan_start = owlink_esp_idf_scan_start;
      port->scan_poll = owlink_esp_idf_scan_poll;
      port->scan_entry = owlink_esp_idf_scan_entry;
      port->probe_start = esp_probe_start;
      port->probe_read = esp_probe_read;
      port->join_bssid = owlink_esp_idf_join_bssid;
      port->dns_start = esp_dns_start;
      port->dns_read = esp_dns_read;
      port->http_start = esp_http_start;
      port->http_read = esp_http_read;
    }
  }

  if (result != OWLINK_OK)
  {
    ESP_LOGE(TAG, "port init failed: %s", esp_err_to_name(err));
  }

  return result;
}
