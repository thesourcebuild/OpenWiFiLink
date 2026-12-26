/**
 * @file owlink_status.c
 * @brief The manager's status as text lines (see owlink_status.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "owlink_status.h"

/* Room for the longest line and its terminator: the last failure with a 16-character reason,
 * a code of -2147483648, a 32-byte SSID and an age of 4294967295 s is 103 characters. */
#define STATUS_LINE_SIZE 128U
/* Room for the longest history line: FAILED with a 32-byte SSID, RECOVERY_TIMEOUT, code
 * -2147483648 and the longest retry is 130 characters (137 with a 64-bit unsigned long). */
#define HISTORY_LINE_SIZE 160U

const char *owlink_reason_hint(owlink_reason_t reason)
{
  const char *hint = NULL;

  switch (reason)
  {
  case OWLINK_REASON_AUTH_FAILED:
    hint = "check the password (a weak signal can cause this too)";
    break;
  case OWLINK_REASON_AP_NOT_FOUND:
    hint = "check that the access point is on and in range";
    break;
  case OWLINK_REASON_CONNECT_FAILED:
    hint = "check the password and the access point";
    break;
  case OWLINK_REASON_JOIN_TIMEOUT:
    hint = "check the password, the access point and the signal";
    break;
  case OWLINK_REASON_NO_TRAFFIC:
    hint = "check the router, or the address the application checks";
    break;
  default:
    /* Nothing the user can check. */
    break;
  }

  return hint;
}

/* The Internet line's state into @p out (@p size bytes): unknown, or OK / down with the
 * latest result's kind and code (-1 to -3 by name). */
static void owlink_inet_state_text(const owlink_t *m, const owlink_status_t *st, char *out,
                                   size_t size)
{
  const char *kind = (m->cfg.inet_kind == (uint8_t)OWLINK_INET_HTTP) ? "HTTP" : "DNS";
  const char *word = (st->inet_state == OWLINK_INTERNET_OK) ? "OK" : "down";

  if (st->inet_state == OWLINK_INTERNET_UNKNOWN)
  {
    (void)snprintf(out, size, "unknown");
  }
  else if (st->inet_code == -1)
  {
    (void)snprintf(out, size, "%s (%s no answer)", word, kind);
  }
  else if (st->inet_code == -2)
  {
    (void)snprintf(out, size, "%s (%s no address)", word, kind);
  }
  else if (st->inet_code == -3)
  {
    (void)snprintf(out, size, "%s (%s bad response)", word, kind);
  }
  else
  {
    (void)snprintf(out, size, "%s (%s %ld)", word, kind, (long)st->inet_code);
  }
}

