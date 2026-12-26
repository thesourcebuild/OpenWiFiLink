/**
 * @file owlink_inet.c
 * @brief The internet probe in CONNECTED (owlink_inet.h): a DNS query or an HTTP GET every
 *        inet_period_ms; inet_failures in a row read down (or rejoin), the next pass up.
 *
 * The first probe goes at the first poll that reads UP after CONNECTED is entered, each next
 * one a period after the poll that read the previous one's result (or found it couldn't
 * start). The port's result is read before the timeout is applied, so a probe that finished
 * keeps its result. A probe's start is stamped after the port's call returns.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "owlink_inet.h"
#include "owlink_internal.h"

static bool inet_http(const owlink_t *m)
{
  return m->cfg.inet_kind == (uint8_t)OWLINK_INET_HTTP;
}

bool owlink_inet_on(const owlink_t *m)
{
  return m->cfg.inet_period_ms != 0U;
}

void owlink_inet_enter(owlink_t *m, uint64_t now)
{
  m->inet_probing = false;
  m->inet_due_ms = now;
  m->inet_fail_count = 0U;
  m->inet_wanted = (uint8_t)OWLINK_INTERNET_UNKNOWN;
}

void owlink_inet_leave(owlink_t *m)
{
  m->inet_probing = false;
  m->inet_fail_count = 0U;
  m->inet_wanted = (uint8_t)OWLINK_INTERNET_UNKNOWN;
}

uint8_t owlink_inet_read(owlink_t *m, uint64_t now)
{
  uint8_t result = OWLINK_INET_READ_NONE;

  if (owlink_inet_on(m) && m->inet_probing)
  {
    int32_t code = 0;
    owlink_probe_read_t probe = inet_http(m) ? m->port.http_read(m->port.ctx, &code)
                                             : m->port.dns_read(m->port.ctx, &code);
    bool timed_out = (probe == OWLINK_PROBE_RUNNING) && (now >= m->inet_probe_ms) &&
                     ((now - m->inet_probe_ms) >= m->cfg.inet_timeout_ms);

    if ((probe == OWLINK_PROBE_OK) || (probe == OWLINK_PROBE_FAILED) || timed_out)
    {
      /* A pass: the server's answer with the code that passes (DNS 0, HTTP inet_status). */
      bool pass = (probe == OWLINK_PROBE_OK) &&
                  (code == (inet_http(m) ? (int32_t)m->cfg.inet_status : 0));

      m->inet_probing = false;
      m->inet_due_ms = now + (uint64_t)m->cfg.inet_period_ms;
      m->inet_code_unsaved = timed_out ? -1 : code; /* no answer */
      m->has_inet_code_unsaved = true;
      if (pass)
      {
        m->inet_fail_count = 0U;
        m->inet_wanted = (uint8_t)OWLINK_INTERNET_OK;
        result = OWLINK_INET_READ_PASS;
      }
      else
      {
        m->inet_failures_unsaved++;
        if (m->inet_fail_count < UINT8_MAX)
        {
          m->inet_fail_count++;
        }
        if (m->inet_fail_count >= m->cfg.inet_failures)
        {
          if (m->cfg.inet_rejoin)
          {
            result = OWLINK_INET_READ_LIMIT;
          }
          else
          {
            m->inet_wanted = (uint8_t)OWLINK_INTERNET_DOWN; /* the probes go on */
          }
        }
      }
    }
  }

  return result;
}

void owlink_inet_start(owlink_t *m, uint64_t now)
{
  if (owlink_inet_on(m) && !m->inet_probing && (now >= m->inet_due_ms))
  {
    owlink_inet_probe_t probe;
    bool started;

    (void)memcpy(probe.dns_server, m->cfg.inet_dns_server, sizeof(probe.dns_server));
    probe.host = m->cfg.inet_host;
    probe.path = m->cfg.inet_path;
    probe.port = m->cfg.inet_port;
    probe.timeout_ms = m->cfg.inet_timeout_ms;
    started = inet_http(m) ? m->port.http_start(m->port.ctx, &probe)
                           : m->port.dns_start(m->port.ctx, &probe);
    if (started)
    {
      m->inet_probing = true;
      m->inet_probe_ms = owlink_clock_now(m, owlink_now(m));
      m->inet_probes_unsaved++;
    }
    else
    {
      /* No DNS server, no socket or PCB: tried again a period from now. */
      m->inet_due_ms = now + (uint64_t)m->cfg.inet_period_ms;
      m->inet_skipped_unsaved++;
    }
  }
}

bool owlink_inet_probing(const owlink_t *m)
{
  return m->inet_probing;
}

bool owlink_inet_due(const owlink_t *m, uint64_t *due)
{
  bool on = owlink_inet_on(m);

  if (on)
  {
    *due = m->inet_probing ? (m->inet_probe_ms + (uint64_t)m->cfg.inet_timeout_ms)
                           : m->inet_due_ms;
  }

  return on;
}

bool owlink_inet_notice(const owlink_t *m, owlink_event_id_t *id)
{
  /* inet_state is written only by the poller (under the lock), so it reads it without one. */
  bool due = (m->inet_wanted != (uint8_t)OWLINK_INTERNET_UNKNOWN) &&
             (m->inet_wanted != (uint8_t)m->inet_state);

  if (due)
  {
    *id = (m->inet_wanted == (uint8_t)OWLINK_INTERNET_OK) ? OWLINK_EVENT_INTERNET_UP
                                                          : OWLINK_EVENT_INTERNET_DOWN;
  }

  return due;
}
