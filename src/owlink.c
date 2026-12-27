/**
 * @file owlink.c
 * @brief Wi-Fi connectivity manager: the state machine (README.md's transition table, row by
 *        row), its checks and the public API; owlink_internal.h lists the modules.
 *
 * Only owlink_poll() changes the state, so the poller reads its own fields without
 * the lock; every write the other functions can see is made under it. The lock is the
 * application's (owlink_set_lock(); none on bare metal), never nested and never held across
 * a port call or the event callback.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>
#include "owlink.h"
#include "owlink_health.h"
#include "owlink_history.h"
#include "owlink_inet.h"
#include "owlink_internal.h"
#include "owlink_map.h"
#include "owlink_radio.h"
#include "owlink_roam.h"
#include "owlink_scan.h"
#include "owlink_select.h"

/* The backoff exponent stops growing here; the delay is capped at backoff_max_ms long
 * before, so this only bounds the doubling loop. */
#define OWLINK_BACKOFF_N_MAX 31U

/* owlink_t.traffic_report: the application's latest report about one connection. */
#define OWLINK_TRAFFIC_NONE 0U
#define OWLINK_TRAFFIC_NO_TRAFFIC 1U
#define OWLINK_TRAFFIC_OK 2U

/* The roam scans that skip a failed roam's target. */
#define OWLINK_ROAM_AVOID_SCANS 5U

/*---------------------------------------------------------------------------------------
 * Helpers
 *-------------------------------------------------------------------------------------*/

/* The application's lock (owlink_set_lock()): true when held (or when there is none). */
static bool owlink_lock(const owlink_t *m)
{
  bool held = true;

  if (m->lock_fn != NULL)
  {
    held = m->lock_fn(m->lock_arg, true);
  }

  return held;
}

/* Give the lock back: true when done (or when there is none). */
static bool owlink_unlock(const owlink_t *m)
{
  bool given = true;

  if (m->lock_fn != NULL)
  {
    given = m->lock_fn(m->lock_arg, false);
  }

  return given;
}

/* A public call's take: OWLINK_OK when held (or when there is none), else OWLINK_ERR_LOCK
 * (nothing held, so the call changes nothing). */
owlink_result_t owlink_take(const owlink_t *m)
{
  owlink_result_t result = OWLINK_OK;

  if (!owlink_lock(m))
  {
    result = OWLINK_ERR_LOCK;
  }

  return result;
}

/* A public call's give, after its work under the lock ended with @p result: OWLINK_ERR_UNLOCK
 * when the give failed (the work stands; not counted: counters are written under the lock),
 * else @p result. */
owlink_result_t owlink_give(const owlink_t *m, owlink_result_t result)
{
  owlink_result_t given = result;

  if (!owlink_unlock(m))
  {
    given = OWLINK_ERR_UNLOCK;
  }

  return given;
}

/* The poller's take: a failure is counted; a success stores the failures and the probes
 * counted since, the internet probe's latest code, and a reset on proven traffic (written
 * under the lock). */
bool owlink_poller_lock(owlink_t *m)
{
  bool held = owlink_lock(m);

  if (held)
  {
    m->counters.lock_failures += m->lock_failures_unsaved;
    m->lock_failures_unsaved = 0U;
    m->counters.probes += m->probes_unsaved;
    m->probes_unsaved = 0U;
    m->counters.probe_failures += m->probe_failures_unsaved;
    m->probe_failures_unsaved = 0U;
    m->counters.probes_skipped += m->probes_skipped_unsaved;
    m->probes_skipped_unsaved = 0U;
    m->counters.roam_scans += m->roam_scans_unsaved;
    m->roam_scans_unsaved = 0U;
    m->counters.inet_probes += m->inet_probes_unsaved;
    m->inet_probes_unsaved = 0U;
    m->counters.inet_failures += m->inet_failures_unsaved;
    m->inet_failures_unsaved = 0U;
    m->counters.inet_skipped += m->inet_skipped_unsaved;
    m->inet_skipped_unsaved = 0U;
    if (m->has_inet_code_unsaved)
    {
      m->inet_code = m->inet_code_unsaved;
      m->has_inet_code_unsaved = false;
    }
    if (m->cooldown_reset_unsaved)
    {
      owlink_select_reset(m, m->cooldown_reset_network, false);
      m->cooldown_reset_unsaved = false;
    }
  }
  else
  {
    m->lock_failures_unsaved++;
  }

  return held;
}

/* The poller's give: a failure is counted (the change made under the lock stands). */
void owlink_poller_unlock(owlink_t *m)
{
  if (!owlink_unlock(m))
  {
    m->lock_failures_unsaved++;
  }
}

uint32_t owlink_now(const owlink_t *m)
{
  return m->port.now_ms(m->port.ctx);
}

/* Milliseconds from the now_ms() reading @p then to @p now, across the 2^32 wrap. Every
 * caller reads @p now after @p then. */
uint32_t owlink_since(uint32_t now, uint32_t then)
{
  return (uint32_t)(now - then);
}

/* Bring the manager's clock up to the now_ms() reading @p tick and return it. The clock
 * adds up the differences between readings, so it runs on past the 2^32 wrap of now_ms()
 * (49.7 days): a state can last any time. The poll's take stores it up to a reading made just
 * before that take, far more often than the wrap. The caller holds the lock
 * (owlink_get_status() reads the clock). */
static uint64_t owlink_clock_locked(owlink_t *m, uint32_t tick)
{
  m->clock_ms += (uint64_t)owlink_since(tick, m->tick_ms);
  m->tick_ms = tick;
  return m->clock_ms;
}

/* The manager's clock at the now_ms() reading @p tick, worked out without storing it. Only
 * the poller writes clock_ms and tick_ms (under the lock), so the poller may read them
 * without it. */
uint64_t owlink_clock_now(const owlink_t *m, uint32_t tick)
{
  return m->clock_ms + (uint64_t)owlink_since(tick, m->tick_ms);
}

/* Network @p index of the list (owlink_init()'s single network when there is no list). */
const owlink_network_t *owlink_network(const owlink_t *m, uint8_t index)
{
  return (m->networks != NULL) ? &m->networks[index] : &m->single;
}

/* A BSSID of six zero bytes: no pin. */
static bool owlink_bssid_is_zero(const uint8_t addr[6])
{
  uint8_t any = 0U;
  uint8_t i;

  for (i = 0U; i < 6U; i++)
  {
    any |= addr[i];
  }

  return any == 0U;
}

/* Copy @p ssid (at most OWLINK_SSID_MAX_LEN bytes, as validated) into @p out, terminated. */
void owlink_copy_ssid(char *out, const char *ssid)
{
  size_t n = 0U;

  while ((n < OWLINK_SSID_MAX_LEN) && (ssid[n] != '\0'))
  {
    out[n] = ssid[n];
    n++;
  }
  out[n] = '\0';
}

/* Milliseconds in the current state at clock @p now. */
uint64_t owlink_in_state(const owlink_t *m, uint64_t now)
{
  return now - m->state_ms;
}

/* The state an event enters. */
static owlink_state_t owlink_event_state(owlink_event_id_t id)
{
  owlink_state_t state;

  switch (id)
  {
  case OWLINK_EVENT_STARTED:
  case OWLINK_EVENT_RADIO_RESTARTED:
  case OWLINK_EVENT_INTERFACE_OFF:
  case OWLINK_EVENT_NETWORK_CHANGED:
    state = OWLINK_STATE_STARTING;
    break;
  case OWLINK_EVENT_JOINING:
    state = OWLINK_STATE_JOINING;
    break;
  case OWLINK_EVENT_CONNECTED:
    state = OWLINK_STATE_CONNECTED;
    break;
  case OWLINK_EVENT_LINK_INTERRUPTED:
    state = OWLINK_STATE_RECOVERING;
    break;
  case OWLINK_EVENT_FAILED:
    state = OWLINK_STATE_BACKOFF;
    break;
  case OWLINK_EVENT_SCANNING:
    state = OWLINK_STATE_SCANNING;
    break;
  case OWLINK_EVENT_STOPPED:
  default:
    /* DISCONNECTED never enters a state: owlink_transition() raises it on its own; nor do
     * INTERNET_UP and _DOWN, owlink_notice()'s. */
    state = OWLINK_STATE_IDLE;
    break;
  }

  return state;
}

/* Carry out a pending change of networks (the caller holds the lock): the latest request
 * becomes the list, from its first network, in a new round; the failure's network and the
 * last connected are unknown in it. The earlier list is no longer used: the event names were
 * copied before. */
static void owlink_swap_networks_locked(owlink_t *m)
{
  if (m->change_pending)
  {
    if (m->pending_networks == NULL)
    {
      m->single = m->pending_single;
    }
    m->networks = m->pending_networks;
    m->bssids = m->pending_bssids;
    m->network_count = m->pending_count;
    m->network_index = 0U;
    m->order_next = 0U;
    m->has_failure_network = false;
    m->has_last = false;
    owlink_select_new_round(m);
    owlink_select_clear(m); /* the indices change */
    m->change_pending = false;
  }
}

