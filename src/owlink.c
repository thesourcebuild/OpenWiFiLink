/**
 * @file wifi_conn_mgr.c
 * @brief Wi-Fi connectivity manager: the state machine (see README.md for the transition
 *        table this file implements row by row).
 *
 * Only wifi_conn_mgr_poll() changes the state, so the poller reads its own fields without
 * the lock; every write the other functions can see is made under it. The lock is never
 * held across a port call or the event callback.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>
#include "wifi_conn_mgr.h"

/* The backoff exponent stops growing here; the delay is capped at backoff_max_ms long
 * before, so this only bounds the doubling loop. */
#define WIFI_CONN_MGR_BACKOFF_N_MAX 31U

/*---------------------------------------------------------------------------------------
 * Helpers
 *-------------------------------------------------------------------------------------*/

static void mgr_lock(const wifi_conn_mgr_t *m)
{
  if (m->port.lock != NULL)
  {
    m->port.lock(m->port.ctx);
  }
}

static void mgr_unlock(const wifi_conn_mgr_t *m)
{
  if (m->port.unlock != NULL)
  {
    m->port.unlock(m->port.ctx);
  }
}

static uint32_t mgr_now(const wifi_conn_mgr_t *m)
{
  return m->port.now_ms(m->port.ctx);
}

/* Milliseconds from the now_ms() reading @p then to @p now, across the 2^32 wrap. Every
 * caller reads @p now after @p then. */
static uint32_t mgr_since(uint32_t now, uint32_t then)
{
  return (uint32_t)(now - then);
}

/* Bring the manager's clock up to the now_ms() reading @p tick and return it. The clock
 * adds up the differences between readings, so it runs on past the 2^32 wrap of now_ms()
 * (49.7 days): a state can last any time. The poller reads now_ms() at least once per poll
 * period, far more often than the wrap. The caller holds the lock (wifi_conn_mgr_get_status()
 * reads the clock). */
static uint64_t mgr_clock_locked(wifi_conn_mgr_t *m, uint32_t tick)
{
  m->clock_ms += (uint64_t)mgr_since(tick, m->tick_ms);
  m->tick_ms = tick;
  return m->clock_ms;
}

static uint64_t mgr_clock(wifi_conn_mgr_t *m, uint32_t tick)
{
  uint64_t now;

  mgr_lock(m);
  now = mgr_clock_locked(m, tick);
  mgr_unlock(m);

  return now;
}

/* Milliseconds in the current state at clock @p now. */
static uint64_t mgr_in_state(const wifi_conn_mgr_t *m, uint64_t now)
{
  return now - m->state_ms;
}

/* Failures a radio restart can help with; the others never escalate. */
static bool mgr_reason_is_restartable(wifi_conn_mgr_reason_t reason)
{
  bool restartable;

  switch (reason)
  {
  case WIFI_CONN_MGR_REASON_JOIN_TIMEOUT:
  case WIFI_CONN_MGR_REASON_ASSOC_FAILED:
  case WIFI_CONN_MGR_REASON_DHCP_TIMEOUT:
  case WIFI_CONN_MGR_REASON_RECOVERY_TIMEOUT:
  case WIFI_CONN_MGR_REASON_DRIVER_ERROR:
    restartable = true;
    break;
  default:
    restartable = false;
    break;
  }

  return restartable;
}

/* The reason a FAILED link reading stands for. A drop reported before a join finished is
 * an unclassified join failure (no link existed yet); a reading without a usable reason is
 * read the same way while joining, and as a lost link otherwise. */
static wifi_conn_mgr_reason_t mgr_failed_reason(const wifi_conn_mgr_link_status_t *link,
                                                bool joining)
{
  wifi_conn_mgr_reason_t reason = link->reason;

  if ((reason == WIFI_CONN_MGR_REASON_NONE) || (reason >= WIFI_CONN_MGR_REASON_COUNT))
  {
    reason = joining ? WIFI_CONN_MGR_REASON_CONNECT_FAILED : WIFI_CONN_MGR_REASON_LINK_LOST;
  }
  else if (joining && (reason == WIFI_CONN_MGR_REASON_LINK_LOST))
  {
    reason = WIFI_CONN_MGR_REASON_CONNECT_FAILED;
  }
  else
  {
    /* A reason as the port reported it. */
  }

  return reason;
}

