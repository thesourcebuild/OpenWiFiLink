/**
 * @file owlink_esp_idf_radio.c
 * @brief The ESP-IDF port's link functions (see owlink_esp_idf.h): join, join by BSSID, leave,
 *        link status, radio restart, info, the clock and the random numbers.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "probes/esp_idf/owlink_esp_idf_dns.h"
#include "probes/esp_idf/owlink_esp_idf_http.h"
#include "probes/esp_idf/owlink_esp_idf_ping.h"
#include "owlink_map.h"
#include "owlink_esp_idf_internal.h"

static const char *TAG = "owlink";

/* join() and join_bssid(): @p bssid NULL for any access point; @p channel 0 for no hint. */
static bool esp_join_ap(const char *ssid, const char *password, const uint8_t *bssid,
                        uint8_t channel)
{
  wifi_config_t config;
  size_t ssid_len = strlen(ssid);
  size_t password_len = (password != NULL) ? strlen(password) : 0U;
  bool started = false;

  owlink_esp_idf_scan_abandon();
  /* Not associated, no kept failure, no leave pending, and this SSID joined, before the
   * driver call: the previous association and its late events never count as this join's.
   * There is no waiting here: while our leave()'s DISCONNECTED hasn't come, link_status()
   * reads LEAVING and the manager holds this join, on its own clock (leave_timeout_ms). */
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  owlink_esp_on_join(&owlink_esp_idf_record, ssid);
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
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
    started = (esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK) &&
              (esp_wifi_connect() == ESP_OK);
  }

  return started;
}

bool owlink_esp_idf_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  return esp_join_ap(ssid, password, NULL, 0U);
}

bool owlink_esp_idf_join_bssid(void *ctx, const char *ssid, const char *password,
                               const uint8_t bssid[6], uint8_t channel)
{
  (void)ctx;
  return esp_join_ap(ssid, password, bssid, channel);
}

void owlink_esp_idf_leave(void *ctx)
{
  (void)ctx;
  /* Recorded first: not associated, no kept failure, no SSID joined, so the disconnect's own
   * event (reason 8) and any late event change nothing. */
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  owlink_esp_on_leave(&owlink_esp_idf_record);
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
  owlink_esp_idf_ping_abandon();
  owlink_esp_idf_dns_abandon();
  owlink_esp_idf_http_abandon();
  owlink_esp_idf_scan_abandon();
  (void)esp_wifi_disconnect();
}

void owlink_esp_idf_link_status(void *ctx, owlink_link_status_t *out)
{
  owlink_esp_record_t rec;
  esp_netif_ip_info_t ip;
  bool has_address = false;

  (void)ctx;
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  rec = owlink_esp_idf_record;
  portEXIT_CRITICAL(&owlink_esp_idf_mux);

  /* Read live: the lwIP netif's address while the netif is up. IP_EVENT_STA_LOST_IP is not
   * used, as ESP-IDF posts it only after its lost-IP timer, while lwIP removes the address
   * the moment a lease expires. */
  if (esp_netif_get_ip_info(owlink_esp_idf_netif, &ip) == ESP_OK)
  {
    has_address = (ip.ip.addr != 0U);
  }
  owlink_esp_link(&rec, has_address, out);
  /* The internet probe's deadline: nothing stays open once the core stops reading. */
  owlink_esp_idf_dns_check(owlink_esp_idf_now_ms(NULL));
  owlink_esp_idf_http_check(owlink_esp_idf_now_ms(NULL));
}

/* Stop and start the Wi-Fi driver (radio off and on). OFF is recorded first: the STA_STOP
 * and STA_START events reach the handler later and in order, so a stale "up" can't be read
 * in between, and STARTING ends on the new STA_START. */
void owlink_esp_idf_radio_restart(void *ctx)
{
  esp_err_t err;

  (void)ctx;
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  owlink_esp_mark_off(&owlink_esp_idf_record);
  portEXIT_CRITICAL(&owlink_esp_idf_mux);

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

uint32_t owlink_esp_idf_now_ms(void *ctx)
{
  (void)ctx;
  /* Not the tick count times the tick period, which jumps when the tick counter wraps
   * unless the tick is 1 ms. */
  return (uint32_t)(esp_timer_get_time() / 1000);
}

uint32_t owlink_esp_idf_rand32(void *ctx)
{
  (void)ctx;
  return esp_random();
}

void owlink_esp_idf_info(void *ctx, owlink_info_t *out)
{
  owlink_esp_record_t rec;
  esp_netif_ip_info_t ip;
  wifi_ap_record_t ap;

  (void)ctx;
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  rec = owlink_esp_idf_record;
  portEXIT_CRITICAL(&owlink_esp_idf_mux);

  /* The address only while associated (read outside the critical section): between our
   * leave() or join() and the disconnect's event, the netif still holds the previous one. */
  if (rec.started && rec.associated &&
      (esp_netif_get_ip_info(owlink_esp_idf_netif, &ip) == ESP_OK) && (ip.ip.addr != 0U))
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
