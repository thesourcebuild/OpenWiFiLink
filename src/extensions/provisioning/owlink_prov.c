/**
 * @file owlink_prov.c
 * @brief The provisioning handler: sessions, tries, the manager's requests, the store's merge,
 *        the scan list, the setup page, DNS, DHCP and Improv.
 *
 * docs/provisioning.md describes the rules this file follows: the owed requests and readings,
 * what "stopped" means, sessions and tries, and each way in.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/owlink_prov.h"

#include <string.h>

/* Owed requests. */
#define OP_STOP 1U
#define OP_WAKE 2U
#define OP_SET 3U
#define OP_START 4U
#define OP_INIT 5U

/* Intents: what the owed requests are for. */
#define INTENT_NONE 0U
#define INTENT_STOP 1U
#define INTENT_TRY 2U
#define INTENT_GIVE_BACK 3U
#define INTENT_SWITCH 4U

/* A try's phases. */
#define TRY_PAGE 1U /* the final page goes out before the access point stops */
#define TRY_REQ 2U  /* the manager has (or is owed) the candidate */

/* A connection slot's states. */
#define SLOT_FREE 0U
#define SLOT_READ 1U
#define SLOT_SEND 2U
#define SLOT_ENDING 3U

/* Improv's queued packets. */
#define OUT_STATE 1U
#define OUT_ERROR 2U
#define OUT_RESULT 3U   /* value: the command (0x01 and 0x02: url; 0x03: device info) */
#define OUT_SCAN 4U     /* the scan list from next, then the empty result */
#define OUT_SCAN_END 5U /* the empty result only */

/* A network received: accepted, or why not. */
#define NET_OK 0U
#define NET_BUSY 1U
#define NET_BAD 2U
#define NET_OPEN 3U

#define OWLINK_PROV_IMPROV_TRY_MS 28000U /* inside the Improv client's 30 s wait */
#define OWLINK_PROV_REQUEST_MS 5000U     /* a request's, and a response's, limit */
#define OWLINK_PROV_RETRY_MS 5000U       /* the access point's and a scan's start retries */
#define OWLINK_PROV_SCAN_MS 10000U       /* a scan's limit; 0x04's wait */
#define OWLINK_PROV_REFUSED_MS 2000U     /* a packet the serial port keeps refusing */
#define OWLINK_PROV_DELIVERY_MS 1500U    /* the final page, without ended() */
#define OWLINK_PROV_FINAL_MS 5000U       /* the final page at most */
#define OWLINK_PROV_IDLE_MS 1000U        /* OFF with nothing to do */
#define OWLINK_PROV_IMPROV_MS 250U       /* the most wait while Improv listens */
#define OWLINK_PROV_LINGER_MOVED_MS 30000U /* the linger once the access point changed channel */
#define OWLINK_PROV_CHUNK 256U
#define OWLINK_PROV_TRY_RETRIES 3U /* passing failures left to the manager's backoff, at most */

static const char owlink_prov_default_name[] = "OpenWiFiLink";

/* OWLINK_DEBUG_PROV_TRACE 1: a line for each web request, drop, state change and Improv command,
 * through OWLINK_DEBUG_PRINTF (printf unless defined); 0, the default: no trace code at all. */
#ifndef OWLINK_DEBUG_PROV_TRACE
#define OWLINK_DEBUG_PROV_TRACE 0
#endif
#if OWLINK_DEBUG_PROV_TRACE
#ifndef OWLINK_DEBUG_PRINTF
#include <stdio.h>
#define OWLINK_DEBUG_PRINTF printf
#endif
#define PROV_TRACE(...) ((void)OWLINK_DEBUG_PRINTF(__VA_ARGS__))
static const char *const prov_state_names[] = {"OFF", "STOPPING", "ACTIVE", "TRYING", "LINGER"};
static const char *const prov_page_names[] = {"none",    "setup",   "status", "final",
                                              "refused", "303 /status", "303 /", "302 portal",
                                              "400",     "404"};
#else
#define PROV_TRACE(...) ((void)0)
#endif

/*---------------------------------------------------------------------------------------
 * Small helpers
 *-------------------------------------------------------------------------------------*/

static uint32_t prov_now(const owlink_prov_t *p)
{
  return p->port.now_ms(p->port.ctx);
}

static uint32_t prov_since(uint32_t now, uint32_t t0)
{
  return (uint32_t)(now - t0);
}

static bool prov_has_scan(const owlink_prov_t *p)
{
  return (p->port.scan_start != NULL) && (p->port.scan_poll != NULL) &&
         (p->port.scan_entry != NULL);
}

static bool prov_in_session(const owlink_prov_t *p)
{
  return p->reason != OWLINK_PROV_REASON_NONE;
}

/* At most @p max bytes before a NUL; max + 1 when longer. */
static size_t prov_len(const char *s, size_t max)
{
  size_t n = 0U;

  while ((n <= max) && (s[n] != '\0'))
  {
    n++;
  }

  return n;
}

static void prov_copy(char *dst, const char *src, size_t max)
{
  size_t n = prov_len(src, max);

  if (n > max)
  {
    n = max;
  }
  (void)memcpy(dst, src, n);
  dst[n] = '\0';
}

static void prov_emit(owlink_prov_t *p, const owlink_prov_event_t *e)
{
  if (p->cb != NULL)
  {
    p->cb(e, p->cb_user);
  }
}

static void prov_event_init(owlink_prov_event_t *e, owlink_prov_event_id_t id)
{
  (void)memset(e, 0, sizeof(*e));
  e->id = id;
  e->result = OWLINK_OK;
}

/*---------------------------------------------------------------------------------------
 * The manager: owed requests and readings
 *-------------------------------------------------------------------------------------*/

/* Issue what is owed, in order, until one meets a lock that refuses (retried at a later poll). */
static void prov_issue(owlink_prov_t *p)
{
  bool go = true;

  while (go && (p->owed_at < p->owed_n))
  {
    const owlink_prov_req_t *r = &p->owed[p->owed_at];
    owlink_result_t result = OWLINK_OK;

    if (r->op == OP_INIT)
    {
      result = owlink_init_networks_bssid(p->m, &p->port, p->mgr_config, r->networks,
                                          r->bssids, r->count);
      if (result == OWLINK_OK)
      {
        p->mgr_init = true;
        if (p->ready != NULL)
        {
          p->ready(p->m, p->ready_user);
        }
      }
    }
    else if (!p->mgr_init)
    {
      /* A stop or a wake with no manager yet: nothing runs, recorded as is. */
    }
    else if (r->op == OP_STOP)
    {
      result = owlink_stop(p->m);
    }
    else if (r->op == OP_WAKE)
    {
      result = owlink_wake(p->m);
    }
    else if (r->op == OP_SET)
    {
      result = owlink_set_networks_bssid(p->m, r->networks, r->bssids, r->count);
    }
    else
    {
      result = owlink_start(p->m);
    }

    if ((result == OWLINK_OK) || (result == OWLINK_ERR_UNLOCK))
    {
      p->owed_at++;
    }
    else if (result == OWLINK_ERR_LOCK)
    {
      go = false;
    }
    else
    {
      /* Final: a try's set or init refused (ERR_UNSUPPORTED, say); nothing more of it. */
      if (p->intent == INTENT_TRY)
      {
        p->try_refused = result;
      }
      p->owed_at = p->owed_n;
    }
  }
}

static bool prov_owed(const owlink_prov_t *p)
{
  return p->owed_at < p->owed_n;
}

static void prov_req(owlink_prov_req_t *r, uint8_t op, const owlink_network_t *networks,
                     const owlink_bssid_t *bssids, size_t count)
{
  r->op = op;
  r->networks = networks;
  r->bssids = bssids;
  r->count = count;
}

/* A new intent: it replaces whatever is still owed, and is issued at once. */
static void prov_intent(owlink_prov_t *p, uint8_t intent, uint8_t n)
{
  p->owed_n = n;
  p->owed_at = 0U;
  p->intent = intent;
  p->reading_ok = false; /* the reading came before these requests */
  p->stopped = false;
  prov_issue(p);
}

static void prov_intent_stop(owlink_prov_t *p)
{
  prov_req(&p->owed[0], OP_STOP, NULL, NULL, 0U);
  prov_req(&p->owed[1], OP_WAKE, NULL, NULL, 0U);
  prov_intent(p, INTENT_STOP, 2U);
}

static void prov_intent_try(owlink_prov_t *p)
{
  const owlink_prov_cand_t *c = &p->cand[p->cand_cur];
  uint8_t n = 0U;

  if (p->mgr_init)
  {
    prov_req(&p->owed[n], OP_SET, &c->net, &c->bssid, 1U);
  }
  else
  {
    prov_req(&p->owed[n], OP_INIT, &c->net, &c->bssid, 1U);
  }
  n++;
  prov_req(&p->owed[n], OP_START, NULL, NULL, 0U);
  n++;
  prov_req(&p->owed[n], OP_WAKE, NULL, NULL, 0U);
  n++;
  p->try_refused = OWLINK_OK;
  prov_intent(p, INTENT_TRY, n);
}

