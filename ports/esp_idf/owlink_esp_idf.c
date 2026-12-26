/**
 * @file owlink_esp_idf.c
 * @brief OpenWiFiLink port for ESP-IDF (see owlink_esp_idf.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "ping/ping_sock.h"
#include "owlink_map.h"
#include "owlink_esp_idf.h"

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

/* What the event handlers saw (owlink_map.c holds the rules), under s_mux: the
 * handlers run in the event-loop task, the reads in the manager's task. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static owlink_esp_record_t s_rec;

static esp_netif_t *s_netif = NULL;
static bool s_registered = false;
static bool s_ip_registered = false;

/* The wake hook for the station's Wi-Fi and IP events (owlink_esp_idf_set_wake()), or
 * NULL; under s_mux. */
static owlink_wake_fn_t s_wake_fn = NULL;
static void *s_wake_arg = NULL;

/* The scan (owlink_map.h's buffer), under s_mux: filled in the event-loop task at SCAN_DONE,
 * read by the poller and by owlink_get_scan_entry() in any task. A SCAN_DONE is the current
 * scan's when it is the one the starts are waiting for (a stopped scan posts one too); the
 * counts start over at STA_START and STA_STOP, so one lost with a stopped interface can't
 * make every later scan look late. */
#define OWLINK_ESP_IDF_SCAN_MAX 16U
#define ESP_SCAN_IDLE 0U
#define ESP_SCAN_RUNNING 1U
#define ESP_SCAN_DONE 2U
#define ESP_SCAN_FAILED 3U
static owlink_scan_entry_t s_scan[OWLINK_ESP_IDF_SCAN_MAX];
static uint16_t s_scan_count = 0U;
static uint8_t s_scan_state = ESP_SCAN_IDLE;
static uint32_t s_scan_starts = 0U;
static uint32_t s_scan_dones = 0U;
/* Only the event-loop task uses it: the results gathered at SCAN_DONE, then copied. */
static owlink_scan_entry_t s_scan_staging[OWLINK_ESP_IDF_SCAN_MAX];

/* The health probe, under s_mux: one esp_ping session per probe, results only from the stored
 * one, at most OWLINK_ESP_IDF_PING_LIVE_MAX alive (docs/ports.md#probes). */
#define OWLINK_ESP_IDF_PING_LIVE_MAX 2U
static esp_ping_handle_t s_ping = NULL;
static owlink_probe_read_t s_ping_result = OWLINK_PROBE_RUNNING;
static uint8_t s_ping_live = 0U;

/* Call the wake hook: the event handlers call this after their critical section, in the
 * event-loop task. */
static void esp_notify(void)
{
  owlink_wake_fn_t fn;
  void *arg;

  portENTER_CRITICAL(&s_mux);
  fn = s_wake_fn;
  arg = s_wake_arg;
  portEXIT_CRITICAL(&s_mux);
  if (fn != NULL)
  {
    fn(arg);
  }
}

/* The length of a scan record's SSID (terminated within its 33 bytes; strnlen() isn't C99). */
static size_t esp_ssid_len(const uint8_t *ssid, size_t size)
{
  size_t n = 0U;

  while ((n < size) && (ssid[n] != 0U))
  {
    n++;
  }

  return n;
}

/* WIFI_EVENT_SCAN_DONE, in the event-loop task: the current scan's results go to the buffer
 * (the driver's list is read here, outside the critical section); a stale one's list is only
 * freed. */
