/**
 * @file wifi_conn_mgr_status.c
 * @brief The manager's status as text lines (see wifi_conn_mgr_status.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <stdio.h>
#include "wifi_conn_mgr_status.h"

/* Room for the longest line, the counters at their maximum (about 80 characters), and its
 * terminator. */
#define STATUS_LINE_SIZE 96U

const char *wifi_conn_mgr_reason_hint(wifi_conn_mgr_reason_t reason)
{
  const char *hint = NULL;

  switch (reason)
  {
  case WIFI_CONN_MGR_REASON_AUTH_FAILED:
    hint = "check the password (a weak signal can cause this too)";
    break;
  case WIFI_CONN_MGR_REASON_AP_NOT_FOUND:
    hint = "check that the access point is on and in range";
    break;
  case WIFI_CONN_MGR_REASON_CONNECT_FAILED:
    hint = "check the password and the access point";
    break;
  case WIFI_CONN_MGR_REASON_JOIN_TIMEOUT:
    hint = "check the password, the access point and the signal";
    break;
  default:
    /* Nothing the user can check. */
    break;
  }

  return hint;
}

void wifi_conn_mgr_status_lines(const wifi_conn_mgr_t *m, wifi_conn_mgr_line_fn emit,
                                void *ctx)
{
  wifi_conn_mgr_status_t st;
  wifi_conn_mgr_info_t info;
  const char *hint;
  char line[STATUS_LINE_SIZE];

  if ((m != NULL) && (emit != NULL))
  {
    wifi_conn_mgr_get_status(m, &st);
    wifi_conn_mgr_get_info(m, &info);

    (void)snprintf(line, sizeof(line), "State       : %s for %lu s",
                   wifi_conn_mgr_state_name(st.state),
                   (unsigned long)(st.time_in_state_ms / 1000U));
    emit(ctx, line);
    (void)snprintf(line, sizeof(line), "SSID        : %s", (st.ssid != NULL) ? st.ssid : "");
    emit(ctx, line);
    if (info.has_ip)
    {
      (void)snprintf(line, sizeof(line), "IP          : %u.%u.%u.%u", (unsigned int)info.ip[0],
                     (unsigned int)info.ip[1], (unsigned int)info.ip[2],
                     (unsigned int)info.ip[3]);
    }
    else
    {
      (void)snprintf(line, sizeof(line), "IP          : none");
    }
    emit(ctx, line);
    if (info.has_rssi)
    {
      (void)snprintf(line, sizeof(line), "RSSI        : %d dBm", (int)info.rssi_dbm);
      emit(ctx, line);
    }
    if (info.has_channel)
    {
      (void)snprintf(line, sizeof(line), "Channel     : %u", (unsigned int)info.channel);
      emit(ctx, line);
    }

    if (st.has_failure)
    {
      (void)snprintf(line, sizeof(line), "Last failure: %s (code %ld), %lu s ago",
                     wifi_conn_mgr_reason_name(st.last_reason), (long)st.last_raw,
                     (unsigned long)(st.failure_age_ms / 1000U));
      emit(ctx, line);
      hint = wifi_conn_mgr_reason_hint(st.last_reason);
      if (hint != NULL)
      {
        (void)snprintf(line, sizeof(line), "Hint        : %s", hint);
        emit(ctx, line);
      }
    }
    else
    {
      (void)snprintf(line, sizeof(line), "Last failure: none");
      emit(ctx, line);
    }

    (void)snprintf(line, sizeof(line), "Joins       : %lu attempts, %lu connected, %lu failures",
                   (unsigned long)st.counters.join_attempts,
                   (unsigned long)st.counters.join_successes,
                   (unsigned long)st.counters.failures);
    emit(ctx, line);
    (void)snprintf(line, sizeof(line), "Disconnects : %lu",
                   (unsigned long)st.counters.disconnects);
    emit(ctx, line);
    (void)snprintf(line, sizeof(line), "Restarts    : %lu radio restarts",
                   (unsigned long)st.counters.radio_restarts);
    emit(ctx, line);
    if (st.state == WIFI_CONN_MGR_STATE_BACKOFF)
    {
      (void)snprintf(line, sizeof(line), "Next retry  : in %lu.%lu s",
                     (unsigned long)(st.next_retry_ms / 1000U),
                     (unsigned long)((st.next_retry_ms % 1000U) / 100U));
      emit(ctx, line);
    }
  }
}