/* The bookkeeping of event @p id at clock @p now, leaving state @p from. The caller holds the
 * lock and changes the state in the same locked section, so owlink_get_status() never
 * sees the one without the other. */
static void owlink_account_locked(owlink_t *m, owlink_state_t from,
                                  owlink_event_id_t id, owlink_reason_t reason,
                                  int32_t raw, uint32_t retry_ms, uint64_t now)
{
  /* A roam's JOINING sets these; every other transition clears them. */
  bool roam_failed = m->roam_join && (id == OWLINK_EVENT_FAILED);

  m->roam_join = false;
  m->roam_join_owed = false;
  if (from == OWLINK_STATE_CONNECTED)
  {
    /* The internet state is unknown outside CONNECTED: no event (DISCONNECTED says it). */
    m->counters.disconnects++;
    owlink_health_leave(m);
    owlink_roam_leave(m);
    owlink_inet_leave(m);
    m->inet_state = OWLINK_INTERNET_UNKNOWN;
  }

  switch (id)
  {
  case OWLINK_EVENT_JOINING:
    /* The network the join started on (the same one in list order), tried in this round; a
     * plain retry is used up. A roam's (reason ROAMING, also on a retried commit) remembers
     * the network it left, and owes its join_bssid() until the old association has gone. */
    m->counters.join_attempts++;
    if (reason == OWLINK_REASON_ROAMING)
    {
      m->counters.roams++;
      m->roam_join = true;
      m->roam_join_owed = true;
      m->roam_from = m->network_index;
    }
    m->network_index = m->join_index;
    owlink_select_mark(m, m->join_index);
    m->plain_retry = false;
    break;
  case OWLINK_EVENT_CONNECTED:
    /* Connected: the backoff starts over, and so does the escalation, unless this
     * connection follows a NO_TRAFFIC failure: a hung driver "connects" on every rejoin, so
     * only owlink_report_traffic_ok() proves it. A new number for the traffic reports,
     * skipping 0 (none). */
    m->backoff_n = 0U;
    if (!m->traffic_unproven)
    {
      m->restartable_failures = 0U;
    }
    m->connection = (m->connection == UINT32_MAX) ? 1U : (m->connection + 1U);
    /* A new round, this network tried in it; the first health probe a period from now,
     * roaming's first checks, and the internet probe at the first poll that reads UP. */
    owlink_health_enter(m, now);
    owlink_roam_enter(m, now);
    owlink_inet_enter(m, now);
    owlink_select_new_round(m);
    owlink_select_mark(m, m->network_index);
    owlink_select_reset(m, m->network_index, true);
    m->has_last = true;
    m->last_connected = m->network_index;
    m->counters.has_connected = true;
    m->counters.last_connect_ms = now;
    if (from == OWLINK_STATE_JOINING)
    {
      m->counters.join_successes++;
    }
    break;
  case OWLINK_EVENT_FAILED:
    /* A failure: back off, and count it towards escalation when a restart can help. */
    m->backoff_ms = retry_ms;
    if (m->backoff_n < OWLINK_BACKOFF_N_MAX)
    {
      m->backoff_n++;
    }
    if (owlink_radio_restartable(reason) && (m->restartable_failures < UINT8_MAX))
    {
      m->restartable_failures++;
    }
    if (reason == OWLINK_REASON_NO_TRAFFIC)
    {
      m->traffic_unproven = true;
    }
    m->has_failure = true;
    m->last_reason = reason;
    m->last_raw = raw;
    m->failure_ms = now;
    m->counters.failures++;
    m->counters.failures_by_reason[reason]++;
    m->has_failure_network = true;
    m->failure_network = m->network_index;
    if (!roam_failed &&
        owlink_select_count_failure(m, from, reason, owlink_radio_restartable(reason), now))
    {
      m->counters.cooldowns++;
    }
    if (roam_failed)
    {
      /* A failed roam, never counted towards a cooldown: its target is skipped by the next roam
       * scans, and the next join is a plain retry of the network it left, by SSID (or its
       * pin), as after a drop. */
      (void)memcpy(m->roam_avoid_bssid, m->join_bssid, sizeof(m->roam_avoid_bssid));
      m->roam_avoid_scans = OWLINK_ROAM_AVOID_SCANS;
      m->network_index = m->roam_from;
      if (owlink_select_rounds(m))
      {
        m->order_next = m->roam_from;
        m->plain_retry = true;
      }
    }
    else if (owlink_select_rounds(m))
    {
      /* In rounds the next join chooses (owlink_select.c): list order would go on from
       * order_next, and a failure after a connection (not NO_TRAFFIC) retries this network.
       * STARTING's and SCANNING's leave order_next. */
      if ((from == OWLINK_STATE_JOINING) || (reason == OWLINK_REASON_NO_TRAFFIC))
      {
        m->order_next =
            (uint8_t)(((uint32_t)m->network_index + 1U) % (uint32_t)m->network_count);
      }
      else if ((from == OWLINK_STATE_CONNECTED) || (from == OWLINK_STATE_RECOVERING))
      {
        m->order_next = m->network_index;
      }
      else
      {
        /* Not a join's failure: list order stays where it was. */
      }
      m->plain_retry = ((from == OWLINK_STATE_CONNECTED) ||
                        (from == OWLINK_STATE_RECOVERING)) &&
                       (reason != OWLINK_REASON_NO_TRAFFIC);
    }
    else if ((from == OWLINK_STATE_JOINING) || (reason == OWLINK_REASON_NO_TRAFFIC))
    {
      /* A join that didn't connect, or a network that carries no traffic: the next one. A
       * failure after a connection otherwise retries the same network first. */
      m->network_index =
          (uint8_t)(((uint32_t)m->network_index + 1U) % (uint32_t)m->network_count);
    }
    else
    {
      /* A failure after a connection: the same network first. */
    }
    break;
  case OWLINK_EVENT_RADIO_RESTARTED:
    m->counters.radio_restarts++;
    m->restartable_failures = 0U;
    owlink_select_new_round(m);
    owlink_select_restart_clear(m); /* a hung driver's timeouts say little about the networks */
    break;
  case OWLINK_EVENT_INTERFACE_OFF:
    owlink_select_new_round(m);
    break;
  case OWLINK_EVENT_STOPPED:
    /* Stopped: the next start() begins with a fresh backoff and escalation count, on the
     * first network (of a pending change of networks, carried out now). */
    m->backoff_n = 0U;
    m->restartable_failures = 0U;
    m->traffic_unproven = false;
    m->network_index = 0U;
    m->order_next = 0U;
    owlink_select_clear(m);
    owlink_swap_networks_locked(m);
    break;
  case OWLINK_EVENT_STARTED:
    /* A pending change of networks is carried out now: it starts on the new list. */
    owlink_select_new_round(m);
    owlink_swap_networks_locked(m);
    break;
  case OWLINK_EVENT_NETWORK_CHANGED:
    /* A new list: the backoff and the escalation start over; the counters stay. */
    m->backoff_n = 0U;
    m->restartable_failures = 0U;
    m->traffic_unproven = false;
    owlink_select_new_round(m);
    owlink_swap_networks_locked(m);
    break;
  default:
    /* LINK_INTERRUPTED, SCANNING: the state change only. */
    break;
  }
}

/* Make the transition @p id: the state, the counters and the network under the lock, then
 * the events (a DISCONNECTED first when it leaves CONNECTED), with the lock released. The
 * caller has already made the transition's port call. When the lock can't be taken nothing
 * is committed: the transition is kept (commit_pending) for the next due poll, which retries
 * only this commit, and false is returned; the step ends there. */