/* Every line of a status that was read (@p st), with the port's connection details. */
static void owlink_emit_status(const owlink_t *m, const owlink_status_t *st, owlink_line_fn emit,
                               void *ctx)
{
  owlink_info_t info;
  const char *hint;
  char line[STATUS_LINE_SIZE];

  /* The info stays zeroed if it can't be read. */
  (void)owlink_get_info(m, &info);

  (void)snprintf(line, sizeof(line), "State       : %s for %lu s",
                 owlink_state_name(st->state),
                 (unsigned long)(st->time_in_state_ms / 1000U));
  emit(ctx, line);
  if (st->network_count > 1U)
  {
    /* The network in use or tried next, and its place in the list (from 1). */
    (void)snprintf(line, sizeof(line), "SSID        : %s (%u of %u)", st->ssid,
                   (unsigned int)st->network + 1U, (unsigned int)st->network_count);
  }
  else
  {
    (void)snprintf(line, sizeof(line), "SSID        : %s", st->ssid);
  }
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
  if (info.has_bssid)
  {
    (void)snprintf(line, sizeof(line), "BSSID       : %02x:%02x:%02x:%02x:%02x:%02x",
                   (unsigned int)info.bssid[0], (unsigned int)info.bssid[1],
                   (unsigned int)info.bssid[2], (unsigned int)info.bssid[3],
                   (unsigned int)info.bssid[4], (unsigned int)info.bssid[5]);
    emit(ctx, line);
  }

  if (st->has_failure)
  {
    if ((st->network_count > 1U) && (st->failure_ssid[0] != '\0'))
    {
      /* With several networks, the one that failed: not always the one tried next. */
      (void)snprintf(line, sizeof(line), "Last failure: %s (code %ld) on %s, %lu s ago",
                     owlink_reason_name(st->last_reason), (long)st->last_raw, st->failure_ssid,
                     (unsigned long)(st->failure_age_ms / 1000U));
    }
    else
    {
      (void)snprintf(line, sizeof(line), "Last failure: %s (code %ld), %lu s ago",
                     owlink_reason_name(st->last_reason), (long)st->last_raw,
                     (unsigned long)(st->failure_age_ms / 1000U));
    }
    emit(ctx, line);
    hint = owlink_reason_hint(st->last_reason);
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
                 (unsigned long)st->counters.join_attempts,
                 (unsigned long)st->counters.join_successes,
                 (unsigned long)st->counters.failures);
  emit(ctx, line);
  (void)snprintf(line, sizeof(line), "Disconnects : %lu",
                 (unsigned long)st->counters.disconnects);
  emit(ctx, line);
  (void)snprintf(line, sizeof(line), "Restarts    : %lu radio restarts",
                 (unsigned long)st->counters.radio_restarts);
  emit(ctx, line);
  if (st->health_on)
  {
    (void)snprintf(line, sizeof(line), "Health      : %lu probes, %lu failed, %lu skipped",
                   (unsigned long)st->counters.probes,
                   (unsigned long)st->counters.probe_failures,
                   (unsigned long)st->counters.probes_skipped);
    emit(ctx, line);
  }
  if (st->cooldown_on)
  {
    (void)snprintf(line, sizeof(line), "Cooldown    : %u cooling, %lu cooldowns",
                   (unsigned int)st->networks_cooling, (unsigned long)st->counters.cooldowns);
    emit(ctx, line);
  }
  if (st->roam_on)
  {
    (void)snprintf(line, sizeof(line), "Roaming     : %lu roams, %lu scans",
                   (unsigned long)st->counters.roams, (unsigned long)st->counters.roam_scans);
    emit(ctx, line);
  }
  if (st->inet_on)
  {
    char what[40];

    owlink_inet_state_text(m, st, what, sizeof(what));
    (void)snprintf(line, sizeof(line), "Internet    : %s, %lu probes, %lu failed, %lu skipped",
                   what, (unsigned long)st->counters.inet_probes,
                   (unsigned long)st->counters.inet_failures,
                   (unsigned long)st->counters.inet_skipped);
    emit(ctx, line);
  }
  if (st->counters.lock_failures > 0U)
  {
    (void)snprintf(line, sizeof(line), "Lock        : %lu failures",
                   (unsigned long)st->counters.lock_failures);
    emit(ctx, line);
  }
  if (st->state == OWLINK_STATE_BACKOFF)
  {
    (void)snprintf(line, sizeof(line), "Next retry  : in %lu.%lu s",
                   (unsigned long)(st->next_retry_ms / 1000U),
                   (unsigned long)((st->next_retry_ms % 1000U) / 100U));
    emit(ctx, line);
  }
}

owlink_result_t owlink_status_lines(const owlink_t *m, owlink_line_fn emit,
                                    void *ctx)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  owlink_status_t st;
  char line[STATUS_LINE_SIZE];

  if ((m != NULL) && (emit != NULL))
  {
    result = owlink_get_status(m, &st);
    if (result == OWLINK_ERR_NOT_INIT)
    {
      (void)snprintf(line, sizeof(line), "Status      : not initialised");
      emit(ctx, line);
    }
    else if (result == OWLINK_ERR_LOCK)
    {
      /* Not read: the manager's lock failed. */
      (void)snprintf(line, sizeof(line), "Status      : unavailable (lock)");
      emit(ctx, line);
    }
    else if ((result == OWLINK_OK) || (result == OWLINK_ERR_UNLOCK))
    {
      /* Read (OWLINK_ERR_UNLOCK too: the status was filled). */
      owlink_emit_status(m, &st, emit, ctx);
    }
    else
    {
      /* No other code comes (m and the status aren't NULL): nothing to show. */
    }
  }

  return result;
}