static void prov_intent_give_back(owlink_prov_t *p)
{
  if (p->prev_count == 0U)
  {
    prov_intent_stop(p);
  }
  else if (p->cfg.start_on_give_back)
  {
    prov_req(&p->owed[0], OP_SET, p->prev_networks, p->prev_bssids, p->prev_count);
    prov_req(&p->owed[1], OP_START, NULL, NULL, 0U);
    prov_req(&p->owed[2], OP_WAKE, NULL, NULL, 0U);
    prov_intent(p, INTENT_GIVE_BACK, 3U);
  }
  else if ((p->intent == INTENT_STOP) && prov_owed(p))
  {
    /* The stop isn't taken yet: kept ahead, so the manager never runs against the setting. */
    prov_req(&p->owed[0], OP_STOP, NULL, NULL, 0U);
    prov_req(&p->owed[1], OP_WAKE, NULL, NULL, 0U);
    prov_req(&p->owed[2], OP_SET, p->prev_networks, p->prev_bssids, p->prev_count);
    prov_req(&p->owed[3], OP_WAKE, NULL, NULL, 0U);
    prov_intent(p, INTENT_GIVE_BACK, 4U);
  }
  else
  {
    prov_req(&p->owed[0], OP_SET, p->prev_networks, p->prev_bssids, p->prev_count);
    prov_req(&p->owed[1], OP_WAKE, NULL, NULL, 0U);
    prov_intent(p, INTENT_GIVE_BACK, 2U);
  }
}

static void prov_intent_switch(owlink_prov_t *p)
{
  prov_req(&p->owed[0], OP_SET, p->own.networks, p->own.bssids, p->own.count);
  prov_req(&p->owed[1], OP_WAKE, NULL, NULL, 0U);
  prov_intent(p, INTENT_SWITCH, 2U);
}

/* The manager's status: a reading (OK, ERR_UNLOCK), or none this poll (ERR_LOCK). */
static void prov_read(owlink_prov_t *p)
{
  p->reading_ok = false;
  if (!p->mgr_init)
  {
    p->reading_ok = true;
    p->mgr_state = OWLINK_STATE_IDLE;
    p->mgr_ncp = false;
    p->mgr_failures = 0U;
    p->mgr_ssid[0] = '\0';
    p->mgr_failure_ssid[0] = '\0';
  }
  else
  {
    owlink_status_t st;
    owlink_result_t result = owlink_get_status(p->m, &st);

    if ((result == OWLINK_OK) || (result == OWLINK_ERR_UNLOCK))
    {
      p->reading_ok = true;
      p->mgr_state = st.state;
      p->mgr_ncp = st.network_change_pending;
      p->mgr_failures = st.counters.failures;
      prov_copy(p->mgr_ssid, st.ssid, OWLINK_SSID_MAX_LEN);
      prov_copy(p->mgr_failure_ssid, st.failure_ssid, OWLINK_SSID_MAX_LEN);
      p->mgr_reason = st.last_reason;
      p->mgr_raw = st.last_raw;
    }
  }
}

/* Stopped: nothing owed, the last intent a stop, and this poll's reading IDLE. */
static bool prov_stopped(const owlink_prov_t *p)
{
  return !prov_owed(p) && (p->intent == INTENT_STOP) && p->reading_ok &&
         (p->mgr_state == OWLINK_STATE_IDLE);
}

/*---------------------------------------------------------------------------------------
 * Improv's queue
 *-------------------------------------------------------------------------------------*/

static void prov_out(owlink_prov_t *p, uint8_t kind, uint8_t value, uint8_t reply)
{
  if (!p->cfg.improv || !p->has_serial)
  {
    /* No Improv: nothing is written. */
  }
  else if ((kind == OUT_STATE) && (reply == 0U) && (p->out_n > 0U) &&
           (p->out[p->out_n - 1U].kind == OUT_STATE) && (p->out[p->out_n - 1U].reply == 0U))
  {
    p->out[p->out_n - 1U].value = value; /* a newer state replaces one not sent yet */
  }
  else if (p->out_n < OWLINK_PROV_REPLY_MAX)
  {
    p->out[p->out_n].kind = kind;
    p->out[p->out_n].value = value;
    p->out[p->out_n].reply = reply;
    p->out[p->out_n].next = 0U;
    p->out_n++;
  }
  else
  {
    /* Full: dropped. */
  }
}

/* The state Improv reports. */
static uint8_t prov_improv_state(const owlink_prov_t *p)
{
  uint8_t state = OWLINK_IMPROV_STATE_READY;

  if (p->state == OWLINK_PROV_TRYING)
  {
    state = OWLINK_IMPROV_STATE_PROVISIONING;
  }
  else if (p->mgr_init && (p->mgr_state == OWLINK_STATE_CONNECTED))
  {
    state = OWLINK_IMPROV_STATE_PROVISIONED;
  }
  else
  {
    /* Ready. */
  }

  return state;
}

/* A waiting 0x04 answered from the list as it is. */
static void prov_scan_answer(owlink_prov_t *p)
{
  if (p->scan_waiting)
  {
    p->scan_waiting = false;
    prov_out(p, OUT_SCAN, OWLINK_IMPROV_CMD_SCAN, 0U);
  }
}

static bool prov_scan_reply_queued(const owlink_prov_t *p)
{
  bool queued = false;
  uint8_t i;

  for (i = 0U; i < p->out_n; i++)
  {
    queued = queued || (p->out[i].kind == OUT_SCAN);
  }

  return queued;
}

/*---------------------------------------------------------------------------------------
 * The access point and the setup page's interface
 *-------------------------------------------------------------------------------------*/

static void prov_slots_reset(owlink_prov_t *p)
{
  uint8_t i;

  for (i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
  {
    p->slots[i].state = SLOT_FREE;
  }
  p->final_slot = -1;
}

static void prov_ap_down(owlink_prov_t *p)
{
  if (p->net_open)
  {
    p->pport.net->close(p->pport.net->ctx);
    p->net_open = false;
  }
  prov_slots_reset(p);
  if (p->ap_up)
  {
    p->pport.ap_stop(p->pport.ctx);
    p->ap_up = false;
  }
}

/* The access point's channel: the configured one; else, where it stays up while the station joins,
 * the scan's strongest known network's (the likely choice), else its strongest; 0: the default. */
static uint8_t prov_ap_channel(const owlink_prov_t *p)
{
  uint8_t ch = p->cfg.ap_channel;
  uint8_t i;
  size_t k;
  bool known = false;

  if ((ch == 0U) && p->pport.ap_with_sta && (p->net_count > 0U))
  {
    ch = p->nets[0].channel; /* strongest first */
    for (i = 0U; (i < p->net_count) && !known; i++)
    {
      for (k = 0U; (k < p->prev_count) && !known; k++)
      {
        if (strcmp(p->nets[i].ssid, p->prev_networks[k].ssid) == 0)
        {
          ch = p->nets[i].channel;
          known = true;
        }
      }
    }
  }

  return ch;
}

/* The access point and the interface started: true when both did; else both undone (a refused
 * ap_start() too, since it may have started part of the access point). */
static bool prov_ap_up(owlink_prov_t *p)
{
  bool ok;

  p->ap_chan = prov_ap_channel(p);
  ok = p->pport.ap_start(p->pport.ctx, p->ap_ssid, p->cfg.ap_password, p->ap_chan);
  p->ap_up = true;
  if (!ok)
  {
    PROV_TRACE("PROV ap: ap_start() refused\n");
  }
  else
  {
    p->pport.ap_address(p->pport.ctx, p->ap_ip);
    ok = p->pport.net->open(p->pport.net->ctx, p->ap_ip, p->pport.dhcp);
    if (!ok)
    {
      PROV_TRACE("PROV ap: open() refused on %u.%u.%u.%u\n", (unsigned)p->ap_ip[0],
                 (unsigned)p->ap_ip[1], (unsigned)p->ap_ip[2], (unsigned)p->ap_ip[3]);
    }
    else
    {
      PROV_TRACE("PROV ap: up on channel %u\n", (unsigned)p->ap_chan);
      p->net_open = true;
      prov_slots_reset(p);
      owlink_dhcpd_init(&p->dhcpd, p->ap_ip);
    }
  }
  if (!ok)
  {
    prov_ap_down(p);
  }

  return ok;
}

/*---------------------------------------------------------------------------------------
 * Sessions and tries
 *-------------------------------------------------------------------------------------*/

static void prov_scan_request(owlink_prov_t *p, uint32_t now)
{
  if (prov_has_scan(p) && !p->scan_running && !p->scan_want)
  {
    p->scan_want = true;
    p->scan_want_t0 = now;
  }
}

static void prov_scan_drop(owlink_prov_t *p)
{
  p->scan_want = false;
  p->scan_running = false;
  p->scan_copy = false;
  prov_scan_answer(p);
}

static void prov_session_begin(owlink_prov_t *p, owlink_prov_reason_t reason, uint32_t now)
{
  owlink_prov_event_t e;

  p->state = OWLINK_PROV_STOPPING;
  p->reason = reason;
  p->session_t0 = now;
  p->session_joined = false;
  p->cc_running = false;
  p->switch_pending = false; /* its list is the previous list now */
  p->ap_retrying = false;
  p->ap_wait_scan = false;
  p->net_count = 0U;         /* no session shows an earlier one's networks */
  p->scan_copy = false;
  p->scan_want = false;
  p->scan_running = false;
  prov_intent_stop(p);
  prov_event_init(&e, OWLINK_PROV_EVENT_STARTED);
  e.reason = reason;
  prov_emit(p, &e);
}

static void prov_fail_event(owlink_prov_t *p, owlink_prov_fail_t fail, owlink_result_t result)
{
  owlink_prov_event_t e;

  p->st.fail = fail;
  p->st.fail_result = result;
  p->st.fail_reason = (fail == OWLINK_PROV_FAIL_JOIN) ? p->mgr_reason : OWLINK_REASON_NONE;
  p->st.fail_raw = (fail == OWLINK_PROV_FAIL_JOIN) ? p->mgr_raw : 0;
  p->outcome = OWLINK_WEB_OUT_FAILED;
  if (fail == OWLINK_PROV_FAIL_JOIN)
  {
    p->why = owlink_reason_name(p->mgr_reason);
  }
  else if (fail == OWLINK_PROV_FAIL_TIMEOUT)
  {
    p->why = "not joined in time";
  }
  else if (fail == OWLINK_PROV_FAIL_REFUSED)
  {
    p->why = owlink_result_name(result);
  }
  else
  {
    p->why = "setup ended";
  }
  prov_event_init(&e, OWLINK_PROV_EVENT_FAILED);
  e.ssid = p->st.ssid;
  e.fail = fail;
  e.join_reason = p->st.fail_reason;
  e.raw = p->st.fail_raw;
  e.result = result;
  prov_emit(p, &e);
  if (p->try_improv)
  {
    prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_UNABLE, 0U);
  }
  prov_out(p, OUT_STATE, OWLINK_IMPROV_STATE_READY, 0U);
}

