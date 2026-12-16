/**
 * @file wifi_conn_mgr_map.c
 * @brief The ports' rules as pure functions (see wifi_conn_mgr_map.h and the mapping table
 *        in README.md).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include "wifi_conn_mgr_map.h"

static void map_set(wifi_conn_mgr_link_status_t *out, wifi_conn_mgr_link_t link,
                    wifi_conn_mgr_reason_t reason, int32_t raw)
{
  out->link = link;
  out->reason = reason;
  out->raw = raw;
}

/*---------------------------------------------------------------------------------------
 * ESP-IDF (ESP-IDF and Arduino ESP32 ports)
 *-------------------------------------------------------------------------------------*/

void wifi_conn_mgr_map_esp_reason(uint32_t reason, wifi_conn_mgr_link_status_t *out)
{
  wifi_conn_mgr_link_t link = WIFI_CONN_MGR_LINK_FAILED;
  wifi_conn_mgr_reason_t mapped;

  switch (reason)
  {
  case WIFI_CONN_MGR_ESP_REASON_ASSOC_LEAVE:
    /* Our own leave or restart: not a failure. */
    link = WIFI_CONN_MGR_LINK_DOWN;
    mapped = WIFI_CONN_MGR_REASON_NONE;
    break;
  case WIFI_CONN_MGR_ESP_REASON_AUTH_FAIL:
  case WIFI_CONN_MGR_ESP_REASON_CONNECTION_FAIL:
  case WIFI_CONN_MGR_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT:
  case WIFI_CONN_MGR_ESP_REASON_HANDSHAKE_TIMEOUT:
    mapped = WIFI_CONN_MGR_REASON_AUTH_FAILED;
    break;
  case WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND:
  case WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC:
  case WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE:
  case WIFI_CONN_MGR_ESP_REASON_NO_AP_FOUND_IN_RSSI:
    mapped = WIFI_CONN_MGR_REASON_AP_NOT_FOUND;
    break;
  case WIFI_CONN_MGR_ESP_REASON_ASSOC_FAIL:
    mapped = WIFI_CONN_MGR_REASON_ASSOC_FAILED;
    break;
  default:
    /* 200 (beacon timeout) and every reason not listed. */
    mapped = WIFI_CONN_MGR_REASON_LINK_LOST;
    break;
  }

  map_set(out, link, mapped, (int32_t)reason);
}

void wifi_conn_mgr_esp_record_init(wifi_conn_mgr_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
}

void wifi_conn_mgr_esp_on_start(wifi_conn_mgr_esp_record_t *rec)
{
  rec->started = true;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
}

void wifi_conn_mgr_esp_on_stop(wifi_conn_mgr_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
}

void wifi_conn_mgr_esp_on_connected(wifi_conn_mgr_esp_record_t *rec)
{
  if (rec->started)
  {
    rec->associated = true;
  }
}

void wifi_conn_mgr_esp_on_disconnected(wifi_conn_mgr_esp_record_t *rec, uint32_t reason)
{
  if (rec->started)
  {
    rec->associated = false;
    if (reason != WIFI_CONN_MGR_ESP_REASON_ASSOC_LEAVE)
    {
      rec->failure_kept = true;
      rec->reason = reason;
    }
  }
}

void wifi_conn_mgr_esp_mark_off(wifi_conn_mgr_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
}

void wifi_conn_mgr_esp_clear_failure(wifi_conn_mgr_esp_record_t *rec)
{
  rec->failure_kept = false;
  rec->reason = 0U;
}

void wifi_conn_mgr_esp_link(const wifi_conn_mgr_esp_record_t *rec, bool has_address,
                            wifi_conn_mgr_link_status_t *out)
{
  if (!rec->started)
  {
    map_set(out, WIFI_CONN_MGR_LINK_OFF, WIFI_CONN_MGR_REASON_NONE, 0);
  }
  else if (rec->failure_kept)
  {
    wifi_conn_mgr_map_esp_reason(rec->reason, out);
  }
  else if (rec->associated)
  {
    map_set(out, has_address ? WIFI_CONN_MGR_LINK_UP : WIFI_CONN_MGR_LINK_NO_IP,
            WIFI_CONN_MGR_REASON_NONE, 0);
  }
  else
  {
    map_set(out, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  }
}

/*---------------------------------------------------------------------------------------
 * cyw43 (Pico SDK and arduino-pico ports)
 *-------------------------------------------------------------------------------------*/

void wifi_conn_mgr_cyw43_arm(wifi_conn_mgr_cyw43_join_t *join)
{
  join->armed = true;
}

void wifi_conn_mgr_cyw43_disarm(wifi_conn_mgr_cyw43_join_t *join)
{
  join->armed = false;
}

void wifi_conn_mgr_cyw43_link(wifi_conn_mgr_cyw43_join_t *join, int32_t code,
                              wifi_conn_mgr_link_status_t *out)
{
  switch (code)
  {
  case WIFI_CONN_MGR_CYW43_LINK_UP:
    join->armed = false;
    map_set(out, WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, code);
    break;
  case WIFI_CONN_MGR_CYW43_LINK_NOIP:
    map_set(out, WIFI_CONN_MGR_LINK_NO_IP, WIFI_CONN_MGR_REASON_NONE, code);
    break;
  case WIFI_CONN_MGR_CYW43_LINK_JOIN:
    map_set(out, WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, code);
    break;
  case WIFI_CONN_MGR_CYW43_LINK_BADAUTH:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, code);
    break;
  case WIFI_CONN_MGR_CYW43_LINK_NONET:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND, code);
    break;
  case WIFI_CONN_MGR_CYW43_LINK_FAIL:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_ASSOC_FAILED, code);
    break;
  default:
    /* DOWN, and codes outside -3..3. During the port's own join, the attempt ended
     * without leaving a code. */
    if (join->armed)
    {
      map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_CONNECT_FAILED, code);
    }
    else
    {
      map_set(out, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, code);
    }
    break;
  }
}

/*---------------------------------------------------------------------------------------
 * UNO R4 (WiFiS3; the bridge firmware's status)
 *-------------------------------------------------------------------------------------*/

void wifi_conn_mgr_wl_link(int32_t status, bool has_address, wifi_conn_mgr_link_status_t *out)
{
  switch (status)
  {
  case WIFI_CONN_MGR_WL_CONNECTED:
    /* The bridge firmware sets it on association, not on getting an address. */
    map_set(out, has_address ? WIFI_CONN_MGR_LINK_UP : WIFI_CONN_MGR_LINK_NO_IP,
            WIFI_CONN_MGR_REASON_NONE, status);
    break;
  case WIFI_CONN_MGR_WL_NO_SSID_AVAIL:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND, status);
    break;
  case WIFI_CONN_MGR_WL_CONNECT_FAILED:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_CONNECT_FAILED, status);
    break;
  case WIFI_CONN_MGR_WL_CONNECTION_LOST:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_LINK_LOST, status);
    break;
  case WIFI_CONN_MGR_WL_NO_MODULE:
    map_set(out, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_DRIVER_ERROR, status);
    break;
  default:
    /* 0 (idle, also after any disconnect and when the module doesn't answer), 6, a scan
     * result and the access-point states. */
    map_set(out, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, status);
    break;
  }
}
