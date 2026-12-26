/**
 * @file owlink_health.c
 * @brief The health probes in CONNECTED (owlink_health.h): one ICMP echo through the port
 *        every health_period_ms, and a NO_TRAFFIC rejoin after health_failures in a row.
 *
 * The first probe goes a period after CONNECTED is entered, each next one a period after the
 * poll that read the previous one's result (or found it couldn't be sent). The port's result
 * is read before the timeout is applied, so a probe that finished keeps its result. A probe's
 * start is stamped after the port's call returns.
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_health.h"

static bool health_on(const owlink_t *m)
{
  return (m->cfg.health_period_ms != 0U) && (m->port.probe_start != NULL);
}

/* The manager's clock now, from a fresh now_ms() reading: the poller owns clock_ms and tick_ms
 * (as owlink.c's owlink_clock_now()). */
static uint64_t health_clock(const owlink_t *m)
{
  uint32_t tick = m->port.now_ms(m->port.ctx);

  return m->clock_ms + (uint64_t)(uint32_t)(tick - m->tick_ms);
}

void owlink_health_enter(owlink_t *m, uint64_t now)
{
  m->probing = false;
  m->health_since_ms = now;
  m->probe_fail_count = 0U;
}

void owlink_health_leave(owlink_t *m)
{
  m->probing = false;
  m->probe_fail_count = 0U;
}

uint8_t owlink_health_read(owlink_t *m, uint64_t now)
{
  uint8_t result = OWLINK_HEALTH_NONE;

  if (health_on(m) && m->probing)
  {
    owlink_probe_read_t probe = m->port.probe_read(m->port.ctx);
    bool timed_out = (probe == OWLINK_PROBE_RUNNING) && (now >= m->probe_ms) &&
                     ((now - m->probe_ms) >= m->cfg.health_timeout_ms);

    if (probe == OWLINK_PROBE_OK)
    {
      m->probing = false;
      m->health_since_ms = now;
      m->probe_fail_count = 0U;
      result = OWLINK_HEALTH_OK;
    }
    else if ((probe == OWLINK_PROBE_FAILED) || timed_out)
    {
      m->probing = false;
      m->health_since_ms = now;
      m->probe_failures_unsaved++;
      if (m->probe_fail_count < UINT8_MAX)
      {
        m->probe_fail_count++;
      }
      if (m->probe_fail_count >= m->cfg.health_failures)
      {
        result = OWLINK_HEALTH_LIMIT;
      }
    }
    else
    {
      /* Still running. */
    }
  }

  return result;
}

void owlink_health_start(owlink_t *m, uint64_t now)
{
  if (health_on(m) && !m->probing && (now >= m->health_since_ms) &&
      ((now - m->health_since_ms) >= m->cfg.health_period_ms))
  {
    if (m->port.probe_start(m->port.ctx, m->cfg.health_target, m->cfg.health_timeout_ms))
    {
      m->probing = true;
      m->probe_ms = health_clock(m);
      m->probes_unsaved++;
    }
    else
    {
      /* No gateway or no buffer: tried again a period from now. */
      m->health_since_ms = now;
      m->probes_skipped_unsaved++;
    }
  }
}

bool owlink_health_due(const owlink_t *m, uint64_t *due)
{
  bool on = health_on(m);

  if (on)
  {
    *due = m->probing ? (m->probe_ms + m->cfg.health_timeout_ms)
                      : (m->health_since_ms + m->cfg.health_period_ms);
  }

  return on;
}