/* The reason a join that timed out ends with: associated without an address is a DHCP
 * timeout; a failure the platform still shows (a JOINING reading's reason) is the attempt's
 * result; otherwise nothing associated in time. */
static wifi_conn_mgr_reason_t mgr_join_timeout_reason(const wifi_conn_mgr_link_status_t *link)
{
  wifi_conn_mgr_reason_t reason = WIFI_CONN_MGR_REASON_JOIN_TIMEOUT;

  if (link->link == WIFI_CONN_MGR_LINK_NO_IP)
  {
    reason = WIFI_CONN_MGR_REASON_DHCP_TIMEOUT;
  }
  else if (link->reason != WIFI_CONN_MGR_REASON_NONE)
  {
    reason = mgr_failed_reason(link, true);
  }
  else
  {
    /* Nothing associated in time. */
  }

  return reason;
}

static void mgr_read_link(const wifi_conn_mgr_t *m, wifi_conn_mgr_link_status_t *link)
{
  link->link = WIFI_CONN_MGR_LINK_DOWN;
  link->reason = WIFI_CONN_MGR_REASON_NONE;
  link->raw = 0;
  m->port.link_status(m->port.ctx, link);
}

/* The state an event enters. */
static wifi_conn_mgr_state_t mgr_event_state(wifi_conn_mgr_event_id_t id)
{
  wifi_conn_mgr_state_t state;

  switch (id)
  {
  case WIFI_CONN_MGR_EVENT_STARTED:
  case WIFI_CONN_MGR_EVENT_RADIO_RESTARTED:
  case WIFI_CONN_MGR_EVENT_INTERFACE_OFF:
    state = WIFI_CONN_MGR_STATE_STARTING;
    break;
  case WIFI_CONN_MGR_EVENT_JOINING:
    state = WIFI_CONN_MGR_STATE_JOINING;
    break;
  case WIFI_CONN_MGR_EVENT_CONNECTED:
    state = WIFI_CONN_MGR_STATE_CONNECTED;
    break;
  case WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED:
    state = WIFI_CONN_MGR_STATE_RECOVERING;
    break;
  case WIFI_CONN_MGR_EVENT_FAILED:
    state = WIFI_CONN_MGR_STATE_BACKOFF;
    break;
  case WIFI_CONN_MGR_EVENT_STOPPED:
  default:
    /* DISCONNECTED never enters a state: mgr_transition() raises it on its own. */
    state = WIFI_CONN_MGR_STATE_IDLE;
    break;
  }

  return state;
}

/* The bookkeeping of event @p id at clock @p now, leaving state @p from. The caller holds the
 * lock and changes the state in the same locked section, so wifi_conn_mgr_get_status() never
 * sees the one without the other. */
