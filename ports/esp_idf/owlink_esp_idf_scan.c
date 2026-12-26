/**
 * @file owlink_esp_idf_scan.c
 * @brief The ESP-IDF port's scan (see owlink_esp_idf.h): all channels with the driver's
 *        defaults, its results copied at WIFI_EVENT_SCAN_DONE.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_wifi.h"
#include "owlink_map.h"
#include "owlink_esp_idf_internal.h"

/* The scan (owlink_map.h's buffer), under owlink_esp_idf_mux: filled in the event-loop task at
 * SCAN_DONE, read by the poller and by owlink_get_scan_entry() in any task. A SCAN_DONE is the
 * current scan's when it is the one the starts are waiting for (a stopped scan posts one too);
 * the counts start over at STA_START and STA_STOP (owlink_esp_idf_scan_reset_locked()), so one
 * lost with a stopped interface can't make every later scan look late. */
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
void owlink_esp_idf_scan_done(const wifi_event_sta_scan_done_t *done)
{
  wifi_ap_record_t ap;
  owlink_scan_entry_t entry;
  uint16_t staged = 0U;
  uint16_t i;
  bool current;

  portENTER_CRITICAL(&owlink_esp_idf_mux);
  s_scan_dones++;
  current = (s_scan_state == ESP_SCAN_RUNNING) && (s_scan_dones == s_scan_starts);
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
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

  portENTER_CRITICAL(&owlink_esp_idf_mux);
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
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
}

/* Abandon a scan still running (leave(), join()): esp_wifi_connect() fails while the driver
 * scans. The stop posts a SCAN_DONE, which owlink_esp_idf_scan_done() then treats as stale. */
void owlink_esp_idf_scan_abandon(void)
{
  bool running;

  portENTER_CRITICAL(&owlink_esp_idf_mux);
  running = (s_scan_state == ESP_SCAN_RUNNING);
  if (running)
  {
    s_scan_state = ESP_SCAN_IDLE;
  }
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
  if (running)
  {
    (void)esp_wifi_scan_stop();
  }
}

/* Under owlink_esp_idf_mux, at STA_START and STA_STOP: the counts start over, so one
 * SCAN_DONE lost with a stopped interface can't make every later scan look late. */
void owlink_esp_idf_scan_reset_locked(void)
{
  s_scan_starts = 0U;
  s_scan_dones = 0U;
  if (s_scan_state == ESP_SCAN_RUNNING)
  {
    s_scan_state = ESP_SCAN_FAILED;
  }
}

/* Start a scan (all channels, the driver's defaults); its end is WIFI_EVENT_SCAN_DONE. */
bool owlink_esp_idf_scan_start(void *ctx)
{
  bool started;

  (void)ctx;
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  s_scan_state = ESP_SCAN_RUNNING;
  s_scan_count = 0U;
  s_scan_starts++;
  portEXIT_CRITICAL(&owlink_esp_idf_mux);
  started = (esp_wifi_scan_start(NULL, false) == ESP_OK);
  if (!started)
  {
    portENTER_CRITICAL(&owlink_esp_idf_mux);
    s_scan_state = ESP_SCAN_IDLE;
    s_scan_starts--;
    portEXIT_CRITICAL(&owlink_esp_idf_mux);
  }

  return started;
}

owlink_scan_poll_t owlink_esp_idf_scan_poll(void *ctx)
{
  owlink_scan_poll_t result;

  (void)ctx;
  portENTER_CRITICAL(&owlink_esp_idf_mux);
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
  portEXIT_CRITICAL(&owlink_esp_idf_mux);

  return result;
}

bool owlink_esp_idf_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool found;

  (void)ctx;
  portENTER_CRITICAL(&owlink_esp_idf_mux);
  found = index < s_scan_count;
  if (found)
  {
    *out = s_scan[index];
  }
  portEXIT_CRITICAL(&owlink_esp_idf_mux);

  return found;
}