static void prov_session_end(owlink_prov_t *p, owlink_result_t result)
{
  owlink_prov_event_t e;
  bool abandoned = (p->state == OWLINK_PROV_TRYING) && !p->session_joined; /* not its own end */

  prov_ap_down(p);
  p->ap_retrying = false;
  if (!p->session_joined)
  {
    prov_intent_give_back(p);
  }
  p->state = OWLINK_PROV_OFF;
  p->reason = OWLINK_PROV_REASON_NONE;
  p->cc_running = false;
  prov_scan_drop(p);
  if (abandoned)
  {
    prov_fail_event(p, OWLINK_PROV_FAIL_ABANDONED, OWLINK_OK);
  }
  prov_event_init(&e, OWLINK_PROV_EVENT_STOPPED);
  e.result = result;
  prov_emit(p, &e);
}

/* The candidate becomes the handler's list (no store, or a save or reload that failed). */
static void prov_own_candidate(owlink_prov_t *p)
{
  const owlink_prov_cand_t *c = &p->cand[p->cand_cur];

  (void)owlink_store_data_fill(&p->own, &c->net, &c->bssid, 1U, NULL);
}

/* The store read again, the candidate saved first with the stored networks and configuration,
 * then read back: the event's id and *saved, *store_result set. */
static owlink_prov_event_id_t prov_save(owlink_prov_t *p, bool *saved, owlink_result_t *result)
{
  const owlink_prov_cand_t *c = &p->cand[p->cand_cur];
  owlink_prov_event_id_t id = OWLINK_PROV_EVENT_CONNECTED;
  owlink_result_t r = OWLINK_OK;

  *saved = false;
  if (p->store != NULL)
  {
    r = owlink_store_reload(p->store, &p->own);
    if ((r == OWLINK_OK) || (r == OWLINK_ERR_NO_ENTRY))
    {
      size_t n = 1U;
      size_t i;
      const owlink_config_t *cfg = ((r == OWLINK_OK) && p->own.has_config) ? &p->own.config : NULL;

      p->merged[0] = c->net;
      (void)memset(&p->merged_pins[0], 0, sizeof(p->merged_pins[0]));
      for (i = 0U; (i < p->own.count) && (n < OWLINK_STORE_NETWORKS_MAX); i++)
      {
        if (strcmp(p->own.networks[i].ssid, c->ssid) != 0)
        {
          p->merged[n] = p->own.networks[i];
          p->merged_pins[n] = p->own.bssids[i];
          n++;
        }
      }
      r = owlink_store_save(p->store, p->merged, p->merged_pins, n, cfg);
      if (r == OWLINK_OK)
      {
        *saved = true;
        id = OWLINK_PROV_EVENT_SAVED;
        if (owlink_store_reload(p->store, &p->own) != OWLINK_OK)
        {
          prov_own_candidate(p); /* stored, and loaded at the next boot */
        }
      }
      else
      {
        prov_own_candidate(p);
      }
    }
    else
    {
      prov_own_candidate(p);
    }
  }
  else
  {
    prov_own_candidate(p);
  }
  *result = r;

  return id;
}

static void prov_try_joined(owlink_prov_t *p, uint32_t now)
{
  owlink_prov_event_t e;
  owlink_info_t info;
  bool saved = false;
  owlink_result_t result = OWLINK_OK;
  owlink_prov_event_id_t id;

  (void)memset(&info, 0, sizeof(info));
  if (p->mgr_init)
  {
    (void)owlink_get_info(p->m, &info);
  }
  p->has_sta_ip = info.has_ip;
  (void)memcpy(p->sta_ip, info.ip, 4U);
  id = prov_save(p, &saved, &result);
  p->prev_networks = p->own.networks;
  p->prev_bssids = p->own.bssids;
  p->prev_count = p->own.count;
  p->switch_pending = true; /* when the manager next leaves CONNECTED */
  p->st.fail = OWLINK_PROV_FAIL_NONE;
  p->st.saved = saved;
  p->st.store_result = result;
  p->outcome = saved ? OWLINK_WEB_OUT_SAVED : OWLINK_WEB_OUT_UNSAVED;
  p->cc_running = false;

  prov_event_init(&e, id);
  e.ssid = p->st.ssid;
  e.saved = saved;
  e.result = result;
  prov_emit(p, &e);
  prov_out(p, OUT_STATE, OWLINK_IMPROV_STATE_PROVISIONED, 0U);
  if (p->try_improv)
  {
    prov_out(p, OUT_RESULT, OWLINK_IMPROV_CMD_WIFI, 0U);
  }

  if (prov_in_session(p))
  {
    p->session_joined = true;
    if (p->ap_up)
    {
      p->state = OWLINK_PROV_LINGER;
      p->linger_t0 = now;
      p->linger_ms = p->cfg.ap_linger_ms;
      if ((p->linger_ms > 0U) && (p->linger_ms < OWLINK_PROV_LINGER_MOVED_MS) &&
          ((p->ap_chan == 0U) || !info.has_channel || (info.channel != p->ap_chan)))
      {
        /* It moved to the station's channel: a phone may take a while to find it again. */
        p->linger_ms = OWLINK_PROV_LINGER_MOVED_MS;
      }
    }
    else
    {
      prov_session_end(p, OWLINK_OK);
    }
  }
  else
  {
    p->state = OWLINK_PROV_OFF;
    if (p->kept_start)
    {
      p->kept_start = false;
      prov_session_begin(p, OWLINK_PROV_REASON_APP, now);
    }
  }
}

static void prov_try_failed(owlink_prov_t *p, owlink_prov_fail_t fail, owlink_result_t result,
                            uint32_t now)
{
  p->cc_running = false;
  if (prov_in_session(p))
  {
    prov_intent_stop(p); /* held stopped until the session ends */
    p->state = OWLINK_PROV_ACTIVE;
    prov_fail_event(p, fail, result);
  }
  else
  {
    prov_intent_give_back(p);
    p->state = OWLINK_PROV_OFF;
    prov_fail_event(p, fail, result);
    if (p->kept_start)
    {
      p->kept_start = false;
      prov_session_begin(p, OWLINK_PROV_REASON_APP, now);
    }
  }
}

static void prov_try_begin(owlink_prov_t *p, int8_t slot, uint32_t now)
{
  owlink_prov_event_t e;

  p->state = OWLINK_PROV_TRYING;
  p->try_improv = (slot < 0);
  p->try_t0 = now;
  p->try_limit = p->cfg.try_timeout_ms;
  if (p->try_improv && (p->try_limit > OWLINK_PROV_IMPROV_TRY_MS))
  {
    p->try_limit = OWLINK_PROV_IMPROV_TRY_MS;
  }
  p->try_base = p->mgr_failures;
  p->try_retries = 0U;
  p->try_refused = OWLINK_OK;
  p->switch_pending = false; /* its list is this try's previous list */
  p->ap_retrying = false;    /* a try cancels the access point's retry */
  p->ap_wait_scan = false;   /* and its wait for the scan */
  p->cc_running = false;
  prov_scan_drop(p);
  prov_copy(p->st.ssid, p->cand[p->cand_cur].ssid, OWLINK_SSID_MAX_LEN);
  p->st.fail = OWLINK_PROV_FAIL_NONE;
  p->outcome = OWLINK_WEB_OUT_TRYING;
  p->final_done = false;
  p->final_ending = false;

  if (!p->pport.ap_with_sta && p->ap_up && (slot >= 0))
  {
    p->try_phase = TRY_PAGE; /* the final page first, then the access point goes */
    p->final_slot = slot;
    p->final_t0 = now;
  }
  else
  {
    if (!p->pport.ap_with_sta && p->ap_up)
    {
      prov_ap_down(p);
    }
    p->try_phase = TRY_REQ;
    prov_intent_try(p);
  }
  prov_event_init(&e, OWLINK_PROV_EVENT_TRYING);
  e.ssid = p->st.ssid;
  prov_emit(p, &e);
  prov_out(p, OUT_STATE, OWLINK_IMPROV_STATE_PROVISIONING, 0U);
}

