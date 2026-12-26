/**
 * @file owlink_roam.c
 * @brief Roaming in CONNECTED (owlink_roam.h): a roam scan when the RSSI reads weak twice in a
 *        row or the period comes, and a move when an access point reads roam_margin_db stronger.
 *
 * A scan asked for starts once roam_scan_min_ms has passed since the latest roam scan, no
 * health or internet probe is in flight and a refused start's retry time has come. The port is asked before
 * the scan's timeout is applied (owlink_scan_poll()); a scan's start is stamped after the port's
 * call returns, as a health probe's.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "owlink_internal.h"
#include "owlink_roam.h"
#include "owlink_scan.h"
#include "owlink_select.h"

/* Weak RSSI reads in a row that ask for a roam scan. */
#define ROAM_WEAK_READS 2U

bool owlink_roam_on(const owlink_t *m)
{
  return (m->cfg.roam_rssi_dbm != 0) || (m->cfg.roam_scan_ms != 0U);
}

/* Milliseconds from @p then to @p now; 0 when @p now is not later. */
static uint64_t roam_since(uint64_t now, uint64_t then)
{
  return (now > then) ? (now - then) : 0U;
}

/* @p at into the earliest of the deadlines found so far. */
static void roam_earliest(bool *found, uint64_t *next, uint64_t at)
{
  if (!*found || (at < *next))
  {
    *next = at;
  }
  *found = true;
}

void owlink_roam_enter(owlink_t *m, uint64_t now)
{
  m->roam_scanning = false;
  m->roam_asked = false;
  m->roam_weak = 0U;
  m->has_roam_retry = false;
  m->roam_check_due_ms = now + (uint64_t)m->cfg.roam_check_ms;
  m->roam_periodic_due_ms = now + (uint64_t)m->cfg.roam_scan_ms;
}

void owlink_roam_leave(owlink_t *m)
{
  m->roam_scanning = false;
  m->roam_asked = false;
  m->roam_weak = 0U;
  m->has_roam_retry = false;
}

bool owlink_roam_scanning(const owlink_t *m)
{
  return m->roam_scanning;
}

/* The weak-signal trigger, when its read is due: an RSSI below roam_rssi_dbm adds a weak read
 * (two in a row ask for a scan); any other reading, none included, counts from 0 again. */
static void roam_check_signal(owlink_t *m, uint64_t now)
{
  if ((m->cfg.roam_rssi_dbm != 0) && (now >= m->roam_check_due_ms))
  {
    owlink_info_t info;

    (void)memset(&info, 0, sizeof(info));
    m->port.info(m->port.ctx, &info);
    if (info.has_rssi && (info.rssi_dbm < m->cfg.roam_rssi_dbm))
    {
      if (m->roam_weak < UINT8_MAX)
      {
        m->roam_weak++;
      }
    }
    else
    {
      m->roam_weak = 0U;
    }
    if (m->roam_weak >= ROAM_WEAK_READS)
    {
      m->roam_asked = true;
    }
    m->roam_check_due_ms = now + (uint64_t)m->cfg.roam_check_ms;
  }
}

/* The periodic trigger: a scan asked for when its due has come, the next a period on. */
static void roam_check_period(owlink_t *m, uint64_t now)
{
  if ((m->cfg.roam_scan_ms != 0U) && (now >= m->roam_periodic_due_ms))
  {
    m->roam_asked = true;
    m->roam_periodic_due_ms = now + (uint64_t)m->cfg.roam_scan_ms;
  }
}

/* A scan asked for may start: roam_scan_min_ms since the latest roam scan (or none yet), no
 * probe in flight (a scan can delay its reply), and a refused start's retry time come. */
static bool roam_may_start(const owlink_t *m, uint64_t now)
{
  bool min_passed = !m->has_roam_scan || (roam_since(now, m->roam_last_scan_ms) >=
                                          (uint64_t)m->cfg.roam_scan_min_ms);
  bool retry_come = !m->has_roam_retry || (now >= m->roam_retry_ms);

  return min_passed && retry_come && !m->probing && !m->inet_probing;
}

/* Start the roam scan; the next periodic one a period after it. A refused start is retried a
 * check later (the poll period with only the periodic trigger on), still asked for. */