static void mgr_account_locked(wifi_conn_mgr_t *m, wifi_conn_mgr_state_t from,
                               wifi_conn_mgr_event_id_t id, wifi_conn_mgr_reason_t reason,
                               int32_t raw, uint32_t retry_ms, uint64_t now)
{
  if (from == WIFI_CONN_MGR_STATE_CONNECTED)
  {
    m->counters.disconnects++;
  }

  switch (id)
  {
  case WIFI_CONN_MGR_EVENT_JOINING:
    m->counters.join_attempts++;
    break;
  case WIFI_CONN_MGR_EVENT_CONNECTED:
    /* Connected: the backoff and the escalation start over. */
    m->backoff_n = 0U;
    m->restartable_failures = 0U;
    m->counters.has_connected = true;
    m->counters.last_connect_ms = now;
    if (from == WIFI_CONN_MGR_STATE_JOINING)
    {
      m->counters.join_successes++;
    }
    break;
  case WIFI_CONN_MGR_EVENT_FAILED:
    /* A failure: back off, and count it towards escalation when a restart can help. */
    m->backoff_ms = retry_ms;
    if (m->backoff_n < WIFI_CONN_MGR_BACKOFF_N_MAX)
    {
      m->backoff_n++;
    }
    if (mgr_reason_is_restartable(reason) && (m->restartable_failures < UINT8_MAX))
    {
      m->restartable_failures++;
    }
    m->has_failure = true;
    m->last_reason = reason;
    m->last_raw = raw;
    m->failure_ms = now;
    m->counters.failures++;
    m->counters.failures_by_reason[reason]++;
    break;
  case WIFI_CONN_MGR_EVENT_RADIO_RESTARTED:
    m->counters.radio_restarts++;
    m->restartable_failures = 0U;
    break;
  case WIFI_CONN_MGR_EVENT_STOPPED:
    /* Stopped: the next start() begins with a fresh backoff and escalation count. */
    m->backoff_n = 0U;
    m->restartable_failures = 0U;
    break;
  default:
    /* STARTED, LINK_INTERRUPTED, INTERFACE_OFF: the state change only. */
    break;
  }
}

/* Raise event @p id and enter the state it stands for; the caller has already made the
 * transition's port call. @p reason, @p raw and @p retry_ms as wifi_conn_mgr_event_t
 * describes them (NONE / 0 where they don't apply). Leaving CONNECTED raises DISCONNECTED
 * first, with the same reason and raw. */
static void mgr_transition(wifi_conn_mgr_t *m, wifi_conn_mgr_event_id_t id,
                           wifi_conn_mgr_reason_t reason, int32_t raw, uint32_t retry_ms)
{
  wifi_conn_mgr_state_t from = m->state;
  uint32_t tick = mgr_now(m);
  uint64_t now;
  wifi_conn_mgr_event_t event;
  wifi_conn_mgr_event_cb_t cb;
  void *user;

  mgr_lock(m);
  now = mgr_clock_locked(m, tick);
  m->state = mgr_event_state(id);
  m->state_ms = now;
  mgr_account_locked(m, from, id, reason, raw, retry_ms, now);
  cb = m->event_cb;
  user = m->event_user;
  mgr_unlock(m);

  if (cb != NULL)
  {
    if (from == WIFI_CONN_MGR_STATE_CONNECTED)
    {
      /* The edge first, then what happened. */
      event.id = WIFI_CONN_MGR_EVENT_DISCONNECTED;
      event.reason = reason;
      event.raw = raw;
      event.retry_ms = 0U;
      cb(user, &event);
    }
    event.id = id;
    event.reason = reason;
    event.raw = raw;
    event.retry_ms = retry_ms;
    cb(user, &event);
  }
}

/* The next backoff delay: nominal = min(max, base << n), drawn from nominal +/- jitter. */
static uint32_t mgr_backoff_delay(const wifi_conn_mgr_t *m)
{
  uint32_t nominal = m->cfg.backoff_base_ms;
  uint32_t half_max = m->cfg.backoff_max_ms / 2U;
  uint8_t i = 0U;
  uint32_t span;
  uint64_t delay;

  while ((i < m->backoff_n) && (nominal < m->cfg.backoff_max_ms))
  {
    nominal = (nominal > half_max) ? m->cfg.backoff_max_ms : (nominal * 2U);
    i++;
  }

  span = (uint32_t)(((uint64_t)nominal * (uint64_t)m->cfg.jitter_pct) / 100U);
  delay = ((uint64_t)nominal - (uint64_t)span) +
          ((uint64_t)m->port.rand32(m->port.ctx) % (((uint64_t)span * 2U) + 1U));
  if (delay > (uint64_t)UINT32_MAX)
  {
    delay = (uint64_t)UINT32_MAX;
  }

  return (uint32_t)delay;
}