static bool owlink_transition(owlink_t *m, owlink_event_id_t id,
                              owlink_reason_t reason, int32_t raw, uint32_t retry_ms)
{
  owlink_state_t from = m->state;
  uint32_t tick = owlink_now(m);
  bool committed = owlink_poller_lock(m);

  if (committed)
  {
    uint64_t now;
    owlink_event_t edge; /* DISCONNECTED, when the transition leaves CONNECTED */
    owlink_event_t event;
    owlink_event_cb_t cb;
    void *user;
    char ssid_before[OWLINK_SSID_MAX_LEN + 1U];
    char ssid_after[OWLINK_SSID_MAX_LEN + 1U];
    bool left = (from == OWLINK_STATE_CONNECTED);
    bool has_bssid = (id == OWLINK_EVENT_JOINING) && m->join_has_bssid; /* the poller's own */

    now = owlink_clock_locked(m, tick);
    owlink_copy_ssid(ssid_before, owlink_network(m, m->network_index)->ssid);
    m->state = owlink_event_state(id);
    m->state_ms = now;
    owlink_account_locked(m, from, id, reason, raw, retry_ms, now);
    owlink_copy_ssid(ssid_after, owlink_network(m, m->network_index)->ssid);
    /* The events, built, numbered and kept in the history here, under the lock: the edge
     * first, then what happened. */
    if (left)
    {
      edge.id = OWLINK_EVENT_DISCONNECTED;
      edge.reason = reason;
      edge.raw = raw;
      edge.retry_ms = 0U;
      edge.connection = 0U;
      edge.ssid = ssid_before;
      edge.has_bssid = false;
      (void)memset(edge.bssid, 0, sizeof(edge.bssid));
      owlink_history_record_locked(m, &edge, now);
    }
    event.id = id;
    event.reason = reason;
    event.raw = raw;
    event.retry_ms = retry_ms;
    event.connection = (id == OWLINK_EVENT_CONNECTED) ? m->connection : 0U;
    event.ssid = ((id == OWLINK_EVENT_STARTED) || (id == OWLINK_EVENT_NETWORK_CHANGED) ||
                  (id == OWLINK_EVENT_JOINING))
                     ? ssid_after
                     : ssid_before;
    event.has_bssid = has_bssid;
    if (has_bssid)
    {
      (void)memcpy(event.bssid, m->join_bssid, sizeof(event.bssid));
    }
    else
    {
      (void)memset(event.bssid, 0, sizeof(event.bssid));
    }
    owlink_history_record_locked(m, &event, now);
    cb = m->event_cb;
    user = m->event_user;
    owlink_poller_unlock(m);

    if (cb != NULL)
    {
      if (left)
      {
        cb(user, &edge);
      }
      cb(user, &event);
    }
  }
  else
  {
    m->commit_pending = true;
    m->pending_id = id;
    m->pending_reason = reason;
    m->pending_raw = raw;
    m->pending_retry_ms = retry_ms;
    m->pending_then_driver_error = false;
  }

  return committed;
}

/* Raise the notice @p id (INTERNET_UP or _DOWN, with the probe's code @p raw), which enters no
 * state: the internet state set, the event numbered and kept in the history under the lock,
 * the callback after the give. A failed take keeps it (commit_pending) for the next due poll,
 * which retries only it; false is returned and the step ends there. */
static bool owlink_notice(owlink_t *m, owlink_event_id_t id, int32_t raw)
{
  uint32_t tick = owlink_now(m);
  bool committed = owlink_poller_lock(m);

  if (committed)
  {
    uint64_t now = owlink_clock_locked(m, tick);
    owlink_event_t event;
    owlink_event_cb_t cb;
    void *user;
    char ssid[OWLINK_SSID_MAX_LEN + 1U];

    owlink_copy_ssid(ssid, owlink_network(m, m->network_index)->ssid);
    m->inet_state = (id == OWLINK_EVENT_INTERNET_UP) ? OWLINK_INTERNET_OK : OWLINK_INTERNET_DOWN;
    event.id = id;
    event.reason = OWLINK_REASON_NONE;
    event.raw = raw;
    event.retry_ms = 0U;
    event.connection = m->connection;
    event.ssid = ssid;
    event.has_bssid = false;
    (void)memset(event.bssid, 0, sizeof(event.bssid));
    owlink_history_record_locked(m, &event, now);
    cb = m->event_cb;
    user = m->event_user;
    owlink_poller_unlock(m);

    if (cb != NULL)
    {
      cb(user, &event);
    }
  }
  else
  {
    m->commit_pending = true;
    m->pending_id = id;
    m->pending_reason = OWLINK_REASON_NONE;
    m->pending_raw = raw;
    m->pending_retry_ms = 0U;
    m->pending_then_driver_error = false;
  }

  return committed;
}

/* A failure: back off (owlink_account_locked() records it). The caller has already called
 * leave() where the transition table says so. */
static void owlink_fail(owlink_t *m, owlink_reason_t reason, int32_t raw)
{
  (void)owlink_transition(m, OWLINK_EVENT_FAILED, reason, raw, owlink_radio_backoff_delay(m));
}

static void owlink_leave(const owlink_t *m)
{
  m->port.leave(m->port.ctx);
}

/* Start a join of the network chosen now (owlink_select.c; in list order the current one) and
 * enter JOINING, whose commit stores it (join_index, kept for a retried commit); a join that
 * could not start is a driver error. When JOINING's commit fails, a join that couldn't start
 * leaves its leave() and FAILED owed to the retry (pending_then_driver_error), so no FAILED is
 * ever committed without its JOINING. */
static void owlink_begin_join(owlink_t *m, uint64_t now)
{
  const owlink_network_t *network;
  bool started;

  m->join_index = owlink_select_next(m, now); /* also its target: a pin, or the scan's */
  network = owlink_network(m, m->join_index);
  if (m->join_has_bssid && (m->port.join_bssid != NULL))
  {
    started = m->port.join_bssid(m->port.ctx, network->ssid, network->password, m->join_bssid,
                                 m->join_channel);
  }
  else
  {
    started = m->port.join(m->port.ctx, network->ssid, network->password);
  }

  if (owlink_transition(m, OWLINK_EVENT_JOINING, OWLINK_REASON_NONE, 0, 0U))
  {
    if (!started)
    {
      owlink_leave(m);
      owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, 0);
    }
  }
  else
  {
    m->pending_then_driver_error = !started;
  }
}

/* The retry of a transition or notice whose commit failed: only that commit, with the clock
 * and the state as they are now (no join(), leave() or radio_restart(), but
 * owlink_begin_join()'s owed leave() and FAILED; a notice owes nothing). The owed flag is
 * cleared once read, and restored when the commit fails again. True when it, and anything
 * owed after it, committed. */
static bool owlink_retry_commit(owlink_t *m)
{
  bool then_driver_error = m->pending_then_driver_error;
  bool committed;

  m->pending_then_driver_error = false;
  m->commit_pending = false; /* saved again by owlink_transition() if this commit fails */
  if ((m->pending_id == OWLINK_EVENT_INTERNET_UP) || (m->pending_id == OWLINK_EVENT_INTERNET_DOWN))
  {
    committed = owlink_notice(m, m->pending_id, m->pending_raw);
  }
  else
  {
    committed = owlink_transition(m, m->pending_id, m->pending_reason, m->pending_raw,
                                  m->pending_retry_ms);
  }
  if (!committed)
  {
    m->pending_then_driver_error = then_driver_error;
  }
  else if (then_driver_error)
  {
    owlink_leave(m);
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, 0);
  }
  else
  {
    /* committed, nothing owed */
  }

  return !m->commit_pending;
}

/* A join is due: a scan first when the policy wants one and the port starts it (SCANNING),
 * else the join of the network chosen now. A scan that couldn't start leaves the round in
 * list order. */
static void owlink_join_or_scan(owlink_t *m, uint64_t now)
{
  owlink_select_prepare(m, now);
  if (!owlink_select_wants_scan(m, now))
  {
    owlink_begin_join(m, now);
  }
  else if (owlink_scan_start(m))
  {
    (void)owlink_transition(m, OWLINK_EVENT_SCANNING, OWLINK_REASON_NONE, 0, 0U);
  }
  else
  {
    m->round_scan = OWLINK_ROUND_SCAN_UNUSED;
    owlink_begin_join(m, now);
  }
}

/*---------------------------------------------------------------------------------------
 * One step per state (the transition table, first matching row wins)
 *-------------------------------------------------------------------------------------*/

static bool owlink_step_starting(owlink_t *m, uint64_t now)
{
  owlink_link_status_t link;
  uint64_t elapsed = owlink_in_state(m, now);
  bool join_deferred;

  owlink_radio_read(m, &link);
  join_deferred = owlink_radio_join_waits(m, &link, elapsed);
  if (join_deferred)
  {
    /* The previous association is still leaving: join at a later poll. */
  }
  else if (link.link != OWLINK_LINK_OFF)
  {
    owlink_join_or_scan(m, now);
  }
  else if (elapsed >= m->cfg.start_timeout_ms)
  {
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, link.raw);
  }
  else
  {
    /* Waiting for the interface. */
  }

  return join_deferred;
}

/* Milliseconds a join has run at clock @p now: since JOINING was entered, or for a roam's join
 * since its join_bssid() call. */
static uint64_t owlink_join_elapsed(const owlink_t *m, uint64_t now)
{
  uint64_t since = m->roam_join ? m->roam_join_ms : m->state_ms;

  return (now > since) ? (now - since) : 0U;
}

/* A roam's owed join: join_bssid() to the target owlink_select_roam() chose, the join's timeout
 * timed from the call's return; one that can't start is a driver error, as any join's. */
static void owlink_roam_join(owlink_t *m)
{
  const owlink_network_t *network = owlink_network(m, m->join_index);
  bool started;

  m->roam_join_owed = false;
  started = m->port.join_bssid(m->port.ctx, network->ssid, network->password, m->join_bssid,
                               m->join_channel);
  m->roam_join_ms = owlink_clock_now(m, owlink_now(m));
  if (!started)
  {
    owlink_leave(m);
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, 0);
  }
}