static void esp_on_scan_done(const wifi_event_sta_scan_done_t *done)
{
  wifi_ap_record_t ap;
  owlink_scan_entry_t entry;
  uint16_t staged = 0U;
  uint16_t i;
  bool current;

  portENTER_CRITICAL(&s_mux);
  s_scan_dones++;
  current = (s_scan_state == ESP_SCAN_RUNNING) && (s_scan_dones == s_scan_starts);
  portEXIT_CRITICAL(&s_mux);
  if (current && (done != NULL) && (done->status == 0U))
  {
    for (i = 0U; (i < (uint16_t)done->number) && (esp_wifi_scan_get_ap_record(&ap) == ESP_OK);
         i++)
    {
      (void)memset(&entry, 0, sizeof(entry));
      owlink_scan_set_ssid(&entry, ap.ssid, esp_ssid_len(ap.ssid, sizeof(ap.ssid)));
      (void)memcpy(entry.bssid, ap.bssid, sizeof(entry.bssid));
      entry.rssi_dbm = (int16_t)ap.rssi;
      entry.channel = ap.primary;
      entry.open = (ap.authmode == WIFI_AUTH_OPEN);
      owlink_scan_keep(s_scan_staging, OWLINK_ESP_IDF_SCAN_MAX, &staged, &entry);
    }
  }
  (void)esp_wifi_clear_ap_list(); /* whatever is left, also a stale scan's */

  portENTER_CRITICAL(&s_mux);
  if (current && (s_scan_state == ESP_SCAN_RUNNING) && (s_scan_dones == s_scan_starts))
  {
    if ((done != NULL) && (done->status == 0U))
    {
      (void)memcpy(s_scan, s_scan_staging, sizeof(s_scan));
      s_scan_count = staged;
      s_scan_state = ESP_SCAN_DONE;
    }
    else
    {
      s_scan_state = ESP_SCAN_FAILED;
    }
  }
  portEXIT_CRITICAL(&s_mux);
}

/* Abandon a scan still running (leave(), join()): esp_wifi_connect() fails while the driver
 * scans. The stop posts a SCAN_DONE, which esp_on_scan_done() then treats as stale. */
