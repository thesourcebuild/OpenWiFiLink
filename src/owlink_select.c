/**
 * @file owlink_select.c
 * @brief The choice of the next network (owlink_select.h): rounds, prefer_last, and the
 *        OWLINK_SELECT_* policies over the port's scan results.
 *
 * A round tries each network at most once, among those available (untried, not cooling).
 * With a scan that counted, STRONGEST joins the networks it saw strongest first and SEEN in
 * list order, then the unseen ones in list order; without one, list order from order_next.
 * Every network cooling: the untried one whose cooldown ends soonest. A network is seen through
 * its eligible entries only, which also give the join's target.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>
#include "owlink_select.h"

/* The most scan results read for one choice; a port's buffer holds far fewer (16). */
#define OWLINK_SELECT_ENTRIES_MAX 64U
/* A bitset of the networks (one bit each). */
#define OWLINK_SELECT_BITS ((OWLINK_NETWORKS_MAX + 7U) / 8U)
/* owlink_cooldown_slot_t.network of a free slot: no list index reaches it. */
#define OWLINK_SELECT_SLOT_FREE 0xFFU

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

static bool select_bit(const uint8_t *bits, uint8_t index)
{
  return (bits[index / 8U] & (uint8_t)(1U << (index % 8U))) != 0U;
}

/* The networks in a cooldown at @p now, as a bitset in @p bits (none with cooldowns off). */
static void select_cooling_now(const owlink_t *m, uint64_t now, uint8_t *bits)
{
  (void)memset(bits, 0, OWLINK_SELECT_BITS);
  if (m->cfg.cooldown_ms != 0U)
  {
    uint8_t s;

    for (s = 0U; s < OWLINK_COOLDOWN_SLOTS; s++)
    {
      const owlink_cooldown_slot_t *slot = &m->cooldown[s];

      if ((slot->network < m->network_count) && slot->cooling && (slot->until_ms > now))
      {
        bits[slot->network / 8U] |= (uint8_t)(1U << (slot->network % 8U));
      }
    }
  }
}

/* Untried in this round and not in the cooldowns @p cooling. */
static bool select_is_available(const owlink_t *m, const uint8_t *cooling, uint8_t index)
{
  return !select_is_tried(m, index) && !select_bit(cooling, index);
}

static uint8_t select_available_count(const owlink_t *m, const uint8_t *cooling)
{
  uint8_t count = 0U;
  uint8_t i;

  for (i = 0U; i < m->network_count; i++)
  {
    if (select_is_available(m, cooling, i))
    {
      count++;
    }
  }

  return count;
}

/* The network that last connected, when prefer_last is on and it is available in this round. */
static bool select_last_applies(const owlink_t *m, const uint8_t *cooling)
{
  return m->cfg.prefer_last && m->has_last && (m->last_connected < m->network_count) &&
         select_is_available(m, cooling, m->last_connected);
}

static bool select_scan_policy(const owlink_t *m)
{
  return (m->cfg.select == (uint8_t)OWLINK_SELECT_STRONGEST) ||
         (m->cfg.select == (uint8_t)OWLINK_SELECT_SEEN);
}

/* The first available network at or after @p start, wrapping (one exists: see prepare()). */
static uint8_t select_first_available(const owlink_t *m, const uint8_t *cooling, uint8_t start)
{
  uint8_t index = start % m->network_count;
  uint8_t n = 0U;

  while ((n < m->network_count) && !select_is_available(m, cooling, index))
  {
    index = (uint8_t)(((uint32_t)index + 1U) % (uint32_t)m->network_count);
    n++;
  }

  return index;
}

/* Every untried network cooling: the one whose cooldown ends soonest (ties: the earlier in the
 * list); none untried: order_next. */
static uint8_t select_soonest_cooling(const owlink_t *m)
{
  uint8_t index = m->order_next % m->network_count;
  bool found = false;
  uint64_t soonest = 0U;
  uint8_t s;

  for (s = 0U; s < OWLINK_COOLDOWN_SLOTS; s++)
  {
    const owlink_cooldown_slot_t *slot = &m->cooldown[s];

    if ((slot->network < m->network_count) && slot->cooling &&
        !select_is_tried(m, slot->network) &&
        (!found || (slot->until_ms < soonest) ||
         ((slot->until_ms == soonest) && (slot->network < index))))
    {
      found = true;
      index = slot->network;
      soonest = slot->until_ms;
    }
  }

  return index;
}

/* Network @p index's pin, or NULL (no pins, or an all-zero one). */
static const uint8_t *select_pin(const owlink_t *m, uint8_t index)
{
  const uint8_t *pin = NULL;

  if ((m->networks != NULL) && (m->bssids != NULL))
  {
    uint8_t any = 0U;
    uint8_t i;

    pin = m->bssids[index].addr;
    for (i = 0U; i < 6U; i++)
    {
      any |= pin[i];
    }
    if (any == 0U)
    {
      pin = NULL;
    }
  }

  return pin;
}