/* A failure: back off (mgr_account_locked() records it). The caller has already called
 * leave() where the transition table says so. */
static void mgr_fail(wifi_conn_mgr_t *m, wifi_conn_mgr_reason_t reason, int32_t raw)
{
  mgr_transition(m, WIFI_CONN_MGR_EVENT_FAILED, reason, raw, mgr_backoff_delay(m));
}

static void mgr_leave(const wifi_conn_mgr_t *m)
{
  m->port.leave(m->port.ctx);
}

/* Start a join and enter JOINING; a join that could not start is a driver error. */
static void mgr_begin_join(wifi_conn_mgr_t *m)
{
  bool started = m->port.join(m->port.ctx, m->ssid, m->password);

  mgr_transition(m, WIFI_CONN_MGR_EVENT_JOINING, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  if (!started)
  {
    mgr_leave(m);
    mgr_fail(m, WIFI_CONN_MGR_REASON_DRIVER_ERROR, 0);
  }
}

/*---------------------------------------------------------------------------------------
 * One step per state (the transition table, first matching row wins)
 *-------------------------------------------------------------------------------------*/

static void mgr_step_starting(wifi_conn_mgr_t *m, uint64_t now)
{
  wifi_conn_mgr_link_status_t link;

  mgr_read_link(m, &link);
  if (link.link != WIFI_CONN_MGR_LINK_OFF)
  {
    mgr_begin_join(m);
  }
  else if (mgr_in_state(m, now) >= m->cfg.start_timeout_ms)
  {
    mgr_fail(m, WIFI_CONN_MGR_REASON_DRIVER_ERROR, link.raw);
  }
  else
  {
    /* Waiting for the interface. */
  }
}

static void mgr_step_joining(wifi_conn_mgr_t *m, uint64_t now)
{
  wifi_conn_mgr_link_status_t link;

  mgr_read_link(m, &link);
  if (link.link == WIFI_CONN_MGR_LINK_UP)
  {
    mgr_transition(m, WIFI_CONN_MGR_EVENT_CONNECTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_FAILED)
  {
    mgr_leave(m);
    mgr_fail(m, mgr_failed_reason(&link, true), link.raw);
  }
  else if (mgr_in_state(m, now) >= m->cfg.join_timeout_ms)
  {
    mgr_leave(m);
    mgr_fail(m, mgr_join_timeout_reason(&link), link.raw);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_OFF)
  {
    mgr_fail(m, WIFI_CONN_MGR_REASON_DRIVER_ERROR, link.raw);
  }
  else
  {
    /* DOWN (no progress yet), JOINING or NO_IP: still in progress. */
  }
}

static void mgr_step_connected(wifi_conn_mgr_t *m)
{
  wifi_conn_mgr_link_status_t link;

  mgr_read_link(m, &link);
  if (link.link == WIFI_CONN_MGR_LINK_JOINING)
  {
    /* The driver rejoins by itself: a disconnect, not a failure. */
    mgr_transition(m, WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED, WIFI_CONN_MGR_REASON_LINK_LOST, 0,
                   0U);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_NO_IP)
  {
    /* The address went while the link stayed: DHCP renews by itself. */
    mgr_transition(m, WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED, WIFI_CONN_MGR_REASON_IP_LOST, 0,
                   0U);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_DOWN)
  {
    mgr_leave(m);
    mgr_fail(m, WIFI_CONN_MGR_REASON_LINK_LOST, link.raw);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_FAILED)
  {
    mgr_leave(m);
    mgr_fail(m, mgr_failed_reason(&link, false), link.raw);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_OFF)
  {
    mgr_fail(m, WIFI_CONN_MGR_REASON_DRIVER_ERROR, link.raw);
  }
  else
  {
    /* UP. */
  }
}

static void mgr_step_recovering(wifi_conn_mgr_t *m, uint64_t now)
{
  wifi_conn_mgr_link_status_t link;

  mgr_read_link(m, &link);
  if (link.link == WIFI_CONN_MGR_LINK_DOWN)
  {
    mgr_leave(m);
    mgr_fail(m, WIFI_CONN_MGR_REASON_LINK_LOST, link.raw);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_FAILED)
  {
    mgr_leave(m);
    mgr_fail(m, mgr_failed_reason(&link, false), link.raw);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_OFF)
  {
    mgr_fail(m, WIFI_CONN_MGR_REASON_DRIVER_ERROR, link.raw);
  }
  else if (link.link == WIFI_CONN_MGR_LINK_UP)
  {
    mgr_transition(m, WIFI_CONN_MGR_EVENT_CONNECTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  }
  else if (mgr_in_state(m, now) >= m->cfg.recovery_timeout_ms)
  {
    mgr_leave(m);
    mgr_fail(m, WIFI_CONN_MGR_REASON_RECOVERY_TIMEOUT, link.raw);
  }
  else
  {
    /* JOINING or NO_IP: the driver is still recovering. */
  }
}

static void mgr_step_backoff(wifi_conn_mgr_t *m, uint64_t now)
{
  wifi_conn_mgr_link_status_t link;

  if (mgr_in_state(m, now) >= m->backoff_ms)
  {
    if ((m->cfg.restart_after_failures != 0U) &&
        (m->restartable_failures >= m->cfg.restart_after_failures))
    {
      m->port.radio_restart(m->port.ctx);
      mgr_transition(m, WIFI_CONN_MGR_EVENT_RADIO_RESTARTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
    }
    else
    {
      mgr_read_link(m, &link);
      if (link.link == WIFI_CONN_MGR_LINK_OFF)
      {
        mgr_transition(m, WIFI_CONN_MGR_EVENT_INTERFACE_OFF, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
      }
      else
      {
        mgr_begin_join(m);
      }
    }
  }
}

static void mgr_step(wifi_conn_mgr_t *m, uint64_t now)
{
  bool run;

  mgr_lock(m);
  run = m->run_requested;
  mgr_unlock(m);

  if (!run && (m->state != WIFI_CONN_MGR_STATE_IDLE))
  {
    mgr_leave(m);
    mgr_transition(m, WIFI_CONN_MGR_EVENT_STOPPED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  }
  else if (run && (m->state == WIFI_CONN_MGR_STATE_IDLE))
  {
    mgr_transition(m, WIFI_CONN_MGR_EVENT_STARTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  }
  else
  {
    switch (m->state)
    {
    case WIFI_CONN_MGR_STATE_STARTING:
      mgr_step_starting(m, now);
      break;
    case WIFI_CONN_MGR_STATE_JOINING:
      mgr_step_joining(m, now);
      break;
    case WIFI_CONN_MGR_STATE_CONNECTED:
      mgr_step_connected(m);
      break;
    case WIFI_CONN_MGR_STATE_RECOVERING:
      mgr_step_recovering(m, now);
      break;
    case WIFI_CONN_MGR_STATE_BACKOFF:
      mgr_step_backoff(m, now);
      break;
    default:
      /* IDLE: nothing to do until a start request. */
      break;
    }
  }
}

/* Time until the next due poll: the poll period, or less when the state's timer ends
 * sooner. */
static uint32_t mgr_next_wait(const wifi_conn_mgr_t *m, uint64_t now)
{
  uint32_t wait = m->cfg.poll_period_ms;
  uint32_t timeout = 0U;
  bool timed = true;
  uint64_t elapsed;

  switch (m->state)
  {
  case WIFI_CONN_MGR_STATE_STARTING:
    timeout = m->cfg.start_timeout_ms;
    break;
  case WIFI_CONN_MGR_STATE_JOINING:
    timeout = m->cfg.join_timeout_ms;
    break;
  case WIFI_CONN_MGR_STATE_RECOVERING:
    timeout = m->cfg.recovery_timeout_ms;
    break;
  case WIFI_CONN_MGR_STATE_BACKOFF:
    timeout = m->backoff_ms;
    break;
  default:
    timed = false;
    break;
  }

  if (timed)
  {
    elapsed = mgr_in_state(m, now);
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

  return wait;
}

static bool mgr_port_is_valid(const wifi_conn_mgr_port_t *port)
{
  return (port->join != NULL) && (port->leave != NULL) && (port->link_status != NULL) &&
         (port->radio_restart != NULL) && (port->now_ms != NULL) && (port->rand32 != NULL) &&
         (port->info != NULL) && ((port->lock == NULL) == (port->unlock == NULL));
}

static bool mgr_config_is_valid(const wifi_conn_mgr_config_t *cfg)
{
  return (cfg->poll_period_ms != 0U) && (cfg->start_timeout_ms != 0U) &&
         (cfg->join_timeout_ms != 0U) && (cfg->recovery_timeout_ms != 0U) &&
         (cfg->backoff_base_ms != 0U) && (cfg->backoff_base_ms <= cfg->backoff_max_ms) &&
         (cfg->jitter_pct <= 100U);
}

/*---------------------------------------------------------------------------------------
 * API
 *-------------------------------------------------------------------------------------*/

void wifi_conn_mgr_config_defaults(wifi_conn_mgr_config_t *cfg)
{
  if (cfg != NULL)
  {
    cfg->poll_period_ms = 50U;
    cfg->start_timeout_ms = 5000U;
    cfg->join_timeout_ms = 20000U;
    cfg->recovery_timeout_ms = 20000U;
    cfg->backoff_base_ms = 1000U;
    cfg->backoff_max_ms = 30000U;
    cfg->jitter_pct = 50U;
    cfg->restart_after_failures = 5U;
  }
}

bool wifi_conn_mgr_init(wifi_conn_mgr_t *m, const wifi_conn_mgr_port_t *port,
                        const wifi_conn_mgr_config_t *cfg, const char *ssid,
                        const char *password)
{
  bool ok = false;
  wifi_conn_mgr_config_t config;

  if ((m != NULL) && (port != NULL) && (ssid != NULL) && mgr_port_is_valid(port))
  {
    if (cfg != NULL)
    {
      config = *cfg;
    }
    else
    {
      wifi_conn_mgr_config_defaults(&config);
    }

    if (mgr_config_is_valid(&config))
    {
      (void)memset(m, 0, sizeof(*m));
      m->port = *port;
      m->cfg = config;
      m->ssid = ssid;
      m->password = password;
      m->state = WIFI_CONN_MGR_STATE_IDLE;
      m->tick_ms = mgr_now(m); /* the clock starts at 0, in IDLE */
      m->initialised = true;
      ok = true;
    }
  }

  return ok;
}

void wifi_conn_mgr_set_event_cb(wifi_conn_mgr_t *m, wifi_conn_mgr_event_cb_t cb, void *user)
{
  if ((m != NULL) && m->initialised)
  {
    mgr_lock(m);
    m->event_cb = cb;
    m->event_user = user;
    mgr_unlock(m);
  }
}

void wifi_conn_mgr_start(wifi_conn_mgr_t *m)
{
  if ((m != NULL) && m->initialised)
  {
    mgr_lock(m);
    m->run_requested = true;
    mgr_unlock(m);
  }
}

void wifi_conn_mgr_stop(wifi_conn_mgr_t *m)
{
  if ((m != NULL) && m->initialised)
  {
    mgr_lock(m);
    m->run_requested = false;
    mgr_unlock(m);
  }
}

uint32_t wifi_conn_mgr_poll(wifi_conn_mgr_t *m)
{
  uint32_t wait = 0U;
  uint32_t tick;
  uint32_t elapsed;

  if ((m != NULL) && m->initialised)
  {
    tick = mgr_now(m);
    elapsed = mgr_since(tick, m->poll_ms);
    if (m->polled && (elapsed < m->wait_ms))
    {
      wait = m->wait_ms - elapsed;
    }
    else
    {
      mgr_step(m, mgr_clock(m, tick));
      /* Measured after the step: a port call may have taken a while. */
      tick = mgr_now(m);
      wait = mgr_next_wait(m, mgr_clock(m, tick));
      m->polled = true;
      m->poll_ms = tick;
      m->wait_ms = wait;
    }
  }

  return wait;
}

void wifi_conn_mgr_get_status(const wifi_conn_mgr_t *m, wifi_conn_mgr_status_t *out)
{
  uint32_t tick_ms;
  uint64_t clock_ms;
  uint64_t state_ms;
  uint64_t failure_ms;
  uint32_t backoff_ms;
  uint64_t now;
  uint64_t elapsed;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
    if ((m != NULL) && m->initialised)
    {
      mgr_lock(m);
      out->state = m->state;
      out->has_failure = m->has_failure;
      out->last_reason = m->last_reason;
      out->last_raw = m->last_raw;
      out->counters = m->counters;
      out->ssid = m->ssid;
      tick_ms = m->tick_ms;
      clock_ms = m->clock_ms;
      state_ms = m->state_ms;
      failure_ms = m->failure_ms;
      backoff_ms = m->backoff_ms;
      mgr_unlock(m);

      /* The clock now, from the copy: now_ms() is read after it, so the clock is never
       * earlier than the stamps it is compared with. */
      now = clock_ms + (uint64_t)mgr_since(mgr_now(m), tick_ms);
      elapsed = now - state_ms;
      out->time_in_state_ms = elapsed;
      out->failure_age_ms = out->has_failure ? (now - failure_ms) : 0U;
      if (out->state == WIFI_CONN_MGR_STATE_BACKOFF)
      {
        out->next_retry_ms = (elapsed >= backoff_ms) ? 0U : (uint32_t)(backoff_ms - elapsed);
      }
    }
  }
}

void wifi_conn_mgr_get_info(const wifi_conn_mgr_t *m, wifi_conn_mgr_info_t *out)
{
  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
    if ((m != NULL) && m->initialised)
    {
      m->port.info(m->port.ctx, out);
    }
  }
}

bool wifi_conn_mgr_is_connected(const wifi_conn_mgr_t *m)
{
  bool connected = false;

  if ((m != NULL) && m->initialised)
  {
    mgr_lock(m);
    connected = (m->state == WIFI_CONN_MGR_STATE_CONNECTED);
    mgr_unlock(m);
  }

  return connected;
}

const char *wifi_conn_mgr_state_name(wifi_conn_mgr_state_t state)
{
  static const char *const names[WIFI_CONN_MGR_STATE_COUNT] = {
      "IDLE", "STARTING", "JOINING", "CONNECTED", "RECOVERING", "BACKOFF"};
  const char *name = "?";

  if (state < WIFI_CONN_MGR_STATE_COUNT)
  {
    name = names[state];
  }

  return name;
}

const char *wifi_conn_mgr_reason_name(wifi_conn_mgr_reason_t reason)
{
  static const char *const names[WIFI_CONN_MGR_REASON_COUNT] = {
      "NONE",         "AUTH_FAILED",  "AP_NOT_FOUND", "ASSOC_FAILED",
      "CONNECT_FAILED", "DHCP_TIMEOUT", "JOIN_TIMEOUT", "LINK_LOST",
      "IP_LOST",      "RECOVERY_TIMEOUT", "DRIVER_ERROR"};
  const char *name = "?";

  if (reason < WIFI_CONN_MGR_REASON_COUNT)
  {
    name = names[reason];
  }

  return name;
}

const char *wifi_conn_mgr_event_name(wifi_conn_mgr_event_id_t id)
{
  static const char *const names[WIFI_CONN_MGR_EVENT_COUNT] = {
      "STARTED", "JOINING",         "CONNECTED",     "LINK_INTERRUPTED",
      "FAILED",  "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED"};
  const char *name = "?";

  if (id < WIFI_CONN_MGR_EVENT_COUNT)
  {
    name = names[id];
  }

  return name;
}
