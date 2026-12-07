/**
 * @file wifi_conn_mgr_esp_idf.c
 * @brief wifi_conn_mgr port for ESP-IDF (see wifi_conn_mgr_esp_idf.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "wifi_conn_mgr_map.h"
#include "wifi_conn_mgr_esp_idf.h"

/* wifi_conn_mgr_map.c uses these numbers: an ESP-IDF that renumbers fails the build here. */
_Static_assert(WIFI_REASON_ASSOC_LEAVE == WIFI_CONN_MGR_ESP_REASON_ASSOC_LEAVE,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT == WIFI_CONN_MGR_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_BEACON_TIMEOUT == WIFI_CONN_MGR_ESP_REASON_BEACON_TIMEOUT,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND == WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_AUTH_FAIL == WIFI_CONN_MGR_ESP_REASON_AUTH_FAIL,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_ASSOC_FAIL == WIFI_CONN_MGR_ESP_REASON_ASSOC_FAIL,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_HANDSHAKE_TIMEOUT == WIFI_CONN_MGR_ESP_REASON_HANDSHAKE_TIMEOUT,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_CONNECTION_FAIL == WIFI_CONN_MGR_ESP_REASON_CONNECTION_FAIL,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ==
                   WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ==
                   WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE,
               "ESP-IDF disconnect reasons changed");
_Static_assert(WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD ==
                   WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_RSSI,
               "ESP-IDF disconnect reasons changed");

static const char *TAG = "wifi_conn_mgr";

/* What the event handlers saw (wifi_conn_mgr_map.c holds the rules), under s_mux: the
 * handlers run in the event-loop task, the reads in the manager's task. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static wifi_conn_mgr_esp_record_t s_rec;

static esp_netif_t *s_netif = NULL;
static StaticSemaphore_t s_mutex_buf;
static SemaphoreHandle_t s_mutex = NULL;
static bool s_registered = false;

/* Registered before the station netif is created (wifi_conn_mgr_esp_idf_create_sta_netif()):
 * ESP-IDF runs an event's handlers in registration order, so this runs before esp_netif's
 * disconnect handler and the port records "not associated" before the address is cleared. */
static void esp_on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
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

static void esp_clear_failure(void)
{
  portENTER_CRITICAL(&s_mux);
  wifi_conn_mgr_esp_clear_failure(&s_rec);
  portEXIT_CRITICAL(&s_mux);
}

static bool esp_join(void *ctx, const char *ssid, const char *password)
{
  wifi_config_t config;
  size_t ssid_len = strlen(ssid);
  size_t password_len = (password != NULL) ? strlen(password) : 0U;
  bool started = false;

  (void)ctx;
  esp_clear_failure();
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
    /* In RAM only (the port's init set the storage): no NVS write. */
    started = (esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK) && (esp_wifi_connect() == ESP_OK);
  }

  return started;
}

static void esp_leave(void *ctx)
{
  (void)ctx;
  /* Cleared first: the disconnect's own event (reason 8) is then a plain DOWN. */
  esp_clear_failure();
  (void)esp_wifi_disconnect();
}

static void esp_link_status(void *ctx, wifi_conn_mgr_link_status_t *out)
{
  wifi_conn_mgr_esp_record_t rec;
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
  wifi_conn_mgr_esp_link(&rec, has_address, out);
}

/* Stop and start the Wi-Fi driver (radio off and on). OFF is recorded first: the STA_STOP
 * and STA_START events reach the handler later and in order, so a stale "up" can't be read
 * in between, and STARTING ends on the new STA_START. */
static void esp_radio_restart(void *ctx)
{
  esp_err_t err;

  (void)ctx;
  portENTER_CRITICAL(&s_mux);
  wifi_conn_mgr_esp_mark_off(&s_rec);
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

static void esp_lock(void *ctx)
{
  (void)ctx;
  (void)xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void esp_unlock(void *ctx)
{
  (void)ctx;
  (void)xSemaphoreGive(s_mutex);
}

static void esp_info(void *ctx, wifi_conn_mgr_info_t *out)
{
  esp_netif_ip_info_t ip;
  wifi_ap_record_t ap;

  (void)ctx;
  if ((esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) && (ip.ip.addr != 0U))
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
  }
}

esp_netif_t *wifi_conn_mgr_esp_idf_create_sta_netif(void)
{
  esp_err_t err = ESP_OK;

  if (s_netif == NULL)
  {
    portENTER_CRITICAL(&s_mux);
    wifi_conn_mgr_esp_record_init(&s_rec);
    portEXIT_CRITICAL(&s_mux);
    if (!s_registered)
    {
      err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, esp_on_wifi_event,
                                                NULL, NULL);
      s_registered = (err == ESP_OK);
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

bool wifi_conn_mgr_esp_idf_port(wifi_conn_mgr_port_t *port)
{
  bool ok = false;
  esp_err_t err = ESP_ERR_INVALID_ARG;

  if (port != NULL)
  {
    if (s_mutex == NULL)
    {
      s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
    }

    if (s_netif == NULL)
    {
      err = ESP_ERR_INVALID_STATE; /* wifi_conn_mgr_esp_idf_create_sta_netif() first */
    }
    else if (s_mutex == NULL)
    {
      err = ESP_ERR_NO_MEM;
    }
    else
    {
      err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }

    if (err == ESP_OK)
    {
      (void)memset(port, 0, sizeof(*port));
      port->ctx = NULL;
      port->join = esp_join;
      port->leave = esp_leave;
      port->link_status = esp_link_status;
      port->radio_restart = esp_radio_restart;
      port->now_ms = esp_now_ms;
      port->rand32 = esp_rand32;
      port->lock = esp_lock;
      port->unlock = esp_unlock;
      port->info = esp_info;
      ok = true;
    }
  }

  if (!ok)
  {
    ESP_LOGE(TAG, "port init failed: %s", esp_err_to_name(err));
  }

  return ok;
}