static void esp_scan_abandon(void)
{
  bool running;

  portENTER_CRITICAL(&s_mux);
  running = (s_scan_state == ESP_SCAN_RUNNING);
  if (running)
  {
    s_scan_state = ESP_SCAN_IDLE;
  }
  portEXIT_CRITICAL(&s_mux);
  if (running)
  {
    (void)esp_wifi_scan_stop();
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
    esp_on_scan_done((const wifi_event_sta_scan_done_t *)data);
  }
  portENTER_CRITICAL(&s_mux);
  switch (id)
  {
  case WIFI_EVENT_STA_START:
  case WIFI_EVENT_STA_STOP:
    if (id == WIFI_EVENT_STA_START)
    {
      owlink_esp_on_start(&s_rec);
    }
    else
    {
      owlink_esp_on_stop(&s_rec);
    }
    s_scan_starts = 0U;
    s_scan_dones = 0U;
    if (s_scan_state == ESP_SCAN_RUNNING)
    {
      s_scan_state = ESP_SCAN_FAILED;
    }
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

/* esp_ping's callbacks, in the session's own task, before its end: the stored session's
 * result only. */
static void esp_on_ping_success(esp_ping_handle_t hdl, void *args)
{
  (void)args;
  portENTER_CRITICAL(&s_mux);
  if ((s_ping != NULL) && (hdl == s_ping))
  {
    s_ping_result = OWLINK_PROBE_OK;
  }
  portEXIT_CRITICAL(&s_mux);
}

static void esp_on_ping_timeout(esp_ping_handle_t hdl, void *args)
{
  (void)args;
  portENTER_CRITICAL(&s_mux);
  if ((s_ping != NULL) && (hdl == s_ping))
  {
    s_ping_result = OWLINK_PROBE_FAILED;
  }
  portEXIT_CRITICAL(&s_mux);
}

/* The session's end: deleted here, under s_mux (esp_ping_stop() writes the same flags); its
 * task frees it later. The stored one's end wakes the manager. */
static void esp_on_ping_end(esp_ping_handle_t hdl, void *args)
{
  bool current;

  (void)args;
  portENTER_CRITICAL(&s_mux);
  current = (s_ping != NULL) && (hdl == s_ping);
  if (current)
  {
    s_ping = NULL;
    if (s_ping_result == OWLINK_PROBE_RUNNING)
    {
      s_ping_result = OWLINK_PROBE_FAILED;
    }
  }
  if (s_ping_live > 0U)
  {
    s_ping_live--;
  }
  (void)esp_ping_delete_session(hdl);
  portEXIT_CRITICAL(&s_mux);
  if (current)
  {
    esp_notify();
  }
}

/* Under s_mux: the stored session (if any) is stopped and forgotten; its end still comes. */
static void esp_ping_abandon_locked(void)
{
  if (s_ping != NULL)
  {
    (void)esp_ping_stop(s_ping);
    s_ping = NULL;
  }
  s_ping_result = OWLINK_PROBE_RUNNING;
}

void owlink_esp_idf_set_wake(owlink_wake_fn_t fn, void *arg)
{
  portENTER_CRITICAL(&s_mux);
  s_wake_fn = fn;
  s_wake_arg = (fn != NULL) ? arg : NULL;
  portEXIT_CRITICAL(&s_mux);
}

/* join() and join_bssid(): @p bssid NULL for any access point; @p channel 0 for no hint. */
static bool esp_join_ap(const char *ssid, const char *password, const uint8_t *bssid,
                        uint8_t channel)
{
  wifi_config_t config;
  size_t ssid_len = strlen(ssid);
  size_t password_len = (password != NULL) ? strlen(password) : 0U;
  bool started = false;

  esp_scan_abandon();
  /* Not associated, no kept failure, no leave pending, and this SSID joined, before the
   * driver call: the previous association and its late events never count as this join's.
   * There is no waiting here: while our leave()'s DISCONNECTED hasn't come, link_status()
   * reads LEAVING and the manager holds this join, on its own clock (leave_timeout_ms). */
  portENTER_CRITICAL(&s_mux);
  owlink_esp_on_join(&s_rec, ssid);
  portEXIT_CRITICAL(&s_mux);
  /* The SSID may use all 32 bytes and the password all 64 (a hex key): neither needs a
   * terminator there. Longer ones can't be joined. */
  if ((ssid_len <= sizeof(config.sta.ssid)) && (password_len <= sizeof(config.sta.password)))
  {
    (void)memset(&config, 0, sizeof(config));
    (void)memcpy(config.sta.ssid, ssid, ssid_len);
    if (password_len > 0U)
    {
      (void)memcpy(config.sta.password, password, password_len);
    }
    if (bssid != NULL)
    {
      config.sta.bssid_set = true;
      (void)memcpy(config.sta.bssid, bssid, sizeof(config.sta.bssid));
    }
    config.sta.channel = channel; /* 0: no hint */
    /* In RAM only (the port's init set the storage): no NVS write. */
    started = (esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK) && (esp_wifi_connect() == ESP_OK);
  }

  return started;
}

static bool esp_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  return esp_join_ap(ssid, password, NULL, 0U);
}

static bool esp_join_bssid(void *ctx, const char *ssid, const char *password,
                           const uint8_t bssid[6], uint8_t channel)
{
  (void)ctx;
  return esp_join_ap(ssid, password, bssid, channel);
}

static void esp_leave(void *ctx)
{
  (void)ctx;
  /* Recorded first: not associated, no kept failure, no SSID joined, so the disconnect's own
   * event (reason 8) and any late event change nothing. */
  portENTER_CRITICAL(&s_mux);
  owlink_esp_on_leave(&s_rec);
  esp_ping_abandon_locked();
  portEXIT_CRITICAL(&s_mux);
  esp_scan_abandon();
  (void)esp_wifi_disconnect();
}

/* An echo to @p target, or (0.0.0.0) to the station's gateway, through a new esp_ping session;
 * false (skipped) without a gateway, at the session cap, or when no session could be made. */
static bool esp_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  esp_ping_callbacks_t cbs;
  esp_ping_handle_t hdl = NULL;
  esp_netif_ip_info_t ip;
  uint8_t to[4];
  bool room;
  bool sent = false;

  (void)ctx;
  (void)memcpy(to, target, sizeof(to));
  if ((to[0] == 0U) && (to[1] == 0U) && (to[2] == 0U) && (to[3] == 0U) &&
      (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK))
  {
    to[0] = esp_ip4_addr1(&ip.gw);
    to[1] = esp_ip4_addr2(&ip.gw);
    to[2] = esp_ip4_addr3(&ip.gw);
    to[3] = esp_ip4_addr4(&ip.gw);
  }
  portENTER_CRITICAL(&s_mux);
  room = (s_ping_live < OWLINK_ESP_IDF_PING_LIVE_MAX);
  portEXIT_CRITICAL(&s_mux);
  if (room && ((to[0] != 0U) || (to[1] != 0U) || (to[2] != 0U) || (to[3] != 0U)))
  {
    config.count = 1U;
    config.interval_ms = 0U;
    config.timeout_ms = timeout_ms;
    IP_ADDR4(&config.target_addr, to[0], to[1], to[2], to[3]);
    (void)memset(&cbs, 0, sizeof(cbs));
    cbs.on_ping_success = esp_on_ping_success;
    cbs.on_ping_timeout = esp_on_ping_timeout;
    cbs.on_ping_end = esp_on_ping_end;
    /* Made outside s_mux (it allocates and creates a task); stored before the start, since
     * the session's task may end it before esp_ping_start() returns. */
    if (esp_ping_new_session(&config, &cbs, &hdl) == ESP_OK)
    {
      portENTER_CRITICAL(&s_mux);
      esp_ping_abandon_locked();
      s_ping = hdl;
      s_ping_live++;
      portEXIT_CRITICAL(&s_mux);
      sent = (esp_ping_start(hdl) == ESP_OK);
      if (!sent)
      {
        /* Never started, so no end callback: forgotten and deleted here. */
        portENTER_CRITICAL(&s_mux);
        if (s_ping == hdl)
        {
          s_ping = NULL;
        }
        s_ping_live--;
        (void)esp_ping_delete_session(hdl);
        portEXIT_CRITICAL(&s_mux);
      }
    }
  }

  return sent;
}