/* A network received (the form, Improv's 0x01): a try begins, or why not. */
static uint8_t prov_network(owlink_prov_t *p, const char *ssid, const char *password, int8_t slot,
                            uint32_t now)
{
  uint8_t outcome = NET_OK;
  owlink_prov_cand_t *c = &p->cand[p->cand_next];

  if ((p->state == OWLINK_PROV_STOPPING) || (p->state == OWLINK_PROV_TRYING) ||
      (p->state == OWLINK_PROV_LINGER) || p->mgr_ncp)
  {
    outcome = NET_BUSY;
  }
  else
  {
    prov_copy(c->ssid, ssid, OWLINK_SSID_MAX_LEN);
    prov_copy(c->password, password, OWLINK_PASSWORD_MAX_LEN);
    c->net.ssid = c->ssid;
    c->net.password = (c->password[0] != '\0') ? c->password : NULL; /* empty: open */
    (void)memset(&c->bssid, 0, sizeof(c->bssid));
    if ((prov_len(ssid, OWLINK_SSID_MAX_LEN) > OWLINK_SSID_MAX_LEN) ||
        (prov_len(password, OWLINK_PASSWORD_MAX_LEN) > OWLINK_PASSWORD_MAX_LEN) ||
        (owlink_networks_check(&c->net, &c->bssid, 1U) != OWLINK_OK))
    {
      outcome = NET_BAD;
    }
    else if ((c->net.password == NULL) && p->port.no_open_networks)
    {
      outcome = NET_OPEN;
    }
    else
    {
      p->cand_cur = p->cand_next;
      p->cand_next = (uint8_t)(1U - p->cand_next);
      prov_try_begin(p, slot, now);
    }
  }

  return outcome;
}

/*---------------------------------------------------------------------------------------
 * The states
 *-------------------------------------------------------------------------------------*/

/* The session's timeout reached. */
static bool prov_timed_out(const owlink_prov_t *p, uint32_t now)
{
  return (p->cfg.timeout_ms > 0U) && (prov_since(now, p->session_t0) >= p->cfg.timeout_ms);
}

/* ACTIVE: the access point up (or brought back) once the manager is stopped, after the
 * session's first scan where it waits for it. */
static void prov_active(owlink_prov_t *p, bool stopped, uint32_t now)
{
  if (p->ap_wait_scan && !p->scan_want && !p->scan_running && !p->scan_copy)
  {
    p->ap_wait_scan = false; /* scanned, failed or given up: the list as it is */
  }
  if (p->cfg.web && !p->ap_up && stopped && !p->ap_wait_scan)
  {
    if (prov_ap_up(p))
    {
      p->ap_retrying = false;
    }
    else if (!p->ap_retrying)
    {
      p->ap_retrying = true;
      p->ap_retry_t0 = now;
    }
    else if (prov_since(now, p->ap_retry_t0) >= OWLINK_PROV_RETRY_MS)
    {
      prov_session_end(p, OWLINK_ERR_PLATFORM);
    }
    else
    {
      /* Tried again at the next poll. */
    }
  }
}

/* A failure that passes (cyw43's first join after boot, a lost association, no address in
 * time): worth giving the network again. A wrong password, no such network, or the whole join
 * timeout end the try at once. */
static bool prov_passing(owlink_reason_t reason)
{
  return (reason == OWLINK_REASON_ASSOC_FAILED) || (reason == OWLINK_REASON_CONNECT_FAILED) ||
         (reason == OWLINK_REASON_DHCP_TIMEOUT) || (reason == OWLINK_REASON_LINK_LOST) ||
         (reason == OWLINK_REASON_DRIVER_ERROR);
}

/* The retries a try leaves to the manager's own backoff: 3 at most, and fewer failures in all
 * than its restart_after_failures (each counted), since its radio restart ends the access point. */
static uint8_t prov_retries_allowed(const owlink_prov_t *p)
{
  owlink_config_t defaults;
  const owlink_config_t *cfg = p->mgr_config;
  uint8_t n = OWLINK_PROV_TRY_RETRIES;

  if (cfg == NULL)
  {
    (void)owlink_config_defaults(&defaults);
    cfg = &defaults;
  }
  if ((cfg->restart_after_failures != 0U) &&
      ((uint8_t)(cfg->restart_after_failures - 1U) < n))
  {
    n = (uint8_t)(cfg->restart_after_failures - 1U);
  }

  return n;
}

/* TRYING: the final page, then the manager's outcome or the try's timeout. */
static void prov_trying(owlink_prov_t *p, uint32_t now)
{
  const owlink_prov_cand_t *c = &p->cand[p->cand_cur];

  if (p->try_phase == TRY_PAGE)
  {
    bool delivered = p->final_done ||
                     (p->final_ending && (p->pport.net->ended == NULL) &&
                      (prov_since(now, p->final_end_t) >= OWLINK_PROV_DELIVERY_MS));

    if (delivered || (prov_since(now, p->final_t0) >= OWLINK_PROV_FINAL_MS))
    {
      prov_ap_down(p);
      p->try_phase = TRY_REQ;
      prov_intent_try(p);
    }
  }
  if (p->state != OWLINK_PROV_TRYING)
  {
    /* Already over. */
  }
  else if (p->try_refused != OWLINK_OK)
  {
    prov_try_failed(p, OWLINK_PROV_FAIL_REFUSED, p->try_refused, now);
  }
  else if ((p->try_phase == TRY_REQ) && !prov_owed(p) && (p->intent == INTENT_TRY) &&
           p->reading_ok && !p->mgr_ncp && (p->mgr_state == OWLINK_STATE_CONNECTED) &&
           (strcmp(p->mgr_ssid, c->ssid) == 0))
  {
    prov_try_joined(p, now);
  }
  else if ((p->try_phase == TRY_REQ) && !prov_owed(p) && (p->intent == INTENT_TRY) &&
           p->reading_ok && !p->mgr_ncp && (p->mgr_failures != p->try_base) &&
           (strcmp(p->mgr_failure_ssid, c->ssid) == 0))
  {
    if (prov_passing(p->mgr_reason) && (p->try_retries < prov_retries_allowed(p)))
    {
      /* Left to the manager: it joins again after its own backoff (about 1, 2, then 4 s). */
      p->try_retries++;
      p->try_base = p->mgr_failures;
    }
    else
    {
      prov_try_failed(p, OWLINK_PROV_FAIL_JOIN, OWLINK_OK, now);
    }
  }
  else if (prov_since(now, p->try_t0) >= p->try_limit)
  {
    prov_try_failed(p, OWLINK_PROV_FAIL_TIMEOUT, OWLINK_OK, now);
  }
  else
  {
    /* Still trying. */
  }
}

/* OFF: a start, or the can't-connect count. */
static void prov_off(owlink_prov_t *p, bool start, uint32_t now)
{
  if (start)
  {
    prov_session_begin(p, OWLINK_PROV_REASON_APP, now);
  }
  else if ((p->cfg.cant_connect_ms > 0U) && p->reading_ok)
  {
    if (p->mgr_init && (p->mgr_state != OWLINK_STATE_IDLE) &&
        (p->mgr_state != OWLINK_STATE_CONNECTED))
    {
      if (!p->cc_running)
      {
        p->cc_running = true;
        p->cc_t0 = now;
      }
      else if (prov_since(now, p->cc_t0) >= p->cfg.cant_connect_ms)
      {
        prov_session_begin(p, OWLINK_PROV_REASON_CANT_CONNECT, now);
      }
      else
      {
        /* Still counting. */
      }
    }
    else
    {
      p->cc_running = false;
    }
  }
  else
  {
    /* Nothing to do. */
  }
}

static void prov_step(owlink_prov_t *p, uint32_t now)
{
  bool start = p->start_req;
  bool stop = p->stop_req;
  bool stopped = prov_stopped(p);

  p->start_req = false;
  p->stop_req = false;

  /* A reading that isn't IDLE while the manager counted as stopped: the stop owed again, and a
   * scan of the handler's (abandoned by the manager's leave()) run again. */
  if (prov_in_session(p) && p->stopped && !prov_owed(p) && (p->intent == INTENT_STOP) &&
      p->reading_ok && (p->mgr_state != OWLINK_STATE_IDLE))
  {
    prov_intent_stop(p);
    if (p->scan_running)
    {
      p->scan_running = false;
      p->scan_want = true;
      p->scan_want_t0 = now;
    }
  }
  if (p->reading_ok)
  {
    p->stopped = stopped;
  }

  if (p->state == OWLINK_PROV_OFF)
  {
    if (stop)
    {
      p->kept_start = false;
    }
    prov_off(p, start, now);
  }
  else if (p->state == OWLINK_PROV_TRYING)
  {
    if (!prov_in_session(p))
    {
      /* A try Improv began outside a session: a start is kept, a stop cancels it. */
      p->kept_start = (p->kept_start || start) && !stop;
      prov_trying(p, now);
    }
    else if (stop || prov_timed_out(p, now))
    {
      prov_session_end(p, OWLINK_OK);
    }
    else
    {
      prov_trying(p, now);
    }
  }
  else if (p->state == OWLINK_PROV_LINGER)
  {
    if (start)
    {
      prov_session_end(p, OWLINK_OK);
      prov_session_begin(p, OWLINK_PROV_REASON_APP, now);
    }
    else if (stop || (prov_since(now, p->linger_t0) >= p->linger_ms))
    {
      prov_session_end(p, OWLINK_OK);
    }
    else
    {
      /* The page shows the result a while. */
    }
  }
  else if (stop || prov_timed_out(p, now))
  {
    prov_session_end(p, OWLINK_OK); /* STOPPING, ACTIVE */
  }
  else
  {
    if ((p->state == OWLINK_PROV_STOPPING) && stopped)
    {
      p->state = OWLINK_PROV_ACTIVE;
      prov_scan_request(p, now); /* once, where the port can */
      /* Where it stays up while the station joins, the access point waits for this scan. */
      p->ap_wait_scan = p->cfg.web && p->pport.ap_with_sta && (p->cfg.ap_channel == 0U) &&
                        p->scan_want;
    }
    if (p->state == OWLINK_PROV_ACTIVE)
    {
      prov_active(p, stopped, now);
    }
  }
}