static void owlink_step_joining(owlink_t *m, uint64_t now)
{
  owlink_link_status_t link;
  bool owed_waits;

  owlink_radio_read(m, &link);
  /* A roam's owed join waits while the link reads LEAVING, at most leave_timeout_ms after the
   * commit; no other row applies before its call. */
  owed_waits = m->roam_join_owed && owlink_radio_join_waits(m, &link, owlink_in_state(m, now));
  owlink_radio_leaving_is_down(&link);
  if (m->roam_join_owed)
  {
    if (!owed_waits)
    {
      owlink_roam_join(m);
    }
  }
  else if (link.link == OWLINK_LINK_UP)
  {
    (void)owlink_transition(m, OWLINK_EVENT_CONNECTED, OWLINK_REASON_NONE, 0, 0U);
  }
  else if (link.link == OWLINK_LINK_FAILED)
  {
    owlink_leave(m);
    owlink_fail(m, owlink_radio_failed_reason(&link, true), link.raw);
  }
  else if (owlink_join_elapsed(m, now) >= m->cfg.join_timeout_ms)
  {
    owlink_leave(m);
    owlink_fail(m, owlink_radio_timeout_reason(&link), link.raw);
  }
  else if (link.link == OWLINK_LINK_OFF)
  {
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, link.raw);
  }
  else
  {
    /* DOWN (no progress yet), JOINING or NO_IP: still in progress. */
  }
}

/* Take the application's traffic report about the current connection: its kind
 * (OWLINK_TRAFFIC_OK or OWLINK_TRAFFIC_NO_TRAFFIC), and the slot is then empty. A report about
 * an earlier connection never matches: OWLINK_TRAFFIC_NONE. So is a failed take, and the
 * report then stays queued for the next poll. */
static uint8_t owlink_take_traffic_report(owlink_t *m)
{
  uint8_t kind = OWLINK_TRAFFIC_NONE;

  if (owlink_poller_lock(m))
  {
    if ((m->traffic_report != OWLINK_TRAFFIC_NONE) &&
        (m->traffic_report_on == m->connection))
    {
      kind = m->traffic_report;
      m->traffic_report = OWLINK_TRAFFIC_NONE;
    }
    owlink_poller_unlock(m);
  }

  return kind;
}

/* Traffic proven on this connection (the application's OK, or a probe's pass): after a
 * NO_TRAFFIC failure the escalation starts over, and the failed health probes count from 0
 * (the internet probe's count is its own). The network's cooldown slot is reset at the
 * poller's next take. */
static void owlink_traffic_proven(owlink_t *m)
{
  if (m->traffic_unproven)
  {
    m->traffic_unproven = false;
    m->restartable_failures = 0U;
  }
  m->probe_fail_count = 0U;
  if (m->cfg.cooldown_ms != 0U)
  {
    m->cooldown_reset_unsaved = true;
    m->cooldown_reset_network = m->network_index;
  }
}

/* UP, staying: a notice when the internet state changed, then (once it committed) roaming's
 * check, then the probes due, health then internet (never while a roam scan runs). */
static void owlink_step_up(owlink_t *m, uint64_t now)
{
  owlink_event_id_t notice;
  bool committed = true;

  if (owlink_inet_notice(m, &notice))
  {
    committed = owlink_notice(m, notice, m->inet_code_unsaved);
  }
  if (!committed)
  {
    /* The notice is retried first at the next due poll; nothing more this step. */
  }
  else if (owlink_roam_step(m, now))
  {
    /* Roaming chose a stronger access point (the join's target is set): leave, then JOINING
     * with reason ROAMING, its join_bssid() owed until the old association has gone. */
    owlink_leave(m);
    (void)owlink_transition(m, OWLINK_EVENT_JOINING, OWLINK_REASON_ROAMING, 0, 0U);
  }
  else if (!owlink_roam_scanning(m))
  {
    owlink_health_start(m, now);
    owlink_inet_start(m, now);
  }
  else
  {
    /* A roam scan running: the probes wait for its end. */
  }
}

static void owlink_step_connected(owlink_t *m, uint64_t now)
{
  owlink_link_status_t link;
  uint8_t report;
  uint8_t inet;
  uint8_t health;

  owlink_radio_read(m, &link);
  owlink_radio_leaving_is_down(&link);
  /* Right after the read, in this order: the application's report (taken once), the internet
   * probe's result, then the health probe's. An OK or a pass proves this connection; a
   * NO_TRAFFIC or a limit counts only when the link reads UP (else the driver's row wins). */
  report = owlink_take_traffic_report(m);
  if (report == OWLINK_TRAFFIC_OK)
  {
    owlink_traffic_proven(m);
  }
  inet = owlink_inet_read(m, now);
  if (inet == OWLINK_INET_READ_PASS)
  {
    owlink_traffic_proven(m);
  }
  health = owlink_health_read(m, now);
  if (health == OWLINK_HEALTH_OK)
  {
    owlink_traffic_proven(m);
  }

  if (link.link == OWLINK_LINK_JOINING)
  {
    /* The driver rejoins by itself: a disconnect, not a failure. */
    (void)owlink_transition(m, OWLINK_EVENT_LINK_INTERRUPTED, OWLINK_REASON_LINK_LOST, 0,
                            0U);
  }
  else if (link.link == OWLINK_LINK_NO_IP)
  {
    /* The address went while the link stayed: DHCP renews by itself. */
    (void)owlink_transition(m, OWLINK_EVENT_LINK_INTERRUPTED, OWLINK_REASON_IP_LOST, 0,
                            0U);
  }
  else if (link.link == OWLINK_LINK_DOWN)
  {
    owlink_leave(m);
    owlink_fail(m, OWLINK_REASON_LINK_LOST, link.raw);
  }
  else if (link.link == OWLINK_LINK_FAILED)
  {
    owlink_leave(m);
    owlink_fail(m, owlink_radio_failed_reason(&link, false), link.raw);
  }
  else if (link.link == OWLINK_LINK_OFF)
  {
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, link.raw);
  }
  else if ((report == OWLINK_TRAFFIC_NO_TRAFFIC) || (health == OWLINK_HEALTH_LIMIT) ||
           (inet == OWLINK_INET_READ_LIMIT))
  {
    /* UP, but the application's check or a probe's limit saw no traffic: rejoin. */
    owlink_leave(m);
    owlink_fail(m, OWLINK_REASON_NO_TRAFFIC, 0);
  }
  else
  {
    owlink_step_up(m, now);
  }
}

static void owlink_step_recovering(owlink_t *m, uint64_t now)
{
  owlink_link_status_t link;

  owlink_radio_read(m, &link);
  owlink_radio_leaving_is_down(&link);
  if (link.link == OWLINK_LINK_DOWN)
  {
    owlink_leave(m);
    owlink_fail(m, OWLINK_REASON_LINK_LOST, link.raw);
  }
  else if (link.link == OWLINK_LINK_FAILED)
  {
    owlink_leave(m);
    owlink_fail(m, owlink_radio_failed_reason(&link, false), link.raw);
  }
  else if (link.link == OWLINK_LINK_OFF)
  {
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, link.raw);
  }
  else if (link.link == OWLINK_LINK_UP)
  {
    (void)owlink_transition(m, OWLINK_EVENT_CONNECTED, OWLINK_REASON_NONE, 0, 0U);
  }
  else if (owlink_in_state(m, now) >= m->cfg.recovery_timeout_ms)
  {
    owlink_leave(m);
    owlink_fail(m, OWLINK_REASON_RECOVERY_TIMEOUT, link.raw);
  }
  else
  {
    /* JOINING or NO_IP: the driver is still recovering. */
  }
}

static bool owlink_step_backoff(owlink_t *m, uint64_t now)
{
  owlink_link_status_t link;
  uint64_t elapsed = owlink_in_state(m, now);
  bool join_deferred = false;

  if (elapsed >= m->backoff_ms)
  {
    if (owlink_radio_restart_due(m))
    {
      m->port.radio_restart(m->port.ctx);
      (void)owlink_transition(m, OWLINK_EVENT_RADIO_RESTARTED, OWLINK_REASON_NONE, 0, 0U);
    }
    else
    {
      owlink_radio_read(m, &link);
      join_deferred = owlink_radio_join_waits(m, &link, elapsed - m->backoff_ms);
      if (link.link == OWLINK_LINK_OFF)
      {
        (void)owlink_transition(m, OWLINK_EVENT_INTERFACE_OFF, OWLINK_REASON_NONE, 0, 0U);
      }
      else if (join_deferred)
      {
        /* The previous association is still leaving: join at a later poll. */
      }
      else
      {
        owlink_join_or_scan(m, now);
      }
    }
  }

  return join_deferred;
}

/* A scan before the choice: the interface going off is a failure (no leave(): it is off), and
 * the round stays unscanned so the next choice scans again. A scan that ended, failed or timed
 * out leads to the join; only one that reported DONE counts for this round's choices. */