static owlink_probe_read_t esp_probe_read(void *ctx)
{
  owlink_probe_read_t result;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  result = s_ping_result;
  portEXIT_CRITICAL(&s_mux);

  return result;
}

/* Start a scan (all channels, the driver's defaults); its end is WIFI_EVENT_SCAN_DONE. */
static bool esp_scan_start(void *ctx)
{
  bool started;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  s_scan_state = ESP_SCAN_RUNNING;
  s_scan_count = 0U;
  s_scan_starts++;
  portEXIT_CRITICAL(&s_mux);
  started = (esp_wifi_scan_start(NULL, false) == ESP_OK);
  if (!started)
  {
    portENTER_CRITICAL(&s_mux);
    s_scan_state = ESP_SCAN_IDLE;
    s_scan_starts--;
    portEXIT_CRITICAL(&s_mux);
  }

  return started;
}

static owlink_scan_poll_t esp_scan_poll(void *ctx)
{
  owlink_scan_poll_t result;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  if (s_scan_state == ESP_SCAN_RUNNING)
  {
    result = OWLINK_SCAN_RUNNING;
  }
  else if (s_scan_state == ESP_SCAN_DONE)
  {
    result = OWLINK_SCAN_DONE;
  }
  else
  {
    result = OWLINK_SCAN_FAILED;
  }
  portEXIT_CRITICAL(&s_mux);

  return result;
}

static bool esp_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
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

static void esp_link_status(void *ctx, owlink_link_status_t *out)
{
  owlink_esp_record_t rec;
  esp_netif_ip_info_t ip;
  bool has_address = false;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  rec = s_rec;
  portEXIT_CRITICAL(&s_mux);

  /* Read live: the lwIP netif's address while the netif is up. IP_EVENT_STA_LOST_IP is not
   * used, as ESP-IDF posts it only after its lost-IP timer, while lwIP removes the address
   * the moment a lease expires. */
  if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK)
  {
    has_address = (ip.ip.addr != 0U);
  }
  owlink_esp_link(&rec, has_address, out);
}