/*---------------------------------------------------------------------------------------
 * The scan list
 *-------------------------------------------------------------------------------------*/

static bool prov_page_sending(const owlink_prov_t *p)
{
  bool sending = false;
  uint8_t i;

  for (i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
  {
    sending = sending || ((p->slots[i].state == SLOT_SEND) &&
                          (p->slots[i].page.kind == OWLINK_WEB_PAGE_SETUP));
  }

  return sending;
}

/* A new SSID into the list; when it's full, in place of the weakest if stronger than it. */
static void prov_scan_add(owlink_prov_t *p, const owlink_scan_entry_t *e)
{
  uint8_t k = p->net_count;

  if (k == OWLINK_PROV_SCAN_MAX)
  {
    uint8_t j;

    k = 0U;
    for (j = 1U; j < p->net_count; j++)
    {
      if (p->nets[j].rssi_dbm < p->nets[k].rssi_dbm)
      {
        k = j;
      }
    }
    if (e->rssi_dbm <= p->nets[k].rssi_dbm)
    {
      k = OWLINK_PROV_SCAN_MAX; /* weaker than all 16: left out */
    }
  }
  else
  {
    p->net_count++;
  }
  if (k < OWLINK_PROV_SCAN_MAX)
  {
    prov_copy(p->nets[k].ssid, e->ssid, OWLINK_SSID_MAX_LEN);
    p->nets[k].rssi_dbm = e->rssi_dbm;
    p->nets[k].open = e->open;
    p->nets[k].channel = e->channel;
  }
}

/* The list strongest first (an insertion sort: equal ones keep their order). */
static void prov_scan_sort(owlink_prov_t *p)
{
  uint8_t i;

  for (i = 1U; i < p->net_count; i++)
  {
    owlink_web_net_t n = p->nets[i];
    uint8_t j = i;

    while ((j > 0U) && (p->nets[j - 1U].rssi_dbm < n.rssi_dbm))
    {
      p->nets[j] = p->nets[j - 1U];
      j--;
    }
    p->nets[j] = n;
  }
}

/* The port's results into the handler's list: each SSID once, the strongest, no hidden ones. */
static void prov_scan_copy(owlink_prov_t *p)
{
  owlink_scan_entry_t e;
  uint16_t i = 0U;

  p->net_count = 0U;
  while ((i < 255U) && p->port.scan_entry(p->port.ctx, i, &e))
  {
    if (e.ssid[0] != '\0')
    {
      uint8_t k = 0U;

      while ((k < p->net_count) && (strcmp(p->nets[k].ssid, e.ssid) != 0))
      {
        k++;
      }
      if (k < p->net_count)
      {
        if (e.rssi_dbm > p->nets[k].rssi_dbm)
        {
          p->nets[k].rssi_dbm = e.rssi_dbm;
          p->nets[k].open = e.open;
          p->nets[k].channel = e.channel;
        }
      }
      else
      {
        prov_scan_add(p, &e);
      }
    }
    i++;
  }
  prov_scan_sort(p);
}

static void prov_scan_step(owlink_prov_t *p, uint32_t now)
{
  bool stopped = prov_stopped(p);

  if (!prov_has_scan(p))
  {
    p->scan_want = false;
  }
  else
  {
    if (p->scan_running)
    {
      owlink_scan_poll_t r = p->port.scan_poll(p->port.ctx);

      if (r == OWLINK_SCAN_DONE)
      {
        p->scan_running = false;
        p->scan_copy = true;
      }
      else if ((r == OWLINK_SCAN_FAILED) ||
               (prov_since(now, p->scan_run_t0) >= OWLINK_PROV_SCAN_MS))
      {
        p->scan_running = false; /* given up: the list stays as it was */
        prov_scan_answer(p);
      }
      else
      {
        /* Still scanning. */
      }
    }
    if (p->scan_want && !p->scan_running && stopped)
    {
      if (p->port.scan_start(p->port.ctx))
      {
        p->scan_want = false;
        p->scan_running = true;
        p->scan_run_t0 = now;
        p->scan_copy = false; /* the port's buffer is cleared */
      }
      else if (prov_since(now, p->scan_want_t0) >= OWLINK_PROV_RETRY_MS)
      {
        p->scan_want = false;
        prov_scan_answer(p);
      }
      else
      {
        /* Tried again at the next poll. */
      }
    }
    if (p->scan_copy && !prov_page_sending(p) && !prov_scan_reply_queued(p))
    {
      prov_scan_copy(p);
      p->scan_copy = false;
      prov_scan_answer(p);
    }
  }
}

/*---------------------------------------------------------------------------------------
 * The setup page, DNS and DHCP
 *-------------------------------------------------------------------------------------*/

/* The slot is done with: end(); free at once without ended(), else when it reads 1. */
static void prov_slot_end(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;

  net->end(net->ctx, (int32_t)i);
  p->slots[i].state = (net->ended != NULL) ? SLOT_ENDING : SLOT_FREE;
  p->slots[i].end_t = now;
  if ((int8_t)i == p->final_slot)
  {
    p->final_ending = true;
    p->final_end_t = now;
  }
}

/* The access point's address as text, for the Host comparison. */
static void prov_ip_text(const uint8_t ip[4], char out[16])
{
  size_t at = 0U;
  size_t i;

  for (i = 0U; i < 4U; i++)
  {
    uint8_t v = ip[i];

    if (i > 0U)
    {
      out[at] = '.';
      at++;
    }
    if (v >= 100U)
    {
      out[at] = (char)('0' + (v / 100U));
      at++;
    }
    if (v >= 10U)
    {
      out[at] = (char)('0' + ((v / 10U) % 10U));
      at++;
    }
    out[at] = (char)('0' + (v % 10U));
    at++;
  }
  out[at] = '\0';
}

/* The request's Host is the access point's own (absent counts as its own; a port ignored). */
static bool prov_host_ours(const owlink_prov_t *p, const owlink_web_request_t *r)
{
  bool ours = true;

  if (r->has_host)
  {
    char ip[16];
    size_t n = 0U;

    prov_ip_text(p->ap_ip, ip);
    while ((n < r->host_len) && (r->host[n] != ':'))
    {
      n++;
    }
    ours = !r->host_long && (n == strlen(ip)) && (memcmp(r->host, ip, n) == 0);
  }

  return ours;
}

/* The request's path, without its query, is @p route. */
static bool prov_path_is(const owlink_web_request_t *r, const char *route)
{
  size_t n = 0U;

  while ((n < r->path_len) && (r->path[n] != '?'))
  {
    n++;
  }

  return !r->path_long && (n == strlen(route)) && (memcmp(r->path, route, n) == 0);
}

/* An icon browsers ask for: a 404, since the redirect would send them the whole page again. */
static bool prov_icon(const owlink_web_request_t *r)
{
  return prov_path_is(r, "/favicon.ico") || prov_path_is(r, "/apple-touch-icon.png") ||
         prov_path_is(r, "/apple-touch-icon-precomposed.png");
}

/* POST /save: the form decoded and the network received. */
static void prov_form(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  char ssid[OWLINK_SSID_MAX_LEN + 1U];
  char password[OWLINK_PASSWORD_MAX_LEN + 1U];
  uint8_t form = owlink_web_form(s->req.body, s->req.body_len, ssid, password);

  s->page.kind = OWLINK_WEB_PAGE_REFUSED;
  if (form == OWLINK_WEB_FORM_BAD)
  {
    s->page.why = "the form was malformed";
  }
  else if (form == OWLINK_WEB_FORM_LONG)
  {
    s->page.why = "a field is too long";
  }
  else if (form == OWLINK_WEB_FORM_NO_SSID)
  {
    s->page.why = "no network name";
  }
  else
  {
    uint8_t outcome = prov_network(p, ssid, password, (int8_t)i, now);

    if (outcome == NET_BUSY)
    {
      s->page.why = "busy: a network is being tried";
    }
    else if (outcome == NET_BAD)
    {
      s->page.why = "not a valid network";
    }
    else if (outcome == NET_OPEN)
    {
      s->page.why = "this device can't join an open network";
    }
    else if ((p->state == OWLINK_PROV_TRYING) && (p->try_phase == TRY_PAGE))
    {
      s->page.kind = OWLINK_WEB_PAGE_FINAL;
      prov_copy(s->page.ssid, p->st.ssid, OWLINK_SSID_MAX_LEN);
    }
    else
    {
      s->page.kind = OWLINK_WEB_PAGE_TO_STATUS;
    }
  }
}

/* A complete (or bad) request: its response chosen, with its inputs fixed now. */
static void prov_route(owlink_prov_t *p, uint8_t i, uint8_t req, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const owlink_web_request_t *r = &s->req;

  (void)memset(&s->page, 0, sizeof(s->page));
  (void)memcpy(s->page.ip, p->ap_ip, 4U);
  s->page.port = p->pport.net->http_port;
  if (req != OWLINK_WEB_REQ_DONE)
  {
    s->page.kind = OWLINK_WEB_PAGE_BAD;
  }
  else if (!prov_host_ours(p, r))
  {
    s->page.kind = OWLINK_WEB_PAGE_PORTAL;
  }
  else if ((r->method == OWLINK_WEB_POST) && prov_path_is(r, "/save"))
  {
    prov_form(p, i, now);
  }
  else if ((r->method == OWLINK_WEB_GET) && prov_path_is(r, "/"))
  {
    s->page.kind = OWLINK_WEB_PAGE_SETUP;
    s->page.nets = p->nets;
    s->page.count = p->net_count;
  }
  else if ((r->method == OWLINK_WEB_GET) && prov_path_is(r, "/status"))
  {
    s->page.kind = OWLINK_WEB_PAGE_STATUS;
    s->page.outcome = p->outcome;
    prov_copy(s->page.ssid, p->st.ssid, OWLINK_SSID_MAX_LEN);
    s->page.has_ip = p->has_sta_ip;
    (void)memcpy(s->page.sta_ip, p->sta_ip, 4U);
    s->page.why = p->why;
  }
  else if ((r->method == OWLINK_WEB_GET) && prov_path_is(r, "/scan"))
  {
    if (p->state == OWLINK_PROV_ACTIVE)
    {
      prov_scan_request(p, now);
    }
    s->page.kind = OWLINK_WEB_PAGE_TO_ROOT;
  }
  else if ((r->method == OWLINK_WEB_GET) && prov_icon(r))
  {
    s->page.kind = OWLINK_WEB_PAGE_NOT_FOUND;
  }
  else
  {
    s->page.kind = OWLINK_WEB_PAGE_PORTAL;
  }
  PROV_TRACE("PROV web %u: %s %s host=%s -> %s\n", (unsigned)i, r->method_text, r->path,
             r->has_host ? r->host : "-", prov_page_names[s->page.kind]);
  s->state = SLOT_SEND;
  s->sent = 0U;
  s->t0 = now;
}

static void prov_slot_read(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;
  owlink_prov_slot_t *s = &p->slots[i];
  uint8_t buf[OWLINK_PROV_CHUNK];
  uint8_t req = OWLINK_WEB_REQ_MORE;
  bool more = true;

  while (more)
  {
    int32_t n = net->recv(net->ctx, (int32_t)i, buf, sizeof(buf));

    if (n > 0)
    {
      size_t used = 0U;

      req = owlink_web_feed(&s->req, buf, (size_t)n, &used);
      more = (req == OWLINK_WEB_REQ_MORE);
    }
    else
    {
      more = false;
      if (n < 0)
      {
        prov_slot_end(p, i, now); /* the connection ended */
      }
    }
  }
  if (s->state != SLOT_READ)
  {
    /* Ended. */
  }
  else if ((req != OWLINK_WEB_REQ_MORE) || (prov_since(now, s->t0) >= OWLINK_PROV_REQUEST_MS))
  {
    prov_route(p, i, (req == OWLINK_WEB_REQ_DONE) ? req : OWLINK_WEB_REQ_BAD, now);
  }
  else
  {
    /* More of the request at a later poll. */
  }
}

static void prov_slot_send(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;
  owlink_prov_slot_t *s = &p->slots[i];
  uint8_t buf[OWLINK_PROV_CHUNK];
  bool more = true;
  uint8_t rounds = 0U;

  while (more && (rounds < 8U))
  {
    size_t n = owlink_web_response(&s->page, buf, sizeof(buf), s->sent, &s->total);
    int32_t taken = (n > 0U) ? net->send(net->ctx, (int32_t)i, buf, n) : 0;

    rounds++;
    if (taken < 0)
    {
      more = false;
      prov_slot_end(p, i, now);
    }
    else
    {
      s->sent += (size_t)taken;
      if (s->sent >= s->total)
      {
        more = false;
        prov_slot_end(p, i, now);
      }
      else if ((size_t)taken < n)
      {
        more = false;
      }
      else
      {
        /* The whole piece went: the next one. */
      }
    }
  }
  if ((s->state == SLOT_SEND) && (prov_since(now, s->t0) >= OWLINK_PROV_REQUEST_MS))
  {
    PROV_TRACE("PROV web %u: dropped, not taken in %u ms\n", (unsigned)i,
               (unsigned)OWLINK_PROV_REQUEST_MS);
    prov_slot_end(p, i, now); /* not taken in time: dropped */
  }
}

static void prov_web(owlink_prov_t *p, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;
  uint8_t i;
  uint8_t k = 0U;
  int32_t slot = 0;

  /* New connections, each in its slot. */
  while ((k < OWLINK_PROV_WEB_SLOTS) && p->net_open && (slot >= 0))
  {
    slot = net->accept(net->ctx);
    if ((slot >= 0) && (slot < (int32_t)OWLINK_PROV_WEB_SLOTS))
    {
      owlink_prov_slot_t *s = &p->slots[slot];

      s->state = SLOT_READ;
      s->t0 = now;
      owlink_web_request_reset(&s->req);
    }
    k++;
  }
  for (i = 0U; (i < OWLINK_PROV_WEB_SLOTS) && p->net_open; i++)
  {
    owlink_prov_slot_t *s = &p->slots[i];

    if (s->state == SLOT_READ)
    {
      prov_slot_read(p, i, now);
    }
    if (s->state == SLOT_SEND)
    {
      prov_slot_send(p, i, now);
    }
    if ((s->state == SLOT_ENDING) && (net->ended(net->ctx, (int32_t)i) == 1))
    {
      s->state = SLOT_FREE;
      if ((int8_t)i == p->final_slot)
      {
        p->final_done = true;
      }
    }
  }
}

static void prov_udp(owlink_prov_t *p, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;
  static const uint8_t broadcast[4] = {255U, 255U, 255U, 255U};
  uint8_t from[4];
  uint16_t from_port = 0U;
  uint8_t k;
  int32_t n = 1;

  for (k = 0U; (k < 8U) && p->net_open && (n != 0); k++)
  {
    n = net->udp_recv(net->ctx, 53U, p->udp, sizeof(p->udp), from, &from_port);
    if (n > 0)
    {
      size_t len = owlink_web_dns(p->udp, (size_t)n, sizeof(p->udp), p->ap_ip);

      if (len > 0U)
      {
        (void)net->udp_send(net->ctx, 53U, from, from_port, p->udp, len);
      }
    }
  }
  n = 1;
  for (k = 0U; (k < 8U) && p->net_open && p->pport.dhcp && (n != 0); k++)
  {
    n = net->udp_recv(net->ctx, 67U, p->udp, sizeof(p->udp), from, &from_port);
    if (n > 0)
    {
      size_t len = owlink_dhcpd_input(&p->dhcpd, p->udp, (size_t)n, now, p->dhcp_out,
                                      sizeof(p->dhcp_out));

      if (len > 0U)
      {
        (void)net->udp_send(net->ctx, 67U, broadcast, 68U, p->dhcp_out, len);
      }
    }
  }
}

/*---------------------------------------------------------------------------------------
 * Improv
 *-------------------------------------------------------------------------------------*/

/* A command parsed: its replies queued, error 0x00 first. */
static void prov_command(owlink_prov_t *p, uint32_t now)
{
  uint8_t cmd = 0U;
  const uint8_t *data = NULL;
  uint8_t len = 0U;

  if (owlink_improv_type(&p->parser) != OWLINK_IMPROV_TYPE_RPC)
  {
    /* Not a command: ignored. */
  }
  else if (!owlink_improv_rpc(&p->parser, &cmd, &data, &len))
  {
    prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_INVALID, 0U);
  }
  else
  {
    uint8_t reply;

    PROV_TRACE("PROV improv: command 0x%02X\n", (unsigned)cmd);
    p->reply_seq = (uint8_t)((p->reply_seq == 255U) ? 1U : (p->reply_seq + 1U));
    reply = p->reply_seq;
    prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_NONE, reply);
    if (cmd == OWLINK_IMPROV_CMD_WIFI)
    {
      char ssid[OWLINK_SSID_MAX_LEN + 1U];
      char password[OWLINK_PASSWORD_MAX_LEN + 1U];
      uint8_t outcome = NET_BAD;

      if (owlink_improv_wifi(data, len, ssid, password))
      {
        outcome = prov_network(p, ssid, password, -1, now);
      }
      if (outcome == NET_BUSY)
      {
        prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_OTHER, reply);
      }
      else if (outcome == NET_BAD)
      {
        prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_INVALID, reply);
      }
      else if (outcome == NET_OPEN)
      {
        prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_UNABLE, reply);
      }
      else
      {
        /* The try's state follows. */
      }
    }
    else if (cmd == OWLINK_IMPROV_CMD_STATE)
    {
      uint8_t state = prov_improv_state(p);

      prov_out(p, OUT_STATE, state, reply);
      if (state == OWLINK_IMPROV_STATE_PROVISIONED)
      {
        prov_out(p, OUT_RESULT, OWLINK_IMPROV_CMD_STATE, reply);
      }
    }
    else if (cmd == OWLINK_IMPROV_CMD_INFO)
    {
      prov_out(p, OUT_RESULT, OWLINK_IMPROV_CMD_INFO, reply);
    }
    else if (cmd == OWLINK_IMPROV_CMD_SCAN)
    {
      if ((p->state == OWLINK_PROV_ACTIVE) && prov_has_scan(p))
      {
        if (!p->scan_waiting)
        {
          p->scan_waiting = true; /* another 0x04 meanwhile shares the reply */
          p->scan_wait_t0 = now;
          prov_scan_request(p, now);
        }
      }
      else if ((p->state == OWLINK_PROV_STOPPING) || (p->state == OWLINK_PROV_LINGER))
      {
        prov_out(p, OUT_SCAN, OWLINK_IMPROV_CMD_SCAN, reply);
      }
      else
      {
        prov_out(p, OUT_SCAN_END, OWLINK_IMPROV_CMD_SCAN, reply);
      }
    }
    else
    {
      prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_UNKNOWN, reply);
    }
  }
}