static void owlink_step_scanning(owlink_t *m, uint64_t now)
{
  owlink_link_status_t link;

  owlink_radio_read(m, &link);
  if (link.link == OWLINK_LINK_OFF)
  {
    owlink_fail(m, OWLINK_REASON_DRIVER_ERROR, link.raw);
  }
  else
  {
    owlink_scan_poll_t scan =
        owlink_scan_poll(m, owlink_in_state(m, now), m->cfg.scan_timeout_ms);

    if (scan == OWLINK_SCAN_DONE)
    {
      m->round_scan = OWLINK_ROUND_SCAN_DONE;
      owlink_begin_join(m, now);
    }
    else if (scan == OWLINK_SCAN_FAILED)
    {
      m->round_scan = OWLINK_ROUND_SCAN_UNUSED;
      owlink_begin_join(m, now);
    }
    else
    {
      /* Still scanning. */
    }
  }
}

/* The requests first, in this order: stop, start, a change of networks (@p run and @p change,
 * read in the poll's take); then the state's step. A change of networks is carried out in the
 * commit of STOPPED, STARTED or NETWORK_CHANGED (the latest request, also one made during this
 * poll's leave()), or here in IDLE without a start, under the lock, with no event (a failed
 * take leaves it pending for the next due poll). True unless a commit failed. */
static bool owlink_step(owlink_t *m, uint64_t now, bool run, bool change, bool *join_deferred)
{
  if (!run && (m->state != OWLINK_STATE_IDLE))
  {
    owlink_leave(m);
    (void)owlink_transition(m, OWLINK_EVENT_STOPPED, OWLINK_REASON_NONE, 0, 0U);
  }
  else if (run && (m->state == OWLINK_STATE_IDLE))
  {
    (void)owlink_transition(m, OWLINK_EVENT_STARTED, OWLINK_REASON_NONE, 0, 0U);
  }
  else if (change && (m->state != OWLINK_STATE_IDLE))
  {
    owlink_leave(m);
    (void)owlink_transition(m, OWLINK_EVENT_NETWORK_CHANGED, OWLINK_REASON_NONE, 0, 0U);
  }
  else
  {
    switch (m->state)
    {
    case OWLINK_STATE_STARTING:
      *join_deferred = owlink_step_starting(m, now);
      break;
    case OWLINK_STATE_JOINING:
      owlink_step_joining(m, now);
      break;
    case OWLINK_STATE_CONNECTED:
      owlink_step_connected(m, now);
      break;
    case OWLINK_STATE_RECOVERING:
      owlink_step_recovering(m, now);
      break;
    case OWLINK_STATE_BACKOFF:
      *join_deferred = owlink_step_backoff(m, now);
      break;
    case OWLINK_STATE_SCANNING:
      owlink_step_scanning(m, now);
      break;
    default:
      /* IDLE without a start: only a pending change of networks to make. */
      if (change && owlink_poller_lock(m))
      {
        owlink_swap_networks_locked(m);
        owlink_poller_unlock(m);
      }
      break;
    }
  }

  return !m->commit_pending;
}

/* The earliest of roaming's next deadline and the probes' (held while a roam scan runs) into
 * @p due; false when none has one. */
static bool owlink_connected_due(const owlink_t *m, uint64_t *due)
{
  uint64_t at = 0U;
  uint64_t next = 0U;
  bool found = false;

  if (owlink_roam_due(m, &at))
  {
    next = at;
    found = true;
  }
  if (!owlink_roam_scanning(m) && owlink_health_due(m, &at) && (!found || (at < next)))
  {
    next = at;
    found = true;
  }
  if (!owlink_roam_scanning(m) && owlink_inet_due(m, &at) && (!found || (at < next)))
  {
    next = at;
    found = true;
  }
  if (found)
  {
    *due = next;
  }

  return found;
}

/* Use the state's deadline unless this step deferred a join: then the leave deadline
 * applies instead. A newly entered BACKOFF may already be due. In JOINING after a roam, the
 * owed join's leave deadline, then the join's from its call. In CONNECTED, roaming's and the
 * probes' (owlink_connected_due()), at most OWLINK_INET_POLL_MS while an internet probe runs. */
static uint32_t owlink_next_wait(const owlink_t *m, uint64_t now, bool join_deferred)
{
  uint32_t wait = m->cfg.poll_period_ms;
  uint64_t timeout = 0U;
  bool timed = true;
  uint64_t elapsed;
  uint64_t due;

  elapsed = owlink_in_state(m, now);
  switch (m->state)
  {
  case OWLINK_STATE_STARTING:
    timeout = join_deferred ? m->cfg.leave_timeout_ms : m->cfg.start_timeout_ms;
    break;
  case OWLINK_STATE_JOINING:
    if (m->roam_join_owed)
    {
      timeout = m->cfg.leave_timeout_ms;
    }
    else
    {
      timeout = m->cfg.join_timeout_ms;
      elapsed = owlink_join_elapsed(m, now);
    }
    break;
  case OWLINK_STATE_RECOVERING:
    timeout = m->cfg.recovery_timeout_ms;
    break;
  case OWLINK_STATE_SCANNING:
    timeout = m->cfg.scan_timeout_ms;
    break;
  case OWLINK_STATE_BACKOFF:
    timeout = m->backoff_ms;
    if (join_deferred)
    {
      timeout += m->cfg.leave_timeout_ms;
    }
    break;
  default:
    timed = false;
    break;
  }

  if ((m->state == OWLINK_STATE_CONNECTED) && owlink_connected_due(m, &due))
  {
    if (now >= due)
    {
      wait = 0U;
    }
    else if ((due - now) < wait)
    {
      wait = (uint32_t)(due - now);
    }
    else
    {
      /* The poll period comes first. */
    }
  }
  else if (timed)
  {
    if (elapsed >= timeout)
    {
      wait = 0U;
    }
    else if ((timeout - elapsed) < wait)
    {
      wait = (uint32_t)(timeout - elapsed);
    }
    else
    {
      /* The poll period comes first. */
    }
  }
  if ((m->state == OWLINK_STATE_CONNECTED) && owlink_inet_probing(m) &&
      (wait > OWLINK_INET_POLL_MS))
  {
    wait = OWLINK_INET_POLL_MS; /* the port advances the probe at each read */
  }

  return wait;
}

/* The length of @p text, counting at most @p limit + 1 bytes: enough to tell a text over the
 * limit, without reading far past it (strnlen() isn't C99). */
static size_t owlink_text_len(const char *text, size_t limit)
{
  size_t n = 0U;

  while ((n <= limit) && (text[n] != '\0'))
  {
    n++;
  }

  return n;
}

/* An SSID of 1 to OWLINK_SSID_MAX_LEN bytes (else OWLINK_ERR_SSID), and no password or one of
 * at most OWLINK_PASSWORD_MAX_LEN bytes (else OWLINK_ERR_PASSWORD); a @p pin (NULL or all zero:
 * none) that isn't a group address (else OWLINK_ERR_BSSID). The checks that need no port. A
 * driver copies them into fixed fields: cyw43 copies the SSID into a 36-byte buffer unchecked. */
static owlink_result_t owlink_check_entry(const char *ssid, const char *password,
                                          const owlink_bssid_t *pin)
{
  owlink_result_t result = OWLINK_OK;
  bool pinned = (pin != NULL) && !owlink_bssid_is_zero(pin->addr);

  if ((ssid == NULL) || (ssid[0] == '\0') ||
      (owlink_text_len(ssid, OWLINK_SSID_MAX_LEN) > OWLINK_SSID_MAX_LEN))
  {
    result = OWLINK_ERR_SSID;
  }
  else if ((password != NULL) &&
           (owlink_text_len(password, OWLINK_PASSWORD_MAX_LEN) > OWLINK_PASSWORD_MAX_LEN))
  {
    result = OWLINK_ERR_PASSWORD;
  }
  else if (pinned && ((pin->addr[0] & 1U) != 0U))
  {
    result = OWLINK_ERR_BSSID;
  }
  else
  {
    /* Valid without a port. */
  }

  return result;
}

/* owlink_check_entry()'s checks, then a pin only on a port with join_bssid and no password only
 * on a @p port that can join an open network (else OWLINK_ERR_UNSUPPORTED). */
static owlink_result_t owlink_check_credentials(const owlink_port_t *port, const char *ssid,
                                                const char *password, const owlink_bssid_t *pin)
{
  owlink_result_t result = owlink_check_entry(ssid, password, pin);
  bool pinned = (pin != NULL) && !owlink_bssid_is_zero(pin->addr);

  if (result != OWLINK_OK)
  {
    /* The entry's own code. */
  }
  else if (pinned && (port->join_bssid == NULL))
  {
    result = OWLINK_ERR_UNSUPPORTED;
  }
  else if ((password == NULL) && port->no_open_networks)
  {
    result = OWLINK_ERR_UNSUPPORTED;
  }
  else
  {
    /* Valid credentials. */
  }

  return result;
}

/* A port (else OWLINK_ERR_NULL) with every required function, the optional scan functions
 * all or none, and each probe's pair both or none (else OWLINK_ERR_PORT). */
