/**
 * @file owlink_select.c
 * @brief The choice of the next network (owlink_select.h): rounds, prefer_last, and the
 *        OWLINK_SELECT_* policies over the port's scan results.
 *
 * A round tries each network at most once. With a scan that counted, STRONGEST joins the
 * networks it saw strongest first and SEEN in list order, then the unseen ones (a hidden
 * network never shows) in list order. Without one, the round goes in list order from
 * order_next, the network list order would try next.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>
#include "owlink_select.h"

/* The most scan results read for one choice; a port's buffer holds far fewer (16). */
#define OWLINK_SELECT_ENTRIES_MAX 64U

/* Network @p index of the list (owlink_init()'s single network when there is no list). */
static const owlink_network_t *select_network(const owlink_t *m, uint8_t index)
{
  return (m->networks != NULL) ? &m->networks[index] : &m->single;
}

static bool select_is_tried(const owlink_t *m, uint8_t index)
{
  return (m->tried[index / 8U] & (uint8_t)(1U << (index % 8U))) != 0U;
}

static uint8_t select_untried_count(const owlink_t *m)
{
  uint8_t count = 0U;
  uint8_t i;

  for (i = 0U; i < m->network_count; i++)
  {
    if (!select_is_tried(m, i))
    {
      count++;
    }
  }

  return count;
}

/* The network that last connected, when prefer_last is on and it is untried in this round. */
static bool select_last_applies(const owlink_t *m)
{
  return m->cfg.prefer_last && m->has_last && (m->last_connected < m->network_count) &&
         !select_is_tried(m, m->last_connected);
}

static bool select_scan_policy(const owlink_t *m)
{
  return (m->cfg.select == (uint8_t)OWLINK_SELECT_STRONGEST) ||
         (m->cfg.select == (uint8_t)OWLINK_SELECT_SEEN);
}

/* The first untried network at or after @p start, wrapping (one exists: see prepare()). */
static uint8_t select_first_untried(const owlink_t *m, uint8_t start)
{
  uint8_t index = start % m->network_count;
  uint8_t n = 0U;

  while ((n < m->network_count) && select_is_tried(m, index))
  {
    index = (uint8_t)(((uint32_t)index + 1U) % (uint32_t)m->network_count);
    n++;
  }

  return index;
}

/* Whether scan result @p entry is network @p index (the same SSID). */
static bool select_entry_is(const owlink_t *m, const owlink_scan_entry_t *entry, uint8_t index)
{
  return strcmp(entry->ssid, select_network(m, index)->ssid) == 0;
}

/* STRONGEST (@p by_signal) or SEEN, over the scan's results, each read once: among the untried
 * networks seen, the strongest (ties: the earlier in the list) or the earliest in the list;
 * none seen: the first untried in list order. */
static uint8_t select_from_scan(const owlink_t *m, bool by_signal)
{
  owlink_scan_entry_t entry;
  bool found = false;
  uint8_t best = 0U;
  int16_t best_rssi = 0;
  uint16_t i = 0U;
  uint8_t n;
  bool better;

  while ((i < OWLINK_SELECT_ENTRIES_MAX) && m->port.scan_entry(m->port.ctx, i, &entry))
  {
    for (n = 0U; n < m->network_count; n++)
    {
      if (!select_is_tried(m, n) && select_entry_is(m, &entry, n))
      {
        if (!found)
        {
          better = true;
        }
        else if (by_signal)
        {
          better = (entry.rssi_dbm > best_rssi) || ((entry.rssi_dbm == best_rssi) && (n < best));
        }
        else
        {
          better = n < best;
        }
        if (better)
        {
          found = true;
          best = n;
          best_rssi = entry.rssi_dbm;
        }
      }
    }
    i++;
  }

  return found ? best : select_first_untried(m, 0U);
}

bool owlink_select_rounds(const owlink_t *m)
{
  return (m->cfg.select != (uint8_t)OWLINK_SELECT_ORDER) || m->cfg.prefer_last;
}

void owlink_select_new_round(owlink_t *m)
{
  (void)memset(m->tried, 0, sizeof(m->tried));
  m->round_scan = OWLINK_ROUND_SCAN_NONE;
  m->plain_retry = false;
}

void owlink_select_mark(owlink_t *m, uint8_t index)
{
  m->tried[index / 8U] |= (uint8_t)(1U << (index % 8U));
}

void owlink_select_prepare(owlink_t *m)
{
  if (owlink_select_rounds(m) && !m->plain_retry && (select_untried_count(m) == 0U))
  {
    owlink_select_new_round(m);
  }
}

bool owlink_select_wants_scan(const owlink_t *m)
{
  return owlink_select_rounds(m) && !m->plain_retry && select_scan_policy(m) &&
         (m->port.scan_start != NULL) && (m->round_scan == OWLINK_ROUND_SCAN_NONE) &&
         !select_last_applies(m) && (select_untried_count(m) >= 2U);
}

uint8_t owlink_select_next(const owlink_t *m)
{
  uint8_t index;

  if (!owlink_select_rounds(m) || m->plain_retry)
  {
    index = m->network_index;
  }
  else if (select_last_applies(m))
  {
    index = m->last_connected;
  }
  else if (select_scan_policy(m) && (m->round_scan == OWLINK_ROUND_SCAN_DONE))
  {
    index = select_from_scan(m, m->cfg.select == (uint8_t)OWLINK_SELECT_STRONGEST);
  }
  else
  {
    index = select_first_untried(m, m->order_next);
  }

  return index;
}