/* The queue's head as a framed packet in p->frame: its size (0: nothing to send). */
static size_t prov_frame(owlink_prov_t *p, const owlink_prov_out_t *o)
{
  size_t size = 0U;
  const char *strings[4] = {NULL, NULL, NULL, NULL};
  size_t n = 0U;
  char rssi[8];

  if ((o->kind == OUT_STATE) || (o->kind == OUT_ERROR))
  {
    size = owlink_improv_frame(p->frame, sizeof(p->frame),
                               (o->kind == OUT_STATE) ? OWLINK_IMPROV_TYPE_STATE
                                                      : OWLINK_IMPROV_TYPE_ERROR,
                               &o->value, 1U);
  }
  else if (o->kind == OUT_RESULT)
  {
    if (o->value == OWLINK_IMPROV_CMD_INFO)
    {
      const owlink_prov_config_t *c = &p->cfg;

      strings[0] = (c->firmware_name != NULL) ? c->firmware_name : owlink_prov_default_name;
      strings[1] = (c->firmware_version != NULL) ? c->firmware_version : OWLINK_PROV_VERSION;
      strings[2] = (p->pport.chip != NULL) ? p->pport.chip : "";
      strings[3] = (c->device_name != NULL) ? c->device_name : owlink_prov_default_name;
      n = 4U;
    }
    else if (p->cfg.url != NULL)
    {
      strings[0] = p->cfg.url;
      n = 1U;
    }
    else
    {
      /* No URL: a result with no string. */
    }
    size = owlink_improv_result(p->frame, sizeof(p->frame), o->value, strings, n);
  }
  else if ((o->kind == OUT_SCAN) && (o->next < p->net_count))
  {
    const owlink_web_net_t *e = &p->nets[o->next];

    owlink_improv_rssi(rssi, e->rssi_dbm);
    strings[0] = e->ssid;
    strings[1] = rssi;
    strings[2] = e->open ? "NO" : "YES"; /* a password needed */
    size = owlink_improv_result(p->frame, sizeof(p->frame), OWLINK_IMPROV_CMD_SCAN, strings, 3U);
  }
  else
  {
    size = owlink_improv_result(p->frame, sizeof(p->frame), OWLINK_IMPROV_CMD_SCAN, strings, 0U);
  }

  return size;
}