static owlink_result_t owlink_check_port(const owlink_port_t *port)
{
  owlink_result_t result = OWLINK_OK;

  if (port == NULL)
  {
    result = OWLINK_ERR_NULL;
  }
  else
  {
    bool scan_any = (port->scan_start != NULL) || (port->scan_poll != NULL) ||
                    (port->scan_entry != NULL);
    bool scan_all = (port->scan_start != NULL) && (port->scan_poll != NULL) &&
                    (port->scan_entry != NULL);
    bool probe_half = ((port->probe_start == NULL) != (port->probe_read == NULL)) ||
                      ((port->dns_start == NULL) != (port->dns_read == NULL)) ||
                      ((port->http_start == NULL) != (port->http_read == NULL));

    if ((port->join == NULL) || (port->leave == NULL) || (port->link_status == NULL) ||
        (port->radio_restart == NULL) || (port->now_ms == NULL) || (port->rand32 == NULL) ||
        (port->info == NULL) || (scan_any && !scan_all) || probe_half)
    {
      result = OWLINK_ERR_PORT;
    }
  }

  return result;
}

/* No zero period, timeout or backoff base, a base at most the maximum, a jitter of at most
 * 100 %, a known policy, roaming scope and internet probe kind, a scan timeout with a policy
 * that scans or with roaming on, with health or the internet probe on a timeout below the
 * period and at least one failure, with cooldowns on at least one failure, no positive
 * roam_rssi_dbm, whose trigger needs a check period, and with the internet probe on a valid
 * host (and for HTTP path, port and status) (else OWLINK_ERR_CONFIG). */
static owlink_result_t owlink_check_config(const owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_CONFIG;
  bool scans = (cfg->select == (uint8_t)OWLINK_SELECT_STRONGEST) ||
               (cfg->select == (uint8_t)OWLINK_SELECT_SEEN) || (cfg->roam_rssi_dbm != 0) ||
               (cfg->roam_scan_ms != 0U);
  bool health_ok = (cfg->health_period_ms == 0U) ||
                   ((cfg->health_timeout_ms != 0U) &&
                    (cfg->health_timeout_ms < cfg->health_period_ms) &&
                    (cfg->health_failures != 0U));
  bool roam_ok = (cfg->roam_rssi_dbm <= 0) &&
                 ((cfg->roam_rssi_dbm == 0) || (cfg->roam_check_ms != 0U)) &&
                 (cfg->roam_scope < (uint8_t)OWLINK_ROAM_COUNT);
  bool http = (cfg->inet_kind == (uint8_t)OWLINK_INET_HTTP);
  bool inet_ok = (cfg->inet_kind < (uint8_t)OWLINK_INET_COUNT) &&
                 ((cfg->inet_period_ms == 0U) ||
                  (owlink_inet_host_valid(cfg->inet_host, cfg->inet_kind) &&
                   (cfg->inet_timeout_ms != 0U) && (cfg->inet_timeout_ms < cfg->inet_period_ms) &&
                   (cfg->inet_failures != 0U) &&
                   (!http || (owlink_inet_path_valid(cfg->inet_path) && (cfg->inet_port != 0U) &&
                              (cfg->inet_status >= 100U) && (cfg->inet_status <= 599U)))));

  if ((cfg->poll_period_ms != 0U) && (cfg->start_timeout_ms != 0U) &&
      (cfg->join_timeout_ms != 0U) && (cfg->recovery_timeout_ms != 0U) &&
      (cfg->backoff_base_ms != 0U) && (cfg->backoff_base_ms <= cfg->backoff_max_ms) &&
      (cfg->jitter_pct <= 100U) && (cfg->select < (uint8_t)OWLINK_SELECT_COUNT) &&
      (!scans || (cfg->scan_timeout_ms != 0U)) && health_ok &&
      ((cfg->cooldown_ms == 0U) || (cfg->cooldown_failures != 0U)) && roam_ok && inet_ok)
  {
    result = OWLINK_OK;
  }

  return result;
}

/* A list (else OWLINK_ERR_NULL) of 1 to OWLINK_NETWORKS_MAX networks (else
 * OWLINK_ERR_NETWORKS), each with credentials owlink_init() accepts on @p port (else the
 * first bad entry's code). The count is checked before it is narrowed to the manager's
 * uint8_t. */
static owlink_result_t owlink_check_networks(const owlink_port_t *port,
                                             const owlink_network_t *networks,
                                             const owlink_bssid_t *bssids, size_t count)
{
  owlink_result_t result = OWLINK_OK;

  if (networks == NULL)
  {
    result = OWLINK_ERR_NULL;
  }
  else if ((count == 0U) || (count > OWLINK_NETWORKS_MAX))
  {
    result = OWLINK_ERR_NETWORKS;
  }
  else
  {
    size_t i = 0U;

    while ((result == OWLINK_OK) && (i < count))
    {
      result = owlink_check_credentials(port, networks[i].ssid, networks[i].password,
                                        (bssids != NULL) ? &bssids[i] : NULL);
      i++;
    }
  }

  return result;
}

/* A manager (else OWLINK_ERR_NULL) that owlink_init() prepared (else OWLINK_ERR_NOT_INIT). */
owlink_result_t owlink_check_manager(const owlink_t *m)
{
  owlink_result_t result = OWLINK_OK;

  if (m == NULL)
  {
    result = OWLINK_ERR_NULL;
  }
  else if (!m->initialised)
  {
    result = OWLINK_ERR_NOT_INIT;
  }
  else
  {
    /* Ready. */
  }

  return result;
}

/*---------------------------------------------------------------------------------------
 * API
 *-------------------------------------------------------------------------------------*/

/* The number of owlink_result_t codes, OWLINK_OK to OWLINK_ERR_STORAGE. */
#define OWLINK_RESULT_COUNT 17U

owlink_result_t owlink_config_defaults(owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (cfg != NULL)
  {
    cfg->poll_period_ms = OWLINK_DEFAULT_POLL_PERIOD_MS;
    cfg->start_timeout_ms = 5000U;
    cfg->join_timeout_ms = 20000U;
    cfg->recovery_timeout_ms = 20000U;
    cfg->backoff_base_ms = 1000U;
    cfg->backoff_max_ms = 30000U;
    cfg->jitter_pct = 50U;
    cfg->restart_after_failures = 5U;
    cfg->leave_timeout_ms = 300U;
    cfg->select = (uint8_t)OWLINK_SELECT_ORDER;
    cfg->prefer_last = false;
    cfg->scan_timeout_ms = 10000U;
    cfg->health_period_ms = 0U;
    cfg->health_timeout_ms = 5000U;
    cfg->health_failures = 2U;
    (void)memset(cfg->health_target, 0, sizeof(cfg->health_target));
    cfg->scan_bssid = false;
    cfg->cooldown_ms = 0U;
    cfg->cooldown_failures = 3U;
    cfg->roam_rssi_dbm = 0;
    cfg->roam_check_ms = 5000U;
    cfg->roam_scan_ms = 0U;
    cfg->roam_scan_min_ms = 60000U;
    cfg->roam_margin_db = 8U;
    cfg->roam_scope = (uint8_t)OWLINK_ROAM_SAME_SSID;
    cfg->inet_period_ms = 0U;
    cfg->inet_kind = (uint8_t)OWLINK_INET_DNS;
    cfg->inet_host = NULL;
    cfg->inet_path = NULL;
    cfg->inet_port = 80U;
    cfg->inet_status = 204U;
    (void)memset(cfg->inet_dns_server, 0, sizeof(cfg->inet_dns_server));
    cfg->inet_timeout_ms = 5000U;
    cfg->inet_failures = 2U;
    cfg->inet_rejoin = false;
    result = OWLINK_OK;
  }

  return result;
}

/* The common part of owlink_init() and owlink_init_networks(). It checks, in order: the
 * manager, the port, the configuration (@p cfg NULL: the defaults), health probes, scan_bssid,
 * roaming or the internet probe's kind on a port without them (OWLINK_ERR_UNSUPPORTED), then
 * owlink_init()'s network
 * @p single, or (@p single NULL) the list @p networks of @p count. *m is written only when
 * every check passed. */
