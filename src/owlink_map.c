/**
 * @file owlink_map.c
 * @brief The ports' rules as pure functions (see owlink_map.h and the mapping table
 *        in README.md).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include "owlink_map.h"

static void map_set(owlink_link_status_t *out, owlink_link_t link,
                    owlink_reason_t reason, int32_t raw)
{
  out->link = link;
  out->reason = reason;
  out->raw = raw;
}

/*---------------------------------------------------------------------------------------
 * ESP-IDF (ESP-IDF and Arduino ESP32 ports)
 *-------------------------------------------------------------------------------------*/

void owlink_map_esp_reason(uint32_t reason, owlink_link_status_t *out)
{
  owlink_link_t link = OWLINK_LINK_FAILED;
  owlink_reason_t mapped;

  switch (reason)
  {
  case OWLINK_ESP_REASON_ASSOC_LEAVE:
    /* Our own leave or restart: not a failure. */
    link = OWLINK_LINK_DOWN;
    mapped = OWLINK_REASON_NONE;
    break;
  case OWLINK_ESP_REASON_AUTH_FAIL:
  case OWLINK_ESP_REASON_CONNECTION_FAIL:
  case OWLINK_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT:
  case OWLINK_ESP_REASON_HANDSHAKE_TIMEOUT:
    mapped = OWLINK_REASON_AUTH_FAILED;
    break;
  case OWLINK_ESP_REASON_NO_AP_FOUND:
  case OWLINK_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC:
  case OWLINK_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE:
  case OWLINK_ESP_REASON_NO_AP_FOUND_IN_RSSI:
    mapped = OWLINK_REASON_AP_NOT_FOUND;
    break;
  case OWLINK_ESP_REASON_ASSOC_FAIL:
    mapped = OWLINK_REASON_ASSOC_FAILED;
    break;
  default:
    /* 200 (beacon timeout) and every reason not listed. */
    mapped = OWLINK_REASON_LINK_LOST;
    break;
  }

  map_set(out, link, mapped, (int32_t)reason);
}

void owlink_esp_record_init(owlink_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
}

void owlink_esp_on_start(owlink_esp_record_t *rec)
{
  rec->started = true;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
}

void owlink_esp_on_stop(owlink_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
}

void owlink_esp_on_connected(owlink_esp_record_t *rec)
{
  if (rec->started)
  {
    rec->associated = true;
  }
}

void owlink_esp_on_disconnected(owlink_esp_record_t *rec, uint32_t reason)
{
  if (rec->started)
  {
    rec->associated = false;
    if (reason != OWLINK_ESP_REASON_ASSOC_LEAVE)
    {
      rec->failure_kept = true;
      rec->reason = reason;
    }
  }
}

void owlink_esp_mark_off(owlink_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
}

void owlink_esp_clear_failure(owlink_esp_record_t *rec)
{
  rec->failure_kept = false;
  rec->reason = 0U;
}

void owlink_esp_link(const owlink_esp_record_t *rec, bool has_address,
                     owlink_link_status_t *out)
{
  if (!rec->started)
  {
    map_set(out, OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  }
  else if (rec->failure_kept)
  {
    owlink_map_esp_reason(rec->reason, out);
  }
  else if (rec->associated)
  {
    map_set(out, has_address ? OWLINK_LINK_UP : OWLINK_LINK_NO_IP,
            OWLINK_REASON_NONE, 0);
  }
  else
  {
    map_set(out, OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  }
}

/*---------------------------------------------------------------------------------------
 * cyw43 (Pico SDK and arduino-pico ports)
 *-------------------------------------------------------------------------------------*/

void owlink_cyw43_arm(owlink_cyw43_join_t *join)
{
  join->armed = true;
}

void owlink_cyw43_disarm(owlink_cyw43_join_t *join)
{
  join->armed = false;
}

void owlink_cyw43_link(owlink_cyw43_join_t *join, int32_t code,
                       owlink_link_status_t *out)
{
  switch (code)
  {
  case OWLINK_CYW43_LINK_UP:
    join->armed = false;
    map_set(out, OWLINK_LINK_UP, OWLINK_REASON_NONE, code);
    break;
  case OWLINK_CYW43_LINK_NOIP:
    map_set(out, OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, code);
    break;
  case OWLINK_CYW43_LINK_JOIN:
    map_set(out, OWLINK_LINK_JOINING, OWLINK_REASON_NONE, code);
    break;
  case OWLINK_CYW43_LINK_BADAUTH:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, code);
    break;
  case OWLINK_CYW43_LINK_NONET:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, code);
    break;
  case OWLINK_CYW43_LINK_FAIL:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_ASSOC_FAILED, code);
    break;
  default:
    /* DOWN, and codes outside -3..3. During the port's own join, the attempt ended
     * without leaving a code. */
    if (join->armed)
    {
      map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_CONNECT_FAILED, code);
    }
    else
    {
      map_set(out, OWLINK_LINK_DOWN, OWLINK_REASON_NONE, code);
    }
    break;
  }
}

/*---------------------------------------------------------------------------------------
 * UNO R4 (WiFiS3; the bridge firmware's status)
 *-------------------------------------------------------------------------------------*/

void owlink_wl_link(int32_t status, bool has_address, owlink_link_status_t *out)
{
  switch (status)
  {
  case OWLINK_WL_CONNECTED:
    /* The bridge firmware sets it on association, not on getting an address. */
    map_set(out, has_address ? OWLINK_LINK_UP : OWLINK_LINK_NO_IP,
            OWLINK_REASON_NONE, status);
    break;
  case OWLINK_WL_NO_SSID_AVAIL:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, status);
    break;
  case OWLINK_WL_CONNECT_FAILED:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_CONNECT_FAILED, status);
    break;
  case OWLINK_WL_CONNECTION_LOST:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST, status);
    break;
  case OWLINK_WL_NO_MODULE:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_DRIVER_ERROR, status);
    break;
  default:
    /* 0 (idle, also after any disconnect and when the module doesn't answer), 6, a scan
     * result and the access-point states. */
    map_set(out, OWLINK_LINK_DOWN, OWLINK_REASON_NONE, status);
    break;
  }
}