/* A BSSID a join can target: not all zero, not a group address. */
static bool select_bssid_usable(const uint8_t addr[6])
{
  uint8_t any = 0U;
  uint8_t i;

  for (i = 0U; i < 6U; i++)
  {
    any |= addr[i];
  }

  return (any != 0U) && ((addr[0] & 1U) == 0U);
}

/* Scan result @p entry is pinned network @p index's access point: its pin, the SSID the
 * network's or hidden. */
static bool select_pinned_entry(const owlink_t *m, const owlink_scan_entry_t *entry, uint8_t index,
                                const uint8_t *pin)
{
  return (memcmp(entry->bssid, pin, sizeof(entry->bssid)) == 0) &&
         ((strcmp(entry->ssid, select_network(m, index)->ssid) == 0) || (entry->ssid[0] == '\0'));
}

/* Scan result @p entry is an access point of network @p index a join can target by BSSID: the
 * network's SSID, a usable BSSID, open or secured as the network is ("" either). scan_bssid's
 * rule, and roaming's. */
static bool select_bssid_entry(const owlink_t *m, const owlink_scan_entry_t *entry, uint8_t index)
{
  const owlink_network_t *network = select_network(m, index);
  bool open_ok = (network->password == NULL)  ? entry->open
                 : (network->password[0] == '\0') ? true
                                                   : !entry->open;

  return (strcmp(entry->ssid, network->ssid) == 0) && select_bssid_usable(entry->bssid) && open_ok;
}

/* Whether scan result @p entry is an eligible access point of network @p index: its pinned
 * BSSID (the SSID the network's, or hidden); with scan_bssid one a join can target, open or
 * secured as the network is ("" either); else the same SSID. */
static bool select_entry_is(const owlink_t *m, const owlink_scan_entry_t *entry, uint8_t index)
{
  const uint8_t *pin = select_pin(m, index);
  bool eligible;

  if (pin != NULL)
  {
    eligible = select_pinned_entry(m, entry, index, pin);
  }
  else if (m->cfg.scan_bssid)
  {
    eligible = select_bssid_entry(m, entry, index);
  }
  else
  {
    eligible = strcmp(entry->ssid, select_network(m, index)->ssid) == 0;
  }

  return eligible;
}

/* Network @p index's join target: its pin, or with scan_bssid its strongest eligible entry;
 * the channel from that entry when @p use_scan (this round's scan counted) and it was seen. */
static void select_target(owlink_t *m, uint8_t index, bool use_scan)
{
  const uint8_t *pin = select_pin(m, index);
  owlink_scan_entry_t best;
  bool found = false;

  (void)memset(&best, 0, sizeof(best));
  if (use_scan && ((pin != NULL) || m->cfg.scan_bssid))
  {
    owlink_scan_entry_t entry;
    uint16_t i = 0U;

    while ((i < OWLINK_SELECT_ENTRIES_MAX) && m->port.scan_entry(m->port.ctx, i, &entry))
    {
      if (select_entry_is(m, &entry, index) && (!found || (entry.rssi_dbm > best.rssi_dbm)))
      {
        found = true;
        best = entry;
      }
      i++;
    }
  }
  m->join_has_bssid = (pin != NULL) || found;
  m->join_channel = found ? best.channel : 0U;
  if (pin != NULL)
  {
    (void)memcpy(m->join_bssid, pin, sizeof(m->join_bssid));
  }
  else
  {
    (void)memcpy(m->join_bssid, best.bssid, sizeof(m->join_bssid)); /* zero when not found */
  }
}

/* STRONGEST (@p by_signal) or SEEN, over the scan's results, each read once: among the available
 * networks seen, the strongest (ties: the earlier in the list) or the earliest in the list;
 * none seen: the first available in list order. */
static uint8_t select_from_scan(const owlink_t *m, const uint8_t *cooling, bool by_signal)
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
      if (select_is_available(m, cooling, n) && select_entry_is(m, &entry, n))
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

  return found ? best : select_first_available(m, cooling, 0U);
}

/* Scan result @p entry of network @p index is a roam candidate: of the network in use unless it
 * is pinned; with OWLINK_ROAM_LIST also of another network not in the cooldowns @p cooling (a
 * pinned one only through its pin); never the current access point @p current, nor the BSSID
 * a failed roam targeted while its scans last. */