static owlink_result_t owlink_init_manager(owlink_t *m, const owlink_port_t *port,
                                           const owlink_config_t *cfg,
                                           const owlink_network_t *single,
                                           const owlink_network_t *networks,
                                           const owlink_bssid_t *bssids, size_t count)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  owlink_config_t config;
  bool inet_missing;

  (void)owlink_config_defaults(&config);
  if (m != NULL)
  {
    result = owlink_check_port(port);
  }
  if ((result == OWLINK_OK) && (cfg != NULL))
  {
    config = *cfg;
    result = owlink_check_config(&config);
  }
  inet_missing = (result == OWLINK_OK) && (config.inet_period_ms != 0U) &&
                 (((config.inet_kind == (uint8_t)OWLINK_INET_HTTP) && (port->http_start == NULL)) ||
                  ((config.inet_kind == (uint8_t)OWLINK_INET_DNS) && (port->dns_start == NULL)));
  if ((result == OWLINK_OK) &&
      (((config.health_period_ms != 0U) && (port->probe_start == NULL)) ||
       (config.scan_bssid && (port->join_bssid == NULL)) ||
       (((config.roam_rssi_dbm != 0) || (config.roam_scan_ms != 0U)) &&
        ((port->scan_start == NULL) || (port->join_bssid == NULL))) ||
       inet_missing))
  {
    /* Health probes, scan_bssid, roaming or the internet probe the port can't do. */
    result = OWLINK_ERR_UNSUPPORTED;
  }
  if (result == OWLINK_OK)
  {
    if (single != NULL)
    {
      result = owlink_check_credentials(port, single->ssid, single->password, NULL);
    }
    else
    {
      result = owlink_check_networks(port, networks, bssids, count);
    }
  }

  if (result == OWLINK_OK)
  {
    (void)memset(m, 0, sizeof(*m));
    m->port = *port;
    m->cfg = config;
    if (single != NULL)
    {
      m->single = *single;
    }
    m->networks = networks;
    m->bssids = bssids;
    m->network_count = (uint8_t)count;
    owlink_select_slots_init(m); /* the memset left eight slots naming network 0 */
    m->state = OWLINK_STATE_IDLE;
    m->tick_ms = owlink_now(m); /* the clock starts at 0, in IDLE */
    m->initialised = true;
  }

  return result;
}

owlink_result_t owlink_init(owlink_t *m, const owlink_port_t *port,
                            const owlink_config_t *cfg, const char *ssid,
                            const char *password)
{
  owlink_network_t single;

  single.ssid = ssid;
  single.password = password;
  return owlink_init_manager(m, port, cfg, &single, NULL, NULL, 1U);
}

owlink_result_t owlink_init_networks(owlink_t *m, const owlink_port_t *port,
                                     const owlink_config_t *cfg, const owlink_network_t *networks,
                                     size_t count)
{
  return owlink_init_manager(m, port, cfg, NULL, networks, NULL, count);
}

owlink_result_t owlink_init_networks_bssid(owlink_t *m, const owlink_port_t *port,
                                           const owlink_config_t *cfg,
                                           const owlink_network_t *networks,
                                           const owlink_bssid_t *bssids, size_t count)
{
  return owlink_init_manager(m, port, cfg, NULL, networks, bssids, count);
}

/* Record a change of networks: @p single (owlink_set_network()) or the list @p networks of
 * @p count with its pins @p bssids (owlink_set_networks*()), validated. The last request wins. */
static owlink_result_t owlink_request_networks(owlink_t *m, const owlink_network_t *single,
                                               const owlink_network_t *networks,
                                               const owlink_bssid_t *bssids, uint8_t count)
{
  owlink_result_t result = owlink_take(m);

  if (result == OWLINK_OK)
  {
    if (single != NULL)
    {
      m->pending_single = *single;
    }
    m->pending_networks = networks;
    m->pending_bssids = bssids;
    m->pending_count = count;
    m->change_pending = true;
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: the request stands */
  }

  return result;
}

owlink_result_t owlink_set_network(owlink_t *m, const char *ssid, const char *password)
{
  owlink_result_t result = owlink_check_manager(m);
  owlink_network_t single;

  if (result == OWLINK_OK)
  {
    result = owlink_check_credentials(&m->port, ssid, password, NULL);
  }
  if (result == OWLINK_OK)
  {
    single.ssid = ssid;
    single.password = password;
    result = owlink_request_networks(m, &single, NULL, NULL, 1U);
  }

  return result;
}

owlink_result_t owlink_set_networks(owlink_t *m, const owlink_network_t *networks, size_t count)
{
  return owlink_set_networks_bssid(m, networks, NULL, count);
}

owlink_result_t owlink_set_networks_bssid(owlink_t *m, const owlink_network_t *networks,
                                          const owlink_bssid_t *bssids, size_t count)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result == OWLINK_OK)
  {
    result = owlink_check_networks(&m->port, networks, bssids, count);
  }
  if (result == OWLINK_OK)
  {
    result = owlink_request_networks(m, NULL, networks, bssids, (uint8_t)count);
  }

  return result;
}

owlink_result_t owlink_set_event_cb(owlink_t *m, owlink_event_cb_t cb, void *user)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result == OWLINK_OK)
  {
    result = owlink_take(m);
  }
  if (result == OWLINK_OK)
  {
    m->event_cb = cb;
    m->event_user = user;
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: the callback is set */
  }

  return result;
}

owlink_result_t owlink_set_lock(owlink_t *m, owlink_lock_fn_t fn, void *arg)
{
  owlink_result_t result = owlink_check_manager(m);

  /* A setup call, before other tasks use the manager: it takes no lock of its own. The new
   * hook is tried once (a take, then a give): one that fails here would leave a manager that
   * silently does nothing, so it isn't kept, and the old setting stays (OWLINK_ERR_LOCK for
   * either failure; after a failed give the hook's own lock may still be held). */
  if (result != OWLINK_OK)
  {
    /* NULL or not initialised: nothing changes. */
  }
  else if (fn == NULL)
  {
    m->lock_fn = NULL;
    m->lock_arg = NULL;
  }
  else if (!fn(arg, true))
  {
    result = OWLINK_ERR_LOCK; /* the trial take failed: not kept */
  }
  else if (!fn(arg, false))
  {
    result = OWLINK_ERR_LOCK; /* the trial give failed: not kept */
  }
  else
  {
    m->lock_fn = fn;
    m->lock_arg = arg;
  }

  return result;
}

owlink_result_t owlink_start(owlink_t *m)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result == OWLINK_OK)
  {
    result = owlink_take(m);
  }
  if (result == OWLINK_OK)
  {
    m->run_requested = true;
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: the request stands */
  }

  return result;
}

owlink_result_t owlink_stop(owlink_t *m)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result == OWLINK_OK)
  {
    result = owlink_take(m);
  }
  if (result == OWLINK_OK)
  {
    m->run_requested = false;
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: the request stands */
  }

  return result;
}

owlink_result_t owlink_wake(owlink_t *m)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result == OWLINK_OK)
  {
    result = owlink_take(m);
  }
  if (result == OWLINK_OK)
  {
    m->wake_requested = true;
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: the request stands */
  }

  return result;
}

uint32_t owlink_poll(owlink_t *m)
{
  uint32_t wait = OWLINK_DEFAULT_POLL_PERIOD_MS; /* a NULL or uninitialised manager */

  if ((m != NULL) && m->initialised)
  {
    uint32_t tick;
    bool woken = false;
    bool read = false;
    bool run = false;
    bool change = false;
    bool join_deferred = false;
    bool done = false;
    bool due;

    /* One take: the wake flag and the requests, and the clock stored up to a reading made
     * just before it. The time that decides is read after it: the take can block, and
     * now_ms() is a port call, never made with the lock held. While a commit is pending only
     * that commit is retried and the take isn't made; when the take fails the flag reads as
     * not woken and stays set. */
    if (!m->commit_pending)
    {
      uint32_t before = owlink_now(m);

      read = owlink_poller_lock(m);
      if (read)
      {
        woken = m->wake_requested;
        m->wake_requested = false;
        (void)owlink_clock_locked(m, before);
        run = m->run_requested;
        change = m->change_pending;
        owlink_poller_unlock(m);
      }
    }
    tick = owlink_now(m);
    due = !m->polled || woken || (owlink_since(tick, m->poll_ms) >= m->wait_ms);

    if (!due)
    {
      wait = m->wait_ms - owlink_since(tick, m->poll_ms);
    }
    else
    {
      if (m->commit_pending)
      {
        done = owlink_retry_commit(m);
      }
      else if (read)
      {
        done = owlink_step(m, owlink_clock_now(m, tick), run, change, &join_deferred);
      }
      else
      {
        /* The take failed: no step this poll. */
      }
      /* Measured after the step: a port call may have taken a while. A poll the lock cut
       * short waits a poll period (the state's own next wait may be 0 by now). */
      tick = owlink_now(m);
      wait = done ? owlink_next_wait(m, owlink_clock_now(m, tick), join_deferred)
                  : m->cfg.poll_period_ms;
      m->polled = true;
      m->poll_ms = tick;
      m->wait_ms = wait;
    }
  }

  return wait;
}