/* The head entry done: removed (a scan's items one at a time). */
static void prov_out_pop(owlink_prov_t *p, bool whole_reply)
{
  owlink_prov_out_t *o = &p->out[0];
  uint8_t reply = o->reply;
  uint8_t keep = 0U;
  uint8_t i;

  if (!whole_reply && (o->kind == OUT_SCAN) && (o->next < p->net_count))
  {
    o->next++;
  }
  else
  {
    for (i = 1U; i < p->out_n; i++)
    {
      if (!whole_reply || (reply == 0U) || (p->out[i].reply != reply))
      {
        p->out[keep] = p->out[i];
        keep++;
      }
    }
    p->out_n = keep;
  }
}

/* The input parsed while no reply waits: a command after it stays in the input buffer. */
static void prov_parse(owlink_prov_t *p, uint32_t now)
{
  uint16_t used = 0U;

  while ((p->out_n == 0U) && (used < p->input_len))
  {
    uint8_t r = owlink_improv_feed(&p->parser, p->input[used]);

    used++;
    if (r == OWLINK_IMPROV_IN_PACKET)
    {
      prov_command(p, now);
    }
    else if (r == OWLINK_IMPROV_IN_BAD)
    {
      prov_out(p, OUT_ERROR, OWLINK_IMPROV_ERROR_INVALID, 0U);
    }
    else
    {
      /* More bytes. */
    }
  }
  if (used > 0U)
  {
    (void)memmove(p->input, &p->input[used], (size_t)(p->input_len - used));
    p->input_len = (uint16_t)(p->input_len - used);
  }
}

static void prov_improv(owlink_prov_t *p, uint32_t now)
{
  if (p->serial.read != NULL)
  {
    size_t n = p->serial.read(p->serial.ctx, &p->input[p->input_len],
                              OWLINK_PROV_INPUT_MAX - (size_t)p->input_len);

    p->input_len = (uint16_t)(p->input_len + (uint16_t)n);
  }
  prov_parse(p, now);
  if (p->scan_waiting && (prov_since(now, p->scan_wait_t0) >= OWLINK_PROV_SCAN_MS))
  {
    prov_scan_answer(p);
  }

  /* At most one packet a poll; one refused for 2 s goes with the rest of its reply. */
  if (p->out_n > 0U)
  {
    size_t size = prov_frame(p, &p->out[0]);

    if (size == 0U)
    {
      prov_out_pop(p, false);
    }
    else if (p->serial.write(p->serial.ctx, p->frame, size))
    {
      p->refused = false;
      prov_out_pop(p, false);
    }
    else if (!p->refused)
    {
      p->refused = true;
      p->refused_t0 = now;
    }
    else if (prov_since(now, p->refused_t0) >= OWLINK_PROV_REFUSED_MS)
    {
      p->refused = false;
      prov_out_pop(p, true);
    }
    else
    {
      /* Tried again at the next poll. */
    }
  }
  prov_parse(p, now); /* a command left waiting behind the reply just finished */
}

/*---------------------------------------------------------------------------------------
 * The public functions
 *-------------------------------------------------------------------------------------*/

owlink_result_t owlink_prov_config_defaults(owlink_prov_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (cfg != NULL)
  {
    (void)memset(cfg, 0, sizeof(*cfg));
    cfg->web = true;
    cfg->improv = true;
    cfg->try_timeout_ms = 30000U;
    cfg->ap_linger_ms = 15000U;
    cfg->poll_period_ms = 50U;
    cfg->start_on_give_back = true;
    result = OWLINK_OK;
  }

  return result;
}

/* Step 2: the functions the enabled ways in need. */
static owlink_result_t prov_check_port(const owlink_prov_port_t *pp,
                                       const owlink_prov_config_t *cfg)
{
  owlink_result_t result = OWLINK_OK;
  const owlink_prov_net_t *net = pp->net;

  if (cfg->web &&
      ((pp->ap_start == NULL) || (pp->ap_stop == NULL) || (pp->ap_address == NULL) ||
       (net == NULL) || ((cfg->ap_ssid == NULL) && (pp->mac == NULL))))
  {
    result = OWLINK_ERR_PORT;
  }
  else if (cfg->web &&
           ((net->open == NULL) || (net->close == NULL) || (net->accept == NULL) ||
            (net->recv == NULL) || (net->send == NULL) || (net->end == NULL) ||
            (net->udp_recv == NULL) || (net->udp_send == NULL)))
  {
    result = OWLINK_ERR_PORT;
  }
  else if (cfg->improv && (pp->chip == NULL))
  {
    result = OWLINK_ERR_PORT;
  }
  else
  {
    /* Everything needed is there. */
  }

  return result;
}

/* A text of at most @p max bytes (NULL passes). */
static bool prov_text_ok(const char *s, size_t max)
{
  return (s == NULL) || (prov_len(s, max) <= max);
}