static bool select_roam_entry(const owlink_t *m, const uint8_t *cooling,
                              const owlink_scan_entry_t *entry, uint8_t index,
                              const uint8_t current[6])
{
  const uint8_t *pin = select_pin(m, index);
  bool eligible;

  if (index == m->network_index)
  {
    eligible = (pin == NULL) && select_bssid_entry(m, entry, index);
  }
  else if ((m->cfg.roam_scope == (uint8_t)OWLINK_ROAM_LIST) && !select_bit(cooling, index))
  {
    eligible = (pin != NULL) ? select_pinned_entry(m, entry, index, pin)
                             : select_bssid_entry(m, entry, index);
  }
  else
  {
    eligible = false;
  }

  return eligible && (memcmp(entry->bssid, current, sizeof(entry->bssid)) != 0) &&
         !((m->roam_avoid_scans != 0U) &&
           (memcmp(entry->bssid, m->roam_avoid_bssid, sizeof(entry->bssid)) == 0));
}

bool owlink_select_roam(owlink_t *m, int16_t rssi_dbm, const uint8_t bssid[6], uint64_t now)
{
  uint8_t cooling[OWLINK_SELECT_BITS];
  int32_t floor = (int32_t)rssi_dbm + (int32_t)m->cfg.roam_margin_db;
  owlink_scan_entry_t entry;
  owlink_scan_entry_t best;
  uint8_t best_index = 0U;
  bool found = false;
  uint16_t i = 0U;
  uint8_t n;

  select_cooling_now(m, now, cooling);
  (void)memset(&best, 0, sizeof(best));
  while ((i < OWLINK_SELECT_ENTRIES_MAX) && m->port.scan_entry(m->port.ctx, i, &entry))
  {
    for (n = 0U; n < m->network_count; n++)
    {
      /* The strongest; ties: the earlier network, then the earlier entry. */
      if (select_roam_entry(m, cooling, &entry, n, bssid) &&
          ((int32_t)entry.rssi_dbm >= floor) &&
          (!found || (entry.rssi_dbm > best.rssi_dbm) ||
           ((entry.rssi_dbm == best.rssi_dbm) && (n < best_index))))
      {
        found = true;
        best = entry;
        best_index = n;
      }
    }
    i++;
  }
  if (found)
  {
    m->join_index = best_index;
    m->join_has_bssid = true;
    (void)memcpy(m->join_bssid, best.bssid, sizeof(m->join_bssid));
    m->join_channel = best.channel;
  }

  return found;
}