static void roam_start(owlink_t *m, uint64_t now)
{
  if (owlink_scan_start(m))
  {
    uint64_t started = owlink_clock_now(m, owlink_now(m));

    m->roam_scanning = true;
    m->roam_asked = false;
    m->roam_weak = 0U;
    m->has_roam_retry = false;
    m->roam_scan_start_ms = started;
    m->has_roam_scan = true;
    m->roam_last_scan_ms = started;
    m->roam_periodic_due_ms = started + (uint64_t)m->cfg.roam_scan_ms;
    m->roam_scans_unsaved++;
  }
  else
  {
    m->has_roam_retry = true;
    m->roam_retry_ms = now + (uint64_t)((m->cfg.roam_rssi_dbm != 0) ? m->cfg.roam_check_ms
                                                                     : m->cfg.poll_period_ms);
  }
}

/* The decision after a scan that reported DONE: the current RSSI and BSSID (without either no
 * move, as the current access point couldn't be excluded), then owlink_select_roam()'s strongest
 * candidate. Each decision counts down the avoided BSSID's scans. */
static bool roam_decide(owlink_t *m, uint64_t now)
{
  owlink_info_t info;
  bool move = false;

  (void)memset(&info, 0, sizeof(info));
  m->port.info(m->port.ctx, &info);
  if (info.has_rssi && info.has_bssid)
  {
    move = owlink_select_roam(m, info.rssi_dbm, info.bssid, now);
  }
  if (m->roam_avoid_scans > 0U)
  {
    m->roam_avoid_scans--;
  }

  return move;
}

bool owlink_roam_step(owlink_t *m, uint64_t now)
{
  bool move = false;

  if (!owlink_roam_on(m))
  {
    /* Roaming off. */
  }
  else if (m->roam_scanning)
  {
    owlink_scan_poll_t scan =
        owlink_scan_poll(m, roam_since(now, m->roam_scan_start_ms), m->cfg.scan_timeout_ms);

    if (scan == OWLINK_SCAN_DONE)
    {
      m->roam_scanning = false;
      move = roam_decide(m, now);
    }
    else if (scan == OWLINK_SCAN_FAILED)
    {
      m->roam_scanning = false; /* failed, or timed out: no move */
    }
    else
    {
      /* Still scanning. */
    }
  }
  else
  {
    roam_check_signal(m, now);
    roam_check_period(m, now);
    if (m->roam_asked && roam_may_start(m, now))
    {
      roam_start(m, now);
    }
  }

  return move;
}

bool owlink_roam_due(const owlink_t *m, uint64_t *due)
{
  bool found = false;
  uint64_t next = 0U;

  if (!owlink_roam_on(m))
  {
    /* Roaming off. */
  }
  else if (m->roam_scanning)
  {
    roam_earliest(&found, &next, m->roam_scan_start_ms + (uint64_t)m->cfg.scan_timeout_ms);
  }
  else
  {
    if (m->cfg.roam_rssi_dbm != 0)
    {
      roam_earliest(&found, &next, m->roam_check_due_ms);
    }
    if (m->cfg.roam_scan_ms != 0U)
    {
      roam_earliest(&found, &next, m->roam_periodic_due_ms);
    }
    if (m->roam_asked)
    {
      /* A scan asked for starts at the latest of its holds; with none it starts at the
       * step's next poll. */
      bool held = false;
      uint64_t start = 0U;

      if (m->has_roam_scan)
      {
        held = true;
        start = m->roam_last_scan_ms + (uint64_t)m->cfg.roam_scan_min_ms;
      }
      if (m->has_roam_retry && (!held || (m->roam_retry_ms > start)))
      {
        held = true;
        start = m->roam_retry_ms;
      }
      if (m->probing && (!held || ((m->probe_ms + (uint64_t)m->cfg.health_timeout_ms) > start)))
      {
        held = true;
        start = m->probe_ms + (uint64_t)m->cfg.health_timeout_ms;
      }
      if (m->inet_probing &&
          (!held || ((m->inet_probe_ms + (uint64_t)m->cfg.inet_timeout_ms) > start)))
      {
        held = true;
        start = m->inet_probe_ms + (uint64_t)m->cfg.inet_timeout_ms;
      }
      if (held)
      {
        roam_earliest(&found, &next, start);
      }
    }
  }
  if (found)
  {
    *due = next;
  }

  return found;
}