owlink_result_t owlink_get_status(const owlink_t *m, owlink_status_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  uint32_t tick_ms;
  uint64_t clock_ms;
  uint64_t state_ms;
  uint64_t failure_ms;
  uint32_t backoff_ms;
  uint64_t now;
  uint64_t elapsed;

  if (out != NULL)
  {
    /* Zeroed first: a call that fails before the lock leaves it so (network_count 0). */
    (void)memset(out, 0, sizeof(*out));
    result = owlink_check_manager(m);
    if (result == OWLINK_OK)
    {
      result = owlink_take(m);
    }
    if (result == OWLINK_OK)
    {
      uint64_t cooling_until[OWLINK_COOLDOWN_SLOTS];
      uint8_t s;

      out->state = m->state;
      out->has_failure = m->has_failure;
      out->last_reason = m->last_reason;
      out->last_raw = m->last_raw;
      out->counters = m->counters;
      owlink_copy_ssid(out->ssid, owlink_network(m, m->network_index)->ssid);
      out->network = m->network_index;
      out->network_count = m->network_count;
      if (m->has_failure_network)
      {
        owlink_copy_ssid(out->failure_ssid, owlink_network(m, m->failure_network)->ssid);
      }
      out->network_change_pending = m->change_pending;
      out->connection = (m->state == OWLINK_STATE_CONNECTED) ? m->connection : 0U;
      out->health_on = (m->cfg.health_period_ms != 0U);
      out->cooldown_on = (m->cfg.cooldown_ms != 0U);
      out->history_capacity = m->history_capacity;
      out->history_count = m->history_count;
      out->roam_on = owlink_roam_on(m);
      out->inet_on = owlink_inet_on(m);
      out->inet_state = m->inet_state;
      out->inet_code = m->inet_code;
      for (s = 0U; s < OWLINK_COOLDOWN_SLOTS; s++)
      {
        cooling_until[s] = m->cooldown[s].cooling ? m->cooldown[s].until_ms : 0U;
      }
      tick_ms = m->tick_ms;
      clock_ms = m->clock_ms;
      state_ms = m->state_ms;
      failure_ms = m->failure_ms;
      backoff_ms = m->backoff_ms;
      result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: the copy is made, filled below */

      /* The clock now, from the copy: now_ms() is read after it, so the clock is never
       * earlier than the stamps it is compared with. */
      now = clock_ms + (uint64_t)owlink_since(owlink_now(m), tick_ms);
      elapsed = now - state_ms;
      out->time_in_state_ms = elapsed;
      out->failure_age_ms = out->has_failure ? (now - failure_ms) : 0U;
      if (out->state == OWLINK_STATE_BACKOFF)
      {
        out->next_retry_ms = (elapsed >= backoff_ms) ? 0U : (uint32_t)(backoff_ms - elapsed);
      }
      for (s = 0U; s < OWLINK_COOLDOWN_SLOTS; s++)
      {
        if (cooling_until[s] > now)
        {
          out->networks_cooling++;
        }
      }
    }
  }

  return result;
}

owlink_result_t owlink_get_info(const owlink_t *m, owlink_info_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
    result = owlink_check_manager(m);
    if (result == OWLINK_OK)
    {
      m->port.info(m->port.ctx, out);
    }
  }

  return result;
}

owlink_result_t owlink_get_network_state(const owlink_t *m, size_t index,
                                         owlink_network_state_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
    result = owlink_check_manager(m);
    if (result == OWLINK_OK)
    {
      result = owlink_take(m);
    }
    if (result == OWLINK_OK)
    {
      /* The slot and the clock copied under the lock (the list can change, so the index is
       * checked here); the time left worked out after the give, as owlink_get_status() does. */
      bool in_list = index < (size_t)m->network_count;
      owlink_cooldown_slot_t slot;
      uint32_t tick_ms = m->tick_ms;
      uint64_t clock_ms = m->clock_ms;

      (void)memset(&slot, 0, sizeof(slot));
      if (in_list)
      {
        uint8_t s = owlink_select_slot_of(m->cooldown, (uint8_t)index);

        if (s < OWLINK_COOLDOWN_SLOTS)
        {
          slot = m->cooldown[s];
        }
      }
      else
      {
        result = OWLINK_ERR_NO_ENTRY;
      }
      result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: filled below when in the list */

      if (in_list)
      {
        uint64_t now = clock_ms + (uint64_t)owlink_since(owlink_now(m), tick_ms);

        out->failures = slot.failures;
        out->cooling = slot.cooling && (slot.until_ms > now);
        if (out->cooling)
        {
          uint64_t left = slot.until_ms - now;

          out->cooldown_left_ms = (left > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)left;
        }
      }
    }
  }

  return result;
}

bool owlink_is_connected(const owlink_t *m)
{
  bool connected = false;

  if ((m != NULL) && m->initialised)
  {
    if (owlink_lock(m))
    {
      connected = (m->state == OWLINK_STATE_CONNECTED);
      (void)owlink_unlock(m);
    }
  }

  return connected;
}

/* Record a traffic report about @p connection, only while CONNECTED (else
 * OWLINK_ERR_NOT_CONNECTED) with it current (else OWLINK_ERR_STALE). */
static owlink_result_t owlink_report_traffic(owlink_t *m, uint32_t connection, uint8_t kind)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result == OWLINK_OK)
  {
    result = owlink_take(m);
  }
  if (result == OWLINK_OK)
  {
    if (m->state != OWLINK_STATE_CONNECTED)
    {
      result = OWLINK_ERR_NOT_CONNECTED;
    }
    else if (connection != m->connection)
    {
      result = OWLINK_ERR_STALE;
    }
    else
    {
      m->traffic_report = kind;
      m->traffic_report_on = connection;
    }
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: a report made stands */
  }

  return result;
}

owlink_result_t owlink_report_no_traffic(owlink_t *m, uint32_t connection)
{
  return owlink_report_traffic(m, connection, OWLINK_TRAFFIC_NO_TRAFFIC);
}

owlink_result_t owlink_report_traffic_ok(owlink_t *m, uint32_t connection)
{
  return owlink_report_traffic(m, connection, OWLINK_TRAFFIC_OK);
}

owlink_result_t owlink_config_check(const owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (cfg != NULL)
  {
    result = owlink_check_config(cfg);
  }

  return result;
}

owlink_result_t owlink_networks_check(const owlink_network_t *networks,
                                      const owlink_bssid_t *bssids, size_t count)
{
  owlink_result_t result = OWLINK_OK;

  if (networks == NULL)
  {
    result = OWLINK_ERR_NULL;
  }
  else if ((count == 0U) || (count > OWLINK_NETWORKS_MAX))
  {
    result = OWLINK_ERR_NETWORKS;
  }
  else
  {
    size_t i = 0U;

    while ((result == OWLINK_OK) && (i < count))
    {
      result = owlink_check_entry(networks[i].ssid, networks[i].password,
                                  (bssids != NULL) ? &bssids[i] : NULL);
      i++;
    }
  }

  return result;
}

const char *owlink_result_name(owlink_result_t result)
{
  static const char *const names[OWLINK_RESULT_COUNT] = {
      "OK", "ERR_NULL", "ERR_NOT_INIT", "ERR_SSID", "ERR_PASSWORD",
      "ERR_NETWORKS", "ERR_CONFIG", "ERR_PORT", "ERR_LOCK", "ERR_UNLOCK",
      "ERR_NOT_CONNECTED", "ERR_STALE", "ERR_UNSUPPORTED", "ERR_PLATFORM", "ERR_NO_ENTRY",
      "ERR_BSSID", "ERR_STORAGE"};
  const char *name = "?";

  /* Compared unsigned: a negative value (MSVC's enums are signed) is out of range too. */
  if ((unsigned int)result < OWLINK_RESULT_COUNT)
  {
    name = names[(unsigned int)result];
  }

  return name;
}

const char *owlink_state_name(owlink_state_t state)
{
  static const char *const names[OWLINK_STATE_COUNT] = {
      "IDLE", "STARTING", "JOINING", "CONNECTED", "RECOVERING", "BACKOFF", "SCANNING"};
  const char *name = "?";

  if ((unsigned int)state < (unsigned int)OWLINK_STATE_COUNT) /* a negative value too */
  {
    name = names[(unsigned int)state];
  }

  return name;
}

const char *owlink_reason_name(owlink_reason_t reason)
{
  static const char *const names[OWLINK_REASON_COUNT] = {
      "NONE", "AUTH_FAILED", "AP_NOT_FOUND", "ASSOC_FAILED",
      "CONNECT_FAILED", "DHCP_TIMEOUT", "JOIN_TIMEOUT", "LINK_LOST",
      "IP_LOST", "RECOVERY_TIMEOUT", "DRIVER_ERROR", "NO_TRAFFIC", "ROAMING"};
  const char *name = "?";

  if ((unsigned int)reason < (unsigned int)OWLINK_REASON_COUNT) /* a negative value too */
  {
    name = names[(unsigned int)reason];
  }

  return name;
}

const char *owlink_event_name(owlink_event_id_t id)
{
  static const char *const names[OWLINK_EVENT_COUNT] = {
      "STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED",
      "FAILED", "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED",
      "NETWORK_CHANGED", "SCANNING", "INTERNET_UP", "INTERNET_DOWN"};
  const char *name = "?";

  if ((unsigned int)id < (unsigned int)OWLINK_EVENT_COUNT) /* a negative value too */
  {
    name = names[(unsigned int)id];
  }

  return name;
}