bool owlink_select_rounds(const owlink_t *m)
{
  return (m->cfg.select != (uint8_t)OWLINK_SELECT_ORDER) || m->cfg.prefer_last ||
         (m->cfg.cooldown_ms != 0U);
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

void owlink_select_prepare(owlink_t *m, uint64_t now)
{
  uint8_t cooling[OWLINK_SELECT_BITS];

  select_cooling_now(m, now, cooling);
  /* None available: a new round, unless every network is cooling and some is still untried
   * (the round goes on with the soonest-ending of those). */
  if (owlink_select_rounds(m) && !m->plain_retry &&
      (select_available_count(m, cooling) == 0U))
  {
    uint8_t i;
    bool all_cooling = true;

    for (i = 0U; i < m->network_count; i++)
    {
      if (!select_bit(cooling, i))
      {
        all_cooling = false;
      }
    }
    if (!all_cooling || (select_untried_count(m) == 0U))
    {
      owlink_select_new_round(m);
    }
  }
}

bool owlink_select_wants_scan(const owlink_t *m, uint64_t now)
{
  uint8_t cooling[OWLINK_SELECT_BITS];
  bool worth;

  /* With scan_bssid even one candidate is worth a scan (its strongest access point), and a
   * prefer_last pick still takes its target from it. Without, two available networks. */
  select_cooling_now(m, now, cooling);
  worth = m->cfg.scan_bssid ? (select_untried_count(m) >= 1U)
                            : (!select_last_applies(m, cooling) &&
                               (select_available_count(m, cooling) >= 2U));

  return owlink_select_rounds(m) && !m->plain_retry && select_scan_policy(m) &&
         (m->port.scan_start != NULL) && (m->round_scan == OWLINK_ROUND_SCAN_NONE) && worth;
}

uint8_t owlink_select_next(owlink_t *m, uint64_t now)
{
  uint8_t cooling[OWLINK_SELECT_BITS];
  uint8_t index;
  bool chooses = owlink_select_rounds(m) && !m->plain_retry;

  select_cooling_now(m, now, cooling);
  if (!chooses)
  {
    index = m->network_index; /* a plain retry ignores cooldowns: it has just connected */
  }
  else if (select_available_count(m, cooling) == 0U)
  {
    index = select_soonest_cooling(m);
  }
  else if (select_last_applies(m, cooling))
  {
    index = m->last_connected;
  }
  else if (select_scan_policy(m) && (m->round_scan == OWLINK_ROUND_SCAN_DONE))
  {
    index = select_from_scan(m, cooling, m->cfg.select == (uint8_t)OWLINK_SELECT_STRONGEST);
  }
  else
  {
    index = select_first_available(m, cooling, m->order_next);
  }
  select_target(m, index, chooses && (m->round_scan == OWLINK_ROUND_SCAN_DONE));

  return index;
}

/*---------------------------------------------------------------------------------------
 * The cooldown slots: written under the lock, and only with cooldowns on
 *-------------------------------------------------------------------------------------*/

static void select_slot_free(owlink_cooldown_slot_t *slot)
{
  slot->network = OWLINK_SELECT_SLOT_FREE;
  slot->failures = 0U;
  slot->cooling = false;
  slot->unproven = false;
  slot->restartable = false;
  slot->until_ms = 0U;
}

/* Network @p index's slot: its own, or a free one, else the slot not cooling at @p now with
 * the fewest failures, else the one whose cooldown ends soonest (ties: the lower slot). */
static owlink_cooldown_slot_t *select_slot_take(owlink_t *m, uint8_t index, uint64_t now)
{
  uint8_t s = owlink_select_slot_of(m->cooldown, index);

  if (s == OWLINK_COOLDOWN_SLOTS)
  {
    uint8_t idle = OWLINK_COOLDOWN_SLOTS;
    uint8_t soonest = 0U;
    uint8_t i;

    s = owlink_select_slot_of(m->cooldown, OWLINK_SELECT_SLOT_FREE);
    for (i = 0U; i < OWLINK_COOLDOWN_SLOTS; i++)
    {
      const owlink_cooldown_slot_t *slot = &m->cooldown[i];

      if (!slot->cooling || (slot->until_ms <= now))
      {
        if ((idle == OWLINK_COOLDOWN_SLOTS) || (slot->failures < m->cooldown[idle].failures))
        {
          idle = i;
        }
      }
      else if (slot->until_ms < m->cooldown[soonest].until_ms)
      {
        soonest = i;
      }
      else
      {
        /* A later cooldown. */
      }
    }
    if (s == OWLINK_COOLDOWN_SLOTS)
    {
      s = (idle != OWLINK_COOLDOWN_SLOTS) ? idle : soonest;
    }
    select_slot_free(&m->cooldown[s]);
    m->cooldown[s].network = index;
  }

  return &m->cooldown[s];
}

uint8_t owlink_select_slot_of(const owlink_cooldown_slot_t *slots, uint8_t index)
{
  uint8_t s = 0U;

  while ((s < OWLINK_COOLDOWN_SLOTS) && (slots[s].network != index))
  {
    s++;
  }

  return s;
}

void owlink_select_slots_init(owlink_t *m)
{
  uint8_t s;

  for (s = 0U; s < OWLINK_COOLDOWN_SLOTS; s++)
  {
    select_slot_free(&m->cooldown[s]);
  }
}

bool owlink_select_count_failure(owlink_t *m, owlink_state_t from, owlink_reason_t reason,
                                 bool restartable, uint64_t now)
{
  bool no_traffic = (from == OWLINK_STATE_CONNECTED) && (reason == OWLINK_REASON_NO_TRAFFIC);
  bool cools = false;

  /* A join that didn't connect (not the driver's error), or a network without traffic. */
  if ((m->cfg.cooldown_ms != 0U) &&
      (((from == OWLINK_STATE_JOINING) && (reason != OWLINK_REASON_DRIVER_ERROR)) || no_traffic))
  {
    owlink_cooldown_slot_t *slot = select_slot_take(m, m->network_index, now);

    slot->restartable = restartable;
    if (no_traffic)
    {
      slot->unproven = true;
    }
    slot->failures++;
    if (slot->failures >= m->cfg.cooldown_failures)
    {
      slot->failures = 0U;
      slot->cooling = true;
      slot->until_ms = now + (uint64_t)m->cfg.cooldown_ms;
      cools = true;
    }
  }

  return cools;
}

void owlink_select_reset(owlink_t *m, uint8_t index, bool connected)
{
  if (m->cfg.cooldown_ms != 0U)
  {
    uint8_t s = owlink_select_slot_of(m->cooldown, index);

    if ((s < OWLINK_COOLDOWN_SLOTS) && !(connected && m->cooldown[s].unproven))
    {
      select_slot_free(&m->cooldown[s]);
    }
  }
}

void owlink_select_restart_clear(owlink_t *m)
{
  if (m->cfg.cooldown_ms != 0U)
  {
    uint8_t s;

    for (s = 0U; s < OWLINK_COOLDOWN_SLOTS; s++)
    {
      if ((m->cooldown[s].network != OWLINK_SELECT_SLOT_FREE) && m->cooldown[s].restartable)
      {
        select_slot_free(&m->cooldown[s]);
      }
    }
  }
}

void owlink_select_clear(owlink_t *m)
{
  if (m->cfg.cooldown_ms != 0U)
  {
    owlink_select_slots_init(m);
    m->cooldown_reset_unsaved = false;
  }
}