/* Stop and start the Wi-Fi driver (radio off and on). OFF is recorded first: the STA_STOP
 * and STA_START events reach the handler later and in order, so a stale "up" can't be read
 * in between, and STARTING ends on the new STA_START. */
static void esp_radio_restart(void *ctx)
{
  esp_err_t err;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  owlink_esp_mark_off(&s_rec);
  portEXIT_CRITICAL(&s_mux);

  err = esp_wifi_stop();
  if (err != ESP_OK)
  {
    ESP_LOGW(TAG, "esp_wifi_stop: %s", esp_err_to_name(err));
  }
  /* A start that fails leaves the interface OFF: STARTING times out as a driver error. */
  err = esp_wifi_start();
  if (err != ESP_OK)
  {
    ESP_LOGE(TAG, "esp_wifi_start: %s", esp_err_to_name(err));
  }
}

static uint32_t esp_now_ms(void *ctx)
{
  (void)ctx;
  /* Not the tick count times the tick period, which jumps when the tick counter wraps
   * unless the tick is 1 ms. */
  return (uint32_t)(esp_timer_get_time() / 1000);
}

static uint32_t esp_rand32(void *ctx)
{
  (void)ctx;
  return esp_random();
}

static void esp_info(void *ctx, owlink_info_t *out)
{
  owlink_esp_record_t rec;
  esp_netif_ip_info_t ip;
  wifi_ap_record_t ap;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  rec = s_rec;
  portEXIT_CRITICAL(&s_mux);

  /* The address only while associated (read outside the critical section): between our
   * leave() or join() and the disconnect's event, the netif still holds the previous one. */
  if (rec.started && rec.associated && (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) &&
      (ip.ip.addr != 0U))
  {
    out->has_ip = true;
    out->ip[0] = esp_ip4_addr1(&ip.ip);
    out->ip[1] = esp_ip4_addr2(&ip.ip);
    out->ip[2] = esp_ip4_addr3(&ip.ip);
    out->ip[3] = esp_ip4_addr4(&ip.ip);
  }
  /* Answers only while associated. */
  if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
  {
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)ap.rssi;
    out->has_channel = true;
    out->channel = ap.primary;
    out->has_bssid = true;
    (void)memcpy(out->bssid, ap.bssid, sizeof(out->bssid));
  }
}

esp_netif_t *owlink_esp_idf_create_sta_netif(void)
{
  esp_err_t err = ESP_OK;

  if (s_netif == NULL)
  {
    portENTER_CRITICAL(&s_mux);
    owlink_esp_record_init(&s_rec);
    portEXIT_CRITICAL(&s_mux);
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
      s_netif = esp_netif_create_default_wifi_sta();
    }
    if (s_netif == NULL)
    {
      ESP_LOGE(TAG, "station netif not created: %s", esp_err_to_name(err));
    }
  }

  return s_netif;
}

owlink_result_t owlink_esp_idf_port(owlink_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  esp_err_t err = ESP_ERR_INVALID_ARG;

  if (port != NULL)
  {
    if (s_netif == NULL)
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
      (void)memset(port, 0, sizeof(*port));
      port->ctx = NULL;
      port->join = esp_join;
      port->leave = esp_leave;
      port->link_status = esp_link_status;
      port->radio_restart = esp_radio_restart;
      port->now_ms = esp_now_ms;
      port->rand32 = esp_rand32;
      port->info = esp_info;
      port->scan_start = esp_scan_start;
      port->scan_poll = esp_scan_poll;
      port->scan_entry = esp_scan_entry;
      port->probe_start = esp_probe_start;
      port->probe_read = esp_probe_read;
      port->join_bssid = esp_join_bssid;
    }
  }

  if (result != OWLINK_OK)
  {
    ESP_LOGE(TAG, "port init failed: %s", esp_err_to_name(err));
  }

  return result;
}