/* Step 4: the configuration's values. */
static owlink_result_t prov_check_values(const owlink_prov_config_t *c,
                                         const owlink_prov_port_t *pp,
                                         const owlink_prov_serial_t *serial)
{
  bool ok = true;

  ok = ok && ((c->ap_ssid == NULL) || ((c->ap_ssid[0] != '\0') && prov_text_ok(c->ap_ssid, 32U)));
  ok = ok && ((c->ap_password == NULL) ||
              ((prov_len(c->ap_password, 63U) >= 8U) && prov_text_ok(c->ap_password, 63U)));
  ok = ok && (c->ap_channel <= 13U);
  if (c->improv)
  {
    ok = ok && prov_text_ok(c->device_name, 48U) && prov_text_ok(c->firmware_name, 48U) &&
         prov_text_ok(c->firmware_version, 48U) && prov_text_ok(pp->chip, 48U) &&
         prov_text_ok(c->url, 128U);
    ok = ok && ((c->url == NULL) || (prov_len(c->url, 128U) != 7U));
    if (ok)
    {
      const char *name = (c->firmware_name != NULL) ? c->firmware_name : owlink_prov_default_name;
      const char *version = (c->firmware_version != NULL) ? c->firmware_version
                                                          : OWLINK_PROV_VERSION;
      const char *device = (c->device_name != NULL) ? c->device_name : owlink_prov_default_name;

      ok = ((6U + strlen(name) + strlen(version) + strlen(pp->chip) + strlen(device)) != 10U);
    }
  }
  ok = ok && (c->web || (c->improv && (serial != NULL) && (serial->write != NULL)));
  ok = ok && ((serial == NULL) || (serial->write != NULL));
  ok = ok && (c->poll_period_ms >= 10U) && (c->poll_period_ms <= 1000U);
  ok = ok && (c->try_timeout_ms >= 5000U) && (c->try_timeout_ms <= 300000U);
  ok = ok && (c->ap_linger_ms <= 60000U);
  ok = ok && ((c->timeout_ms == 0U) ||
              ((c->timeout_ms >= 30000U) && (c->timeout_ms <= 86400000U)));
  ok = ok && ((c->cant_connect_ms == 0U) ||
              ((c->cant_connect_ms >= 10000U) && (c->cant_connect_ms <= 86400000U)));
  ok = ok && ((c->cant_connect_ms == 0U) ||
              ((c->timeout_ms > 0U) && (!c->web || (c->ap_password != NULL))));

  return ok ? OWLINK_OK : OWLINK_ERR_CONFIG;
}

static const char owlink_prov_hex[] = "0123456789ABCDEF";

owlink_result_t owlink_prov_init(owlink_prov_t *p, const owlink_prov_setup_t *setup)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  owlink_prov_config_t cfg;
  bool mgr_init = false;

  (void)memset(&cfg, 0, sizeof(cfg));
  if (p != NULL)
  {
    (void)memset(p, 0, sizeof(*p));
  }
  if ((p != NULL) && (setup != NULL) && (setup->m != NULL) && (setup->port != NULL) &&
      (setup->prov_port != NULL) && ((setup->networks != NULL) || (setup->count == 0U)))
  {
    result = OWLINK_OK;
    if (setup->cfg != NULL)
    {
      cfg = *setup->cfg;
    }
    else
    {
      (void)owlink_prov_config_defaults(&cfg);
    }
  }
  if (result == OWLINK_OK)
  {
    result = prov_check_port(setup->prov_port, &cfg);
  }
  if (result == OWLINK_OK)
  {
    owlink_status_t st;
    owlink_result_t r = owlink_get_status(setup->m, &st);

    if (r == OWLINK_ERR_NOT_INIT)
    {
      mgr_init = false;
    }
    else if ((r == OWLINK_OK) || (r == OWLINK_ERR_UNLOCK))
    {
      mgr_init = true;
    }
    else
    {
      result = r; /* ERR_LOCK: nothing set up, call again */
    }
  }
  if ((result == OWLINK_OK) && (mgr_init != (setup->count > 0U)))
  {
    result = OWLINK_ERR_CONFIG;
  }
  if ((result == OWLINK_OK) && (setup->count > 0U))
  {
    result = owlink_networks_check(setup->networks, setup->bssids, setup->count);
  }
  if (result == OWLINK_OK)
  {
    result = prov_check_values(&cfg, setup->prov_port, setup->serial);
  }

  if (result == OWLINK_OK)
  {
    p->m = setup->m;
    p->port = *setup->port;
    p->mgr_config = setup->config;
    p->setup_networks = setup->networks;
    p->setup_bssids = setup->bssids;
    p->setup_count = setup->count;
    p->prev_networks = setup->networks;
    p->prev_bssids = setup->bssids;
    p->prev_count = setup->count;
    p->store = setup->store;
    p->pport = *setup->prov_port;
    if (setup->serial != NULL)
    {
      p->serial = *setup->serial;
      p->has_serial = true;
    }
    p->cfg = cfg;
    p->ready = setup->ready;
    p->ready_user = setup->ready_user;
    p->mgr_init = mgr_init;
    p->state = OWLINK_PROV_OFF;
    p->final_slot = -1;
    p->st.store_result = OWLINK_OK;
    if (cfg.ap_ssid != NULL)
    {
      prov_copy(p->ap_ssid, cfg.ap_ssid, OWLINK_SSID_MAX_LEN);
    }
    else if (cfg.web)
    {
      uint8_t mac[6] = {0U, 0U, 0U, 0U, 0U, 0U};

      p->pport.mac(p->pport.ctx, mac);
      (void)memcpy(p->ap_ssid, "OpenWiFiLink-XXXX", 18U);
      p->ap_ssid[13] = owlink_prov_hex[mac[4] >> 4];
      p->ap_ssid[14] = owlink_prov_hex[mac[4] & 0x0FU];
      p->ap_ssid[15] = owlink_prov_hex[mac[5] >> 4];
      p->ap_ssid[16] = owlink_prov_hex[mac[5] & 0x0FU];
    }
    else
    {
      /* No access point: no SSID needed. */
    }
    owlink_improv_reset(&p->parser);
    prov_read(p);
    p->initialised = true;
  }

  return result;
}

owlink_result_t owlink_prov_start(owlink_prov_t *p)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (p != NULL)
  {
    result = p->initialised ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    p->start_req = true;
    p->stop_req = false;
  }

  return result;
}

owlink_result_t owlink_prov_stop(owlink_prov_t *p)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (p != NULL)
  {
    result = p->initialised ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    p->stop_req = true;
    p->start_req = false;
  }

  return result;
}

owlink_result_t owlink_prov_improv_input(owlink_prov_t *p, const uint8_t *data, size_t len)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((p != NULL) && ((data != NULL) || (len == 0U)))
  {
    result = p->initialised ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if ((result == OWLINK_OK) && p->cfg.improv && p->has_serial)
  {
    size_t room = OWLINK_PROV_INPUT_MAX - (size_t)p->input_len;
    size_t n = (len < room) ? len : room; /* past a full buffer: dropped */

    if (n > 0U)
    {
      (void)memcpy(&p->input[p->input_len], data, n);
      p->input_len = (uint16_t)(p->input_len + (uint16_t)n);
    }
  }

  return result;
}

owlink_result_t owlink_prov_set_event_cb(owlink_prov_t *p, owlink_prov_event_cb_t cb, void *user)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (p != NULL)
  {
    result = p->initialised ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    p->cb = cb;
    p->cb_user = user;
  }

  return result;
}

owlink_result_t owlink_prov_get_status(const owlink_prov_t *p, owlink_prov_status_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
  }
  if ((p != NULL) && (out != NULL))
  {
    result = p->initialised ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    *out = p->st;
    out->state = p->state;
    out->reason = p->reason;
    out->scan_count = p->net_count;
    out->requests_owed = (uint8_t)(p->owed_n - p->owed_at);
    out->improv_state = prov_improv_state(p);
  }

  return result;
}

uint32_t owlink_prov_poll(owlink_prov_t *p)
{
  uint32_t wait = OWLINK_PROV_IDLE_MS;

  if ((p != NULL) && p->initialised)
  {
    uint32_t now = prov_now(p);
#if OWLINK_DEBUG_PROV_TRACE
    owlink_prov_state_t was = p->state;
#endif

    prov_issue(p);
    prov_read(p);
    prov_step(p, now);
    if (p->switch_pending && !prov_owed(p) && p->reading_ok &&
        (p->mgr_state != OWLINK_STATE_CONNECTED))
    {
      p->switch_pending = false;
      prov_intent_switch(p);
    }
    prov_scan_step(p, now);
    if (p->net_open)
    {
      prov_web(p, now);
      prov_udp(p, now);
    }
    if (p->cfg.improv && p->has_serial)
    {
      prov_improv(p, now);
    }
    else
    {
      p->input_len = 0U;
    }
#if OWLINK_DEBUG_PROV_TRACE
    if (p->state != was)
    {
      PROV_TRACE("PROV state: %s -> %s\n", prov_state_names[was], prov_state_names[p->state]);
    }
#endif

    if (((p->out_n > 0U) && !p->refused) || p->start_req || p->stop_req)
    {
      wait = 0U;
    }
    else if ((p->state != OWLINK_PROV_OFF) || p->refused || prov_owed(p))
    {
      wait = p->cfg.poll_period_ms;
    }
    else if (p->cc_running && (p->cfg.cant_connect_ms > 0U))
    {
      uint32_t since = prov_since(now, p->cc_t0);
      uint32_t left = (since < p->cfg.cant_connect_ms) ? (p->cfg.cant_connect_ms - since) : 0U;

      wait = (left < OWLINK_PROV_IDLE_MS) ? left : OWLINK_PROV_IDLE_MS;
    }
    else
    {
      wait = OWLINK_PROV_IDLE_MS;
    }
    if (p->cfg.improv && p->has_serial && (wait > OWLINK_PROV_IMPROV_MS))
    {
      wait = OWLINK_PROV_IMPROV_MS;
    }
  }

  return wait;
}