/* An entry's line: its number and age, the event and its network, then what applies to it. */
static void owlink_format_entry(char *line, size_t size, const owlink_history_entry_t *e)
{
  size_t len;

  (void)snprintf(line, size, "#%lu %lu.%lu s ago: %s %s", (unsigned long)e->number,
                 (unsigned long)(e->age_ms / 1000U), (unsigned long)((e->age_ms % 1000U) / 100U),
                 owlink_event_name(e->id), e->ssid);
  if (e->has_bssid)
  {
    len = strlen(line);
    (void)snprintf(&line[len], size - len, " (%02x:%02x:%02x:%02x:%02x:%02x)",
                   (unsigned int)e->bssid[0], (unsigned int)e->bssid[1],
                   (unsigned int)e->bssid[2], (unsigned int)e->bssid[3],
                   (unsigned int)e->bssid[4], (unsigned int)e->bssid[5]);
  }
  if (e->reason != OWLINK_REASON_NONE)
  {
    len = strlen(line);
    if ((e->id == OWLINK_EVENT_FAILED) || (e->id == OWLINK_EVENT_DISCONNECTED))
    {
      (void)snprintf(&line[len], size - len, ", %s (code %ld)", owlink_reason_name(e->reason),
                     (long)e->raw);
    }
    else
    {
      (void)snprintf(&line[len], size - len, ", %s", owlink_reason_name(e->reason));
    }
  }
  if (e->id == OWLINK_EVENT_CONNECTED)
  {
    len = strlen(line);
    (void)snprintf(&line[len], size - len, ", connection %lu", (unsigned long)e->connection);
  }
  if ((e->id == OWLINK_EVENT_INTERNET_UP) || (e->id == OWLINK_EVENT_INTERNET_DOWN))
  {
    len = strlen(line);
    (void)snprintf(&line[len], size - len, ", code %ld", (long)e->raw);
  }
  if (e->id == OWLINK_EVENT_FAILED)
  {
    len = strlen(line);
    (void)snprintf(&line[len], size - len, ", retry in %lu.%lu s",
                   (unsigned long)(e->retry_ms / 1000U),
                   (unsigned long)((e->retry_ms % 1000U) / 100U));
  }
}

/* The entries up to the newest at the header (@p st), oldest first, one take each, formatted in
 * @p line (HISTORY_LINE_SIZE bytes): newer ones wait for the next call, and one overwritten
 * meanwhile is skipped. A failed take ends them (OWLINK_ERR_LOCK); a failed give, the header's
 * (@p gave_failed) included, gives OWLINK_ERR_UNLOCK. */
static owlink_result_t owlink_emit_history(const owlink_t *m, const owlink_status_t *st,
                                           owlink_line_fn emit, void *ctx, bool gave_failed,
                                           char *line)
{
  owlink_history_entry_t entry;
  uint32_t first = st->counters.events - (uint32_t)st->history_count; /* before the oldest */
  uint32_t after = first;
  bool give_failed = gave_failed;
  bool take_failed = false;
  bool more = true;

  while (more)
  {
    owlink_result_t read = owlink_get_history(m, after, &entry);
    /* Every entry has a 1-32 byte SSID: one not found is zeroed, a failed give's too. */
    bool found = ((read == OWLINK_OK) || (read == OWLINK_ERR_UNLOCK)) && (entry.ssid[0] != '\0');

    if (read == OWLINK_ERR_UNLOCK)
    {
      give_failed = true;
    }
    if (!found)
    {
      if (read == OWLINK_ERR_LOCK)
      {
        (void)snprintf(line, HISTORY_LINE_SIZE, "History     : unavailable (lock)");
        emit(ctx, line);
        take_failed = true;
      }
      more = false; /* the end, or the history set again */
    }
    else if ((uint32_t)(entry.number - first - 1U) >= (uint32_t)st->history_count)
    {
      more = false; /* past the header's newest */
    }
    else
    {
      owlink_format_entry(line, HISTORY_LINE_SIZE, &entry);
      emit(ctx, line);
      after = entry.number;
    }
  }

  return take_failed ? OWLINK_ERR_LOCK : (give_failed ? OWLINK_ERR_UNLOCK : OWLINK_OK);
}

owlink_result_t owlink_history_lines(const owlink_t *m, owlink_line_fn emit, void *ctx)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  owlink_status_t st;

  if ((m != NULL) && (emit != NULL))
  {
    char line[HISTORY_LINE_SIZE];

    result = owlink_get_status(m, &st);
    if (result == OWLINK_ERR_NOT_INIT)
    {
      (void)snprintf(line, sizeof(line), "History     : not initialised");
      emit(ctx, line);
    }
    else if (result == OWLINK_ERR_LOCK)
    {
      (void)snprintf(line, sizeof(line), "History     : unavailable (lock)");
      emit(ctx, line);
    }
    else if ((result == OWLINK_OK) || (result == OWLINK_ERR_UNLOCK))
    {
      if (st.history_capacity == 0U)
      {
        (void)snprintf(line, sizeof(line), "History     : off");
        emit(ctx, line);
      }
      else
      {
        (void)snprintf(line, sizeof(line), "History     : %u of %lu events",
                       (unsigned int)st.history_count, (unsigned long)st.counters.events);
        emit(ctx, line);
        result = owlink_emit_history(m, &st, emit, ctx, result == OWLINK_ERR_UNLOCK, line);
      }
    }
    else
    {
      /* No other code comes (m and the status aren't NULL): nothing to show. */
    }
  }

  return result;
}
