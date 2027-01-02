/**
 * @file owlink_prov.c
 * @brief The provisioning handler: sessions, tries, the manager's requests, the handler's lists
 *        and the store's edits, the scan list, the setup page, DNS, DHCP and Improv.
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
#define SLOT_READ 1U /* reading into the one request buffer */
#define SLOT_SEND 2U
#define SLOT_ENDING 3U
#define SLOT_WAIT 4U /* accepted, nothing read, no buffer */

/* The list the manager was last given, besides an own index. */
#define LIST_NONE (-1)
#define LIST_CAND (-2)
#define LIST_OTHER (-3) /* the setup's, or the application's */

/* A write marked at routing (besides OWLINK_WEB_ACT_*). */
#define ACT_NONE 0U
#define ACT_SAVE 9U

/* Improv's queued packets. */
#define OUT_STATE 1U
#define OUT_ERROR 2U
#define OUT_RESULT 3U   /* value: the command (0x01 and 0x02: url; 0x03: device info) */
#define OUT_SCAN 4U     /* the scan list from next, then the empty result */
#define OUT_SCAN_END 5U /* the empty result only */

/* A network received: accepted, or why not. */
#define NET_OK 0U
#define NET_BUSY 1U /* a session stopping, a try, a linger, a change pending */
#define NET_BAD 2U
#define NET_OPEN 3U
#define NET_WAIT 4U /* the manager hasn't taken the last list yet */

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
#define OWLINK_PROV_IDLE_CONN_MS 10000U /* a connection that sends nothing */
#define OWLINK_PROV_SETTINGS_MS 5000U  /* the least linger after Save settings */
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
static const char *const prov_page_names[] = {"none",    "setup",       "status", "final",
                                              "refused", "303 /status", "303 /",  "302 portal",
                                              "400",     "404",         "confirm"};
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

/* Which list @p networks is: an own index, LIST_CAND or LIST_OTHER. */
static int8_t prov_list_of(const owlink_prov_t *p, const owlink_network_t *networks)
{
  int8_t which = LIST_OTHER;
  uint8_t k;

  for (k = 0U; k < (uint8_t)OWLINK_PROV_LISTS; k++)
  {
    if (networks == p->own[k].networks)
    {
      which = (int8_t)k;
    }
  }
  if ((networks == &p->cand[0].net) || (networks == &p->cand[1].net))
  {
    which = LIST_CAND;
  }

  return which;
}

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
      if ((r->op == OP_SET) || (r->op == OP_INIT))
      {
        p->mgr_list = prov_list_of(p, r->networks);
        p->mgr_unconfirmed = true; /* until a reading shows the change taken */
      }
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
  prov_req(&p->owed[0], OP_SET, p->prev_networks, p->prev_bssids, p->prev_count);
  prov_req(&p->owed[1], OP_WAKE, NULL, NULL, 0U);
  prov_intent(p, INTENT_SWITCH, 2U);
}

#if OWLINK_PROV_NETWORK_EDIT || (OWLINK_PROV_FIELDS_MAX > 0)
/* In a session, a new live list given to the stopped manager: a stop first, so one not taken yet
 * stays ahead and "stopped" still holds once all is taken. */
static void prov_intent_stop_set(owlink_prov_t *p)
{
  prov_req(&p->owed[0], OP_STOP, NULL, NULL, 0U);
  prov_req(&p->owed[1], OP_WAKE, NULL, NULL, 0U);
  prov_req(&p->owed[2], OP_SET, p->prev_networks, p->prev_bssids, p->prev_count);
  prov_req(&p->owed[3], OP_WAKE, NULL, NULL, 0U);
  prov_intent(p, INTENT_STOP, 4U);
}
#endif

/* The manager's status: a reading (OK, ERR_UNLOCK), or none this poll (ERR_LOCK). */
/* The station's channel from the manager's info, 1 to 14, where the access point stays up while
 * it joins (the only use; a UNO R4's info() is three serial exchanges); 0 otherwise. */
static uint8_t prov_conn_channel(const owlink_prov_t *p)
{
  uint8_t ch = 0U;

  if (p->pport.ap_with_sta && p->mgr_init)
  {
    owlink_info_t info;
    owlink_result_t r;

    (void)memset(&info, 0, sizeof(info));
    r = owlink_get_info(p->m, &info);
    if (((r == OWLINK_OK) || (r == OWLINK_ERR_UNLOCK)) && info.has_channel &&
        (info.channel >= 1U) && (info.channel <= 14U))
    {
      ch = info.channel;
    }
  }

  return ch;
}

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
  if (p->reading_ok && !p->mgr_ncp)
  {
    p->mgr_unconfirmed = false; /* the list last given is the manager's own now */
  }
  if (p->reading_ok)
  {
    bool connected = p->mgr_init && (p->mgr_state == OWLINK_STATE_CONNECTED);

    if (connected && !p->conn_seen)
    {
      p->conn_chan = prov_conn_channel(p); /* a connection's first reading: 0 without one */
    }
    p->conn_seen = connected;
  }
}

/* Busy for a new list: something owed, or the last list not yet taken by the manager. */
static bool prov_waiting(const owlink_prov_t *p)
{
  return prov_owed(p) || p->mgr_unconfirmed;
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
    p->slots[i].list = -1;
    p->slots[i].act = ACT_NONE;
  }
  p->final_slot = -1;
  p->req_slot = -1;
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
 * the station's at its last connection, else the scan's strongest known network's (the likely
 * choice), else its strongest; 0: the default. */
static uint8_t prov_ap_channel(const owlink_prov_t *p)
{
  uint8_t ch = p->cfg.ap_channel;
  uint8_t i;
  size_t k;
  bool known = false;

  if ((ch == 0U) && p->pport.ap_with_sta && (p->conn_chan != 0U))
  {
    ch = p->conn_chan; /* the station's own channel at its last connection: exact */
  }
  else if ((ch == 0U) && p->pport.ap_with_sta && (p->net_count > 0U))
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
 * The handler's lists and values
 *-------------------------------------------------------------------------------------*/

static void prov_slot_end(owlink_prov_t *p, uint8_t i, uint32_t now);

static bool prov_store_open(const owlink_prov_t *p)
{
  return (p->store != NULL) && p->store->opened;
}

/* Own list @p k live: given back and shown. */
static void prov_make_live(owlink_prov_t *p, uint8_t k, bool stored)
{
  p->live = (int8_t)k;
  p->live_stored = stored;
  p->prev_networks = p->own[k].networks;
  p->prev_bssids = p->own[k].bssids;
  p->prev_count = p->own[k].count;
}

#if OWLINK_PROV_NETWORK_EDIT
/* Nothing live: after an erase; the setup's networks never come back (they were erased). */
static void prov_make_empty(owlink_prov_t *p, bool stored)
{
  p->live = -1;
  p->live_stored = stored;
  p->prev_networks = NULL;
  p->prev_bssids = NULL;
  p->prev_count = 0U;
}
#endif

/* An own list a write may fill: never the manager's; the one that isn't live first, else the live
 * one when @p live_ok (a store edit leaves it untouched on failure). -1: none. */
static int8_t prov_free_list(const owlink_prov_t *p, bool live_ok)
{
  int8_t found = -1;
  uint8_t k;

  for (k = 0U; (k < (uint8_t)OWLINK_PROV_LISTS) && (found < 0); k++)
  {
    if (((int8_t)k != p->mgr_list) && ((int8_t)k != p->live))
    {
      found = (int8_t)k;
    }
  }
  if ((found < 0) && live_ok && (p->live >= 0) && (p->live != p->mgr_list))
  {
    found = p->live;
  }

  return found;
}

/* The slots still sending a page that reads own list @p k (-1: none), or with @p values the live
 * values, closed: their page is stale and the browser loads it again. */
static void prov_close_pages(owlink_prov_t *p, int8_t k, bool values, uint32_t now)
{
  uint8_t i;

  for (i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
  {
    const owlink_prov_slot_t *s = &p->slots[i];

    if ((s->state == SLOT_SEND) &&
        (((k >= 0) && (s->list == k)) ||
         (values && (s->page.kind == OWLINK_WEB_PAGE_SETUP) &&
          ((s->page.flags & OWLINK_WEB_F_FIELDS) != 0U))))
    {
      PROV_TRACE("PROV web %u: closed, its page is stale\n", (unsigned)i);
      prov_slot_end(p, i, now);
    }
  }
}

#if OWLINK_PROV_FIELDS_MAX > 0
/* Each field's live value, as the pages show it. */
static void prov_values_refresh(owlink_prov_t *p)
{
  uint8_t i;

  for (i = 0U; i < OWLINK_PROV_FIELDS_MAX; i++)
  {
    p->site.values[i] = (p->values_known && (i < p->cfg.field_count))
                            ? owlink_store_value(&p->values, p->field_keys[i])
                            : NULL;
  }
}

/* The live values read from the store (pages reading them closed first): OK and NO_ENTRY make
 * them known, a failed read unknown. */
static void prov_values_read(owlink_prov_t *p, uint32_t now)
{
  owlink_result_t r;

  prov_close_pages(p, -1, true, now);
  r = owlink_store_read_values(p->store, &p->values);
  p->values_known = (r == OWLINK_OK) || (r == OWLINK_ERR_NO_ENTRY);
  prov_values_refresh(p);
}

#if OWLINK_PROV_NETWORK_EDIT
/* No values, known: after an erase, or a reload that found nothing. */
static void prov_values_clear(owlink_prov_t *p, uint32_t now)
{
  prov_close_pages(p, -1, true, now);
  (void)memset(&p->values, 0, sizeof(p->values));
  p->values_known = true;
  prov_values_refresh(p);
}
#endif

/* The edit's values: each field's, but an empty password's (the stored one stays). */
static uint8_t prov_fields_set(const owlink_prov_t *p, owlink_store_value_t *set)
{
  uint8_t n = 0U;
  uint8_t i;

  for (i = 0U; i < p->cfg.field_count; i++)
  {
    if ((p->cfg.fields[i].type != OWLINK_PROV_FIELD_PASSWORD) || (p->try_values[i][0] != '\0'))
    {
      set[n].key = p->field_keys[i];
      set[n].value = p->try_values[i];
      n++;
    }
  }

  return n;
}
#endif

#if OWLINK_PROV_NETWORK_EDIT || (OWLINK_PROV_FIELDS_MAX > 0)
/* In ACTIVE, a new live list with networks given to the stopped manager at once. */
static void prov_give_live(owlink_prov_t *p)
{
  if ((p->state == OWLINK_PROV_ACTIVE) && (p->prev_count > 0U))
  {
    prov_intent_stop_set(p);
  }
}
#endif

#if OWLINK_PROV_NETWORK_EDIT
/* After a refusal (STALE, a failed erase): the store read again into an own list that is neither
 * live nor the manager's. OK, with another sequence, makes it live (given to the manager, the
 * values read); NO_ENTRY leaves nothing live with @p empty, else the live list not from the
 * store; a failure or no such list changes nothing. */
static void prov_reload_live(owlink_prov_t *p, bool empty, uint32_t now)
{
  int8_t k = prov_free_list(p, false);

  if (k >= 0)
  {
    owlink_result_t r;

    prov_close_pages(p, k, false, now);
    r = owlink_store_reload(p->store, &p->own[k]);
    if ((r == OWLINK_OK) &&
        ((p->live < 0) || !p->live_stored || (p->own[k].sequence != p->own[p->live].sequence)))
    {
      prov_make_live(p, (uint8_t)k, true);
      prov_give_live(p);
#if OWLINK_PROV_FIELDS_MAX > 0
      prov_values_read(p, now);
#endif
    }
    else if (r == OWLINK_ERR_NO_ENTRY)
    {
      if (empty)
      {
        prov_make_empty(p, true);
      }
      else
      {
        p->live_stored = false;
      }
#if OWLINK_PROV_FIELDS_MAX > 0
      prov_values_clear(p, now);
#endif
    }
    else
    {
      /* A failure, or the same record: nothing changes. */
    }
  }
}
#endif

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
  if (p->reading_ok && p->mgr_init && (p->mgr_state == OWLINK_STATE_CONNECTED))
  {
    uint8_t ch = prov_conn_channel(p); /* a roam may have moved it; none: the kept one stays */

    if (ch != 0U)
    {
      p->conn_chan = ch;
    }
  }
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
  p->why = NULL;
  p->why_id = 0U;
  if (fail == OWLINK_PROV_FAIL_JOIN)
  {
    p->why = owlink_reason_name(p->mgr_reason);
  }
  else if (fail == OWLINK_PROV_FAIL_TIMEOUT)
  {
    p->why_id = (uint8_t)OWLINK_PROV_TEXT_TIMEOUT;
  }
  else if (fail == OWLINK_PROV_FAIL_REFUSED)
  {
    p->why = owlink_result_name(result);
  }
  else
  {
    p->why_id = (uint8_t)OWLINK_PROV_TEXT_ENDED;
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

/* The join saved: an edit putting the candidate first (with the page's values when its fields
 * were decoded) into an own list the manager doesn't hold; when it fails, the candidate alone
 * is live, as 0.15.0. The event's id, and *saved and *result, set. */
static owlink_prov_event_id_t prov_save(owlink_prov_t *p, bool *saved, owlink_result_t *result,
                                        uint32_t now)
{
  const owlink_prov_cand_t *c = &p->cand[p->cand_cur];
  owlink_prov_event_id_t id = OWLINK_PROV_EVENT_CONNECTED;
  owlink_result_t r = OWLINK_OK;
  int8_t k = prov_free_list(p, true);

  *saved = false;
  if (k < 0)
  {
    k = 0; /* not reached: at a join the manager holds the candidate, not an own list */
  }
  prov_close_pages(p, k, true, now); /* a page shows fields only with fields */
  if (p->store != NULL)
  {
    owlink_store_edit_t e;
#if OWLINK_PROV_FIELDS_MAX > 0
    owlink_store_value_t set[OWLINK_PROV_FIELDS_MAX];
#endif

    (void)memset(&e, 0, sizeof(e));
    e.op = OWLINK_STORE_EDIT_FIRST;
    e.net = &c->net;
    e.bssid = &c->bssid;
#if OWLINK_PROV_FIELDS_MAX > 0
    if (p->try_fields)
    {
      e.set_count = prov_fields_set(p, set);
      e.set = set;
      e.keep = p->field_keys;
      e.keep_count = p->cfg.field_count;
      e.make_room = true;
    }
    r = owlink_store_edit(p->store, &e, &p->own[k], &p->values);
#else
    r = owlink_store_edit(p->store, &e, &p->own[k], NULL);
#endif
    if (r == OWLINK_OK)
    {
      *saved = true;
      id = OWLINK_PROV_EVENT_SAVED;
      prov_make_live(p, (uint8_t)k, true);
#if OWLINK_PROV_FIELDS_MAX > 0
      p->values_known = true;
      prov_values_refresh(p);
#endif
    }
  }
  if (!*saved)
  {
    (void)owlink_store_data_fill(&p->own[k], &c->net, &c->bssid, 1U, NULL);
    prov_make_live(p, (uint8_t)k, false);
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
  id = prov_save(p, &saved, &result, now);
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
#if OWLINK_PROV_FIELDS_MAX > 0
  if (p->try_fields)
  {
    prov_event_init(&e, OWLINK_PROV_EVENT_VALUES);
    e.result = result;
    prov_emit(p, &e);
  }
#endif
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
#if OWLINK_PROV_FIELDS_MAX > 0
  p->try_fields = false; /* the form sets it once this try began from a page with fields */
#endif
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
  else if (prov_waiting(p))
  {
    outcome = NET_WAIT;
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

/* The session's timeout reached; never while nothing can be given back (a board without a
 * network stays reachable for setup). */
static bool prov_timed_out(const owlink_prov_t *p, uint32_t now)
{
  return (p->cfg.timeout_ms > 0U) && (p->prev_count > 0U) &&
         (prov_since(now, p->session_t0) >= p->cfg.timeout_ms);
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
                        (p->conn_chan == 0U) && p->scan_want;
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
  if (p->req_slot == (int8_t)i)
  {
    p->req_slot = -1; /* the one request buffer, given back */
  }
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

/* A refusal's page: its lead, its reason (a text, or a static text) and the field it is about. */
static void prov_refuse(owlink_prov_slot_t *s, uint8_t lead, uint8_t why_id, const char *why,
                        uint8_t field)
{
  s->page.kind = OWLINK_WEB_PAGE_REFUSED;
  s->page.lead = lead;
  s->page.why_id = why_id;
  s->page.why = why;
  s->page.field = field;
}

#if OWLINK_PROV_FIELDS_MAX > 0
/* The fields decoded into the try's values and checked, in field order, then by the
 * application's check: 0, or the refusal's text with *field (plus 1; 0: none) and *why (the
 * check's message, with text 0). */
static uint8_t prov_fields_decode(owlink_prov_t *p, const owlink_web_request_t *r,
                                  uint8_t *field, const char **why)
{
  const char *values[OWLINK_PROV_FIELDS_MAX];
  uint8_t fail = 0U;
  uint8_t i = 0U;

  *field = 0U;
  *why = NULL;
  while ((fail == 0U) && (i < p->cfg.field_count))
  {
    const owlink_prov_field_t *f = &p->cfg.fields[i];
    const char name[3] = {'f', (char)('0' + (int)i), '\0'};
    char *v = p->try_values[i];
    bool present = false;
    uint8_t got = owlink_web_field(r->body, r->body_len, name, v, OWLINK_STORE_VALUE_MAX,
                                   &present);
    size_t len = strlen(v);
    const char *stored = p->site.values[i];

    if (got == OWLINK_WEB_FORM_BAD)
    {
      fail = (uint8_t)OWLINK_PROV_TEXT_MALFORMED;
    }
    else if (got == OWLINK_WEB_FORM_LONG)
    {
      fail = (uint8_t)OWLINK_PROV_TEXT_FIELD_LONG;
      *field = (uint8_t)(i + 1U);
    }
    else if (f->type == OWLINK_PROV_FIELD_CHECKBOX)
    {
      if (present && (strcmp(v, "1") != 0))
      {
        fail = (uint8_t)OWLINK_PROV_TEXT_MALFORMED;
      }
      v[0] = present ? '1' : '0';
      v[1] = '\0';
    }
    else if (!owlink_store_utf8(v, len))
    {
      fail = (uint8_t)OWLINK_PROV_TEXT_NOT_TEXT;
      *field = (uint8_t)(i + 1U);
    }
    else if (len > (size_t)f->max_len)
    {
      fail = (uint8_t)OWLINK_PROV_TEXT_FIELD_LONG;
      *field = (uint8_t)(i + 1U);
    }
    else if ((f->type == OWLINK_PROV_FIELD_NUMBER) && (strspn(v, "0123456789") != len))
    {
      fail = (uint8_t)OWLINK_PROV_TEXT_DIGITS;
      *field = (uint8_t)(i + 1U);
    }
    else if (f->required && (len == 0U) &&
             ((f->type != OWLINK_PROV_FIELD_PASSWORD) || (stored == NULL)))
    {
      fail = (uint8_t)OWLINK_PROV_TEXT_REQUIRED;
      *field = (uint8_t)(i + 1U);
    }
    else
    {
      /* This one passes. */
    }
    values[i] = ((f->type == OWLINK_PROV_FIELD_PASSWORD) && (len == 0U))
                    ? ((stored != NULL) ? stored : "")
                    : v;
    i++;
  }
  if ((fail == 0U) && (p->cfg.check != NULL) && (p->cfg.field_count > 0U))
  {
    uint8_t bad = p->cfg.field_count; /* left as it is: no field */
    const char *msg = p->cfg.check(p->cfg.check_user, values, p->cfg.field_count, &bad);

    if (msg != NULL)
    {
      *why = msg;
      *field = (bad < p->cfg.field_count) ? (uint8_t)(bad + 1U) : 0U;
      fail = (uint8_t)OWLINK_PROV_TEXT_COUNT; /* the message, not a text */
    }
  }

  return fail;
}

/* The fields are on the page and decoded: a store that opened, fields, the values known. */
static bool prov_fields_shown(const owlink_prov_t *p)
{
  return prov_store_open(p) && (p->cfg.field_count > 0U) && p->values_known;
}
#endif

/* Busy for a page's request: a try, a linger, a change pending, or the manager's list untaken. */
static bool prov_busy(const owlink_prov_t *p)
{
  return (p->state != OWLINK_PROV_ACTIVE) || p->mgr_ncp || prov_waiting(p);
}

/* The fields decoded and checked when shown: true when they refused the form (its page set). */
static bool prov_fields_refused(owlink_prov_t *p, owlink_prov_slot_t *s, uint8_t lead)
{
  bool refused = false;
#if OWLINK_PROV_FIELDS_MAX > 0
  uint8_t field = 0U;
  const char *why = NULL;

  if (prov_fields_shown(p))
  {
    uint8_t fail = prov_fields_decode(p, &p->req, &field, &why);

    if (fail == (uint8_t)OWLINK_PROV_TEXT_COUNT)
    {
      prov_refuse(s, lead, 0U, why, field);
      refused = true;
    }
    else if (fail != 0U)
    {
      prov_refuse(s, lead, fail, NULL, field);
      refused = true;
    }
    else
    {
      /* All passed. */
    }
  }
#else
  (void)p;
  (void)s;
  (void)lead;
#endif
  return refused;
}

/* POST /save with "save": the fields decoded, the settings saved once the request is read. */
static void prov_settings(owlink_prov_t *p, uint8_t i)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const uint8_t lead = (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED;

#if OWLINK_PROV_FIELDS_MAX > 0
  if (!prov_fields_shown(p) || !p->live_stored || (p->prev_count == 0U))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_LIST_CHANGED, NULL, 0U);
  }
  else if (prov_busy(p))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_BUSY, NULL, 0U);
  }
  else if (!prov_fields_refused(p, s, lead))
  {
    s->act = ACT_SAVE;
  }
  else
  {
    /* Refused: its page set. */
  }
#else
  prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_LIST_CHANGED, NULL, 0U);
#endif
}

/* The network received for a form that passed: refused, or the try's page. */
static void prov_form_network(owlink_prov_t *p, uint8_t i, const char *ssid,
                              const char *password, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const uint8_t lead = (uint8_t)OWLINK_PROV_TEXT_NOT_TRIED;
  uint8_t outcome = prov_network(p, ssid, password, (int8_t)i, now);

  if (outcome == NET_BAD)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_NOT_VALID, NULL, 0U);
  }
  else if (outcome == NET_OPEN)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_NO_OPEN, NULL, 0U);
  }
  else if ((outcome == NET_BUSY) || (outcome == NET_WAIT))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_BUSY, NULL, 0U);
  }
  else
  {
#if OWLINK_PROV_FIELDS_MAX > 0
    p->try_fields = prov_fields_shown(p);
#endif
    if ((p->state == OWLINK_PROV_TRYING) && (p->try_phase == TRY_PAGE))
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

/* POST /save: the form decoded and the network received (the busy check first); or, with
 * "save", Save settings. */
static void prov_form(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const owlink_web_request_t *r = &p->req;
  const uint8_t lead = (uint8_t)OWLINK_PROV_TEXT_NOT_TRIED;
  char ssid[OWLINK_SSID_MAX_LEN + 1U];
  char password[OWLINK_PASSWORD_MAX_LEN + 1U];
  char save[2];
  bool is_save = false;
  uint8_t form;

  (void)owlink_web_field(r->body, r->body_len, "save", save, 1U, &is_save);
  form = owlink_web_form(r->body, r->body_len, ssid, password);
  if (r->body_long)
  {
    prov_refuse(s, is_save ? (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED : lead,
                (uint8_t)OWLINK_PROV_TEXT_TOO_LONG, NULL, 0U);
  }
  else if (is_save)
  {
    prov_settings(p, i);
  }
  else if ((p->state == OWLINK_PROV_STOPPING) || (p->state == OWLINK_PROV_TRYING) ||
           (p->state == OWLINK_PROV_LINGER) || p->mgr_ncp)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_TRYING, NULL, 0U);
  }
  else if (prov_waiting(p))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_BUSY, NULL, 0U);
  }
  else if (form == OWLINK_WEB_FORM_BAD)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_MALFORMED, NULL, 0U);
  }
  else if (form == OWLINK_WEB_FORM_LONG)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_TOO_LONG, NULL, 0U);
  }
  else if (form == OWLINK_WEB_FORM_NO_SSID)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_NO_NAME, NULL, 0U);
  }
  else if (prov_fields_refused(p, s, lead))
  {
    /* A field refused: its page set. */
  }
  else
  {
    prov_form_network(p, i, ssid, password, now);
  }
}

#if OWLINK_PROV_NETWORK_EDIT
/* A form number (1 to 10 digits, at most @p max) into *value: false when missing or malformed. */
static bool prov_number(const owlink_web_request_t *r, const char *name, uint32_t max,
                        uint32_t *value)
{
  char text[12];
  bool present = false;
  uint8_t got = owlink_web_field(r->body, r->body_len, name, text, 11U, &present);

  return present && (got == OWLINK_WEB_FORM_OK) && owlink_web_number(text, max, value);
}

/* A network action's fields parsed: true when well formed, with its action, row, sequence and
 * whether it carries confirm=1. */
static bool prov_networks_parse(const owlink_web_request_t *r, uint8_t *act, uint32_t *row,
                                uint32_t *seq, bool *has_confirm)
{
  char action[8];
  char confirm[2];
  bool has_action = false;
  bool ok = (owlink_web_field(r->body, r->body_len, "action", action, 7U, &has_action) ==
             OWLINK_WEB_FORM_OK) &&
            has_action &&
            (owlink_web_field(r->body, r->body_len, "confirm", confirm, 1U, has_confirm) ==
             OWLINK_WEB_FORM_OK) &&
            (!*has_confirm || (strcmp(confirm, "1") == 0));

  *act = ACT_NONE;
  if (ok && (strcmp(action, "clear") == 0))
  {
    *act = OWLINK_WEB_ACT_CLEAR;
  }
  else if (ok)
  {
    *act = (strcmp(action, "up") == 0)       ? OWLINK_WEB_ACT_UP
           : (strcmp(action, "down") == 0)   ? OWLINK_WEB_ACT_DOWN
           : (strcmp(action, "forget") == 0) ? OWLINK_WEB_ACT_FORGET
                                             : ACT_NONE;
    ok = (*act != ACT_NONE) && prov_number(r, "i", 255U, row) &&
         prov_number(r, "seq", 0xFFFFFFFFU, seq) && (*seq != 0U);
  }
  else
  {
    /* Malformed. */
  }

  return ok;
}

/* POST /networks: the checks in their order; a confirmation asked for, or the write marked. */
static void prov_networks(owlink_prov_t *p, uint8_t i)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const owlink_web_request_t *r = &p->req;
  const uint8_t lead = (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED;
  bool has_confirm = false;
  uint8_t act = ACT_NONE;
  uint32_t tok = 0U;
  uint32_t row = 0U;
  uint32_t seq = 0U;

  if (r->body_long)
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_TOO_LONG, NULL, 0U);
  }
  else if (!prov_number(r, "tok", 0xFFFFFFFFU, &tok) || (tok != p->site.tok))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_LIST_CHANGED, NULL, 0U);
  }
  else if (prov_busy(p))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_BUSY, NULL, 0U);
  }
  else if (!p->live_stored || !prov_store_open(p))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_LIST_CHANGED, NULL, 0U);
  }
  else if (!prov_networks_parse(r, &act, &row, &seq, &has_confirm))
  {
    prov_refuse(s, lead, (uint8_t)OWLINK_PROV_TEXT_MALFORMED, NULL, 0U);
  }
  else if (!has_confirm && ((act == OWLINK_WEB_ACT_CLEAR) ||
                            ((act == OWLINK_WEB_ACT_FORGET) && (p->prev_count == 1U))))
  {
    s->page.kind = OWLINK_WEB_PAGE_CONFIRM;
    s->page.action = act;
    s->page.row = (uint8_t)row;
    s->page.seq = seq;
    s->page.site = &p->site;
  }
  else
  {
    s->act = act;
    s->act_i = (uint8_t)row;
    s->act_seq = seq;
  }
}

/* An erase (Forget all, or Forget of the only network): nothing live after it; a failed one is
 * handled like STALE. The store's result. */
static owlink_result_t prov_erase(owlink_prov_t *p, uint32_t now)
{
  owlink_result_t r = owlink_store_erase(p->store);

  if (r == OWLINK_OK)
  {
    prov_make_empty(p, true);
#if OWLINK_PROV_FIELDS_MAX > 0
    prov_values_clear(p, now);
#endif
  }
  else
  {
    prov_reload_live(p, true, now);
  }

  return r;
}

/* A network action's write, run once its request is read: its page and its NETWORKS event. */
static void prov_act_network(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const uint8_t lead = (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED;
  owlink_prov_event_t ev;
  owlink_result_t r = OWLINK_OK;
  int8_t k = prov_free_list(p, true);

  if (s->act == OWLINK_WEB_ACT_CLEAR)
  {
    r = prov_erase(p, now);
    PROV_TRACE("PROV networks: forget all -> %s\n", owlink_result_name(r));
  }
  else
  {
    owlink_store_edit_t e;

    (void)memset(&e, 0, sizeof(e));
    e.sequence = s->act_seq;
    e.op = (s->act == OWLINK_WEB_ACT_FORGET) ? OWLINK_STORE_EDIT_FORGET : OWLINK_STORE_EDIT_MOVE;
    e.i = s->act_i;
    e.j = (s->act == OWLINK_WEB_ACT_UP) ? (uint8_t)(s->act_i - 1U) : (uint8_t)(s->act_i + 1U);
    if (k < 0)
    {
      r = OWLINK_ERR_LOCK; /* not reached: the busy check keeps a list free */
    }
    else
    {
      prov_close_pages(p, k, false, now);
      r = owlink_store_edit(p->store, &e, &p->own[k], NULL);
    }
    PROV_TRACE("PROV networks: %s %u -> %s\n", (s->act == OWLINK_WEB_ACT_UP)     ? "up"
                                               : (s->act == OWLINK_WEB_ACT_DOWN) ? "down"
                                                                                 : "forget",
               (unsigned)s->act_i, owlink_result_name(r));
    if (r == OWLINK_OK)
    {
      prov_make_live(p, (uint8_t)k, true);
      prov_give_live(p);
    }
    else if ((r == OWLINK_ERR_NETWORKS) && (s->act == OWLINK_WEB_ACT_FORGET))
    {
      r = prov_erase(p, now); /* the stored list has that one network: forgetting it erases */
    }
    else if (r == OWLINK_ERR_STALE)
    {
      prov_reload_live(p, false, now);
    }
    else
    {
      /* Another refusal: nothing switches. */
    }
  }
  if (r == OWLINK_OK)
  {
    s->page.kind = OWLINK_WEB_PAGE_TO_ROOT;
  }
  else
  {
    prov_refuse(s, lead,
                ((r == OWLINK_ERR_STALE) || (r == OWLINK_ERR_CONFIG))
                    ? (uint8_t)OWLINK_PROV_TEXT_LIST_CHANGED
                    : (uint8_t)OWLINK_PROV_TEXT_STORE_FAILED,
                NULL, 0U);
  }
  prov_event_init(&ev, OWLINK_PROV_EVENT_NETWORKS);
  ev.result = r;
  prov_emit(p, &ev);
}
#endif

#if OWLINK_PROV_FIELDS_MAX > 0
/* Save settings' write, run once its request is read: the status page and LINGER, or the refused
 * page; its VALUES event either way. */
static void prov_act_settings(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  owlink_store_value_t set[OWLINK_PROV_FIELDS_MAX];
  owlink_store_edit_t e;
  owlink_prov_event_t ev;
  owlink_result_t r;
  int8_t k = -1;

  (void)memset(&e, 0, sizeof(e));
  e.set_count = prov_fields_set(p, set);
  e.set = set;
  e.keep = p->field_keys;
  e.keep_count = p->cfg.field_count;
  e.make_room = true;
#if OWLINK_PROV_NETWORK_EDIT
  k = prov_free_list(p, true);
  prov_close_pages(p, k, true, now);
#else
  prov_close_pages(p, -1, true, now);
#endif
  r = owlink_store_edit(p->store, &e, (k >= 0) ? &p->own[k] : NULL, &p->values);
  PROV_TRACE("PROV settings: saved -> %s\n", owlink_result_name(r));
  if (r == OWLINK_OK)
  {
    p->values_known = true;
    prov_values_refresh(p);
    if (k >= 0)
    {
      prov_make_live(p, (uint8_t)k, true);
      prov_give_live(p);
    }
    p->st.saved = true;
    p->st.store_result = r;
    p->outcome = OWLINK_WEB_OUT_SETTINGS;
    s->page.kind = OWLINK_WEB_PAGE_STATUS;
    s->page.outcome = OWLINK_WEB_OUT_SETTINGS;
    s->page.site = &p->site;
    p->state = OWLINK_PROV_LINGER;
    p->session_joined = false; /* the networks given back at its end */
    p->linger_t0 = now;
    p->linger_ms = (p->cfg.ap_linger_ms < OWLINK_PROV_SETTINGS_MS) ? OWLINK_PROV_SETTINGS_MS
                                                                  : p->cfg.ap_linger_ms;
  }
  else
  {
    prov_refuse(s, (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED, (uint8_t)OWLINK_PROV_TEXT_STORE_FAILED,
                NULL, 0U);
  }
  prov_event_init(&ev, OWLINK_PROV_EVENT_VALUES);
  ev.result = r;
  prov_emit(p, &ev);
}
#endif

/* The write a routing marked, run once the request is read (its stack apart from the read's):
 * ACTIVE and not busy checked again first. */
static void prov_act(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];

  (void)now; /* with neither fields nor editing, no write uses it */
  if (s->act == ACT_NONE)
  {
    /* Nothing marked. */
  }
  else if (prov_busy(p))
  {
    prov_refuse(s, (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED, (uint8_t)OWLINK_PROV_TEXT_BUSY, NULL, 0U);
  }
#if OWLINK_PROV_FIELDS_MAX > 0
  else if (s->act == ACT_SAVE)
  {
    prov_act_settings(p, i, now);
  }
#endif
  else
  {
#if OWLINK_PROV_NETWORK_EDIT
    prov_act_network(p, i, now);
#endif
  }
  s->act = ACT_NONE;
}

/* The setup page's inputs: the scan list, the live list (the names, the limit shown), the
 * buttons, the fields and Save settings as they apply. */
static void prov_setup_page(owlink_prov_t *p, owlink_prov_slot_t *s)
{
  size_t shown = (p->prev_count < OWLINK_STORE_NETWORKS_MAX) ? p->prev_count
                                                             : (size_t)OWLINK_STORE_NETWORKS_MAX;

  s->page.kind = OWLINK_WEB_PAGE_SETUP;
  s->page.nets = p->nets;
  s->page.count = p->net_count;
  s->page.saved = p->prev_networks;
  s->page.saved_count = (uint8_t)shown;
  s->page.saved_more = (uint8_t)(p->prev_count - shown);
  s->page.seq = (p->live >= 0) ? p->own[p->live].sequence : 0U;
  s->list = p->live;
#if OWLINK_PROV_NETWORK_EDIT
  if (p->live_stored && (p->live >= 0) && (p->prev_count > 0U) && prov_store_open(p))
  {
    s->page.flags |= OWLINK_WEB_F_BUTTONS;
  }
#endif
#if OWLINK_PROV_FIELDS_MAX > 0
  if (prov_fields_shown(p))
  {
    s->page.flags |= OWLINK_WEB_F_FIELDS;
    if (p->live_stored && (p->prev_count > 0U))
    {
      s->page.flags |= OWLINK_WEB_F_SAVE;
    }
  }
#endif
}

/* A complete (or bad) request: its response chosen, with its inputs fixed now. */
static void prov_route(owlink_prov_t *p, uint8_t i, uint8_t req, uint32_t now)
{
  owlink_prov_slot_t *s = &p->slots[i];
  const owlink_web_request_t *r = &p->req;

  (void)memset(&s->page, 0, sizeof(s->page));
  (void)memcpy(s->page.ip, p->ap_ip, 4U);
  s->page.port = p->pport.net->http_port;
  s->page.site = &p->site;
  s->list = -1;
  s->act = ACT_NONE;
  s->body = 0U;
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
  else if ((r->method == OWLINK_WEB_POST) && prov_path_is(r, "/networks"))
  {
#if OWLINK_PROV_NETWORK_EDIT
    prov_networks(p, i);
#else
    s->page.kind = OWLINK_WEB_PAGE_NOT_FOUND;
#endif
  }
  else if ((r->method == OWLINK_WEB_GET) && prov_path_is(r, "/"))
  {
    prov_setup_page(p, s);
  }
  else if ((r->method == OWLINK_WEB_GET) && prov_path_is(r, "/status"))
  {
    s->page.kind = OWLINK_WEB_PAGE_STATUS;
    s->page.outcome = p->outcome;
    prov_copy(s->page.ssid, p->st.ssid, OWLINK_SSID_MAX_LEN);
    s->page.has_ip = p->has_sta_ip;
    (void)memcpy(s->page.sta_ip, p->sta_ip, 4U);
    s->page.why = p->why;
    s->page.why_id = p->why_id;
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

/* A slot's bytes read into the one request buffer: a waiting slot takes it with its first byte
 * (the parser reset first), else stays waiting (400 after 10 s); a reading one is routed when
 * its request is complete, or 400 after 5 s from its first byte. */
static void prov_slot_read(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;
  owlink_prov_slot_t *s = &p->slots[i];
  uint8_t buf[OWLINK_PROV_CHUNK];
  uint8_t req = OWLINK_WEB_REQ_MORE;
  bool more = true;

  if (s->state == SLOT_WAIT)
  {
    owlink_web_request_reset(&p->req);
  }
  while (more)
  {
    int32_t n = net->recv(net->ctx, (int32_t)i, buf, sizeof(buf));

    if (n > 0)
    {
      size_t used = 0U;

      if (s->state == SLOT_WAIT)
      {
        s->state = SLOT_READ;
        s->t0 = now; /* its 5 s from its first byte */
        p->req_slot = (int8_t)i;
        p->req_next = (uint8_t)((i + 1U) % OWLINK_PROV_WEB_SLOTS);
      }
      req = owlink_web_feed(&p->req, buf, (size_t)n, &used);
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
  if (s->state == SLOT_WAIT)
  {
    if (prov_since(now, s->t0) >= OWLINK_PROV_IDLE_CONN_MS)
    {
      /* Closed unanswered: a browser's spare connection, used later, would read an answer. */
      PROV_TRACE("PROV web %u: idle, closed\n", (unsigned)i);
      prov_slot_end(p, i, now);
    }
  }
  else if (s->state != SLOT_READ)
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

/* After a read: a marked write run (outside the read's stack), and the buffer given back once its
 * holder is no longer reading. */
static void prov_slot_after(owlink_prov_t *p, uint8_t i, uint32_t now)
{
  if (p->slots[i].state == SLOT_SEND)
  {
    prov_act(p, i, now);
  }
  if ((p->req_slot == (int8_t)i) && (p->slots[i].state != SLOT_READ))
  {
    p->req_slot = -1;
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
    size_t n = owlink_web_response(&s->page, buf, sizeof(buf), s->sent, &s->total, &s->body);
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

/* The web step: (1) new connections wait; (2) the buffer's holder reads; (3) while it is free
 * the waiting slots are offered it in turn, each once; (4) responses go out, ended slots free. */
static void prov_web(owlink_prov_t *p, uint32_t now)
{
  const owlink_prov_net_t *net = p->pport.net;
  uint8_t i;
  uint8_t k = 0U;
  uint8_t first;
  int32_t slot = 0;

  while ((k < OWLINK_PROV_WEB_SLOTS) && p->net_open && (slot >= 0))
  {
    slot = net->accept(net->ctx);
    if ((slot >= 0) && (slot < (int32_t)OWLINK_PROV_WEB_SLOTS))
    {
      owlink_prov_slot_t *s = &p->slots[slot];

      s->state = SLOT_WAIT;
      s->t0 = now;
      s->act = ACT_NONE;
      s->list = -1;
    }
    k++;
  }
  if ((p->req_slot >= 0) && p->net_open)
  {
    uint8_t h = (uint8_t)p->req_slot;

    prov_slot_read(p, h, now);
    prov_slot_after(p, h, now);
  }
  first = p->req_next; /* the turns' order, fixed for this poll */
  for (k = 0U; (k < OWLINK_PROV_WEB_SLOTS) && p->net_open; k++)
  {
    i = (uint8_t)((first + k) % OWLINK_PROV_WEB_SLOTS);
    if ((p->slots[i].state == SLOT_WAIT) && (p->req_slot < 0))
    {
      prov_slot_read(p, i, now);
      prov_slot_after(p, i, now);
    }
  }
  for (i = 0U; (i < OWLINK_PROV_WEB_SLOTS) && p->net_open; i++)
  {
    owlink_prov_slot_t *s = &p->slots[i];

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
      if ((outcome == NET_BUSY) || (outcome == NET_WAIT))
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

/* UTF-8 text of at most @p max bytes (NULL passes). */
static bool prov_utf8_ok(const char *s, size_t max)
{
  size_t n = (s != NULL) ? prov_len(s, max) : 0U;

  return (s == NULL) || ((n <= max) && owlink_store_utf8(s, n));
}

/* A CSS colour token: 1 to 24 bytes of #, letters, digits, ( ) , . % and space (NULL passes), so
 * it can't leave the style block. */
static bool prov_css_ok(const char *s)
{
  static const char allowed[] = "#()%,. 0123456789abcdefghijklmnopqrstuvwxyz"
                                "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  size_t n = (s != NULL) ? prov_len(s, 24U) : 0U;

  return (s == NULL) || ((n >= 1U) && (n <= 24U) && (strspn(s, allowed) == n));
}

/* The logo: 5 to 2048 bytes from "<svg" to "</svg>", without "<script" in any case (NULL
 * passes). */
static bool prov_logo_ok(const char *s)
{
  static const char script[] = "<script";
  size_t n = (s != NULL) ? prov_len(s, 2048U) : 0U;
  bool ok = (s == NULL) || ((n >= 5U) && (n <= 2048U) && (strncmp(s, "<svg", 4U) == 0) &&
                            (n >= 6U) && (strcmp(&s[n - 6U], "</svg>") == 0));
  size_t i;

  for (i = 0U; ok && (s != NULL) && (i < n); i++)
  {
    size_t k = 0U;

    while ((k < 7U) && ((i + k) < n) &&
           ((char)((s[i + k] >= 'A') && (s[i + k] <= 'Z') ? (s[i + k] - 'A' + 'a') : s[i + k]) ==
            script[k]))
    {
      k++;
    }
    ok = (k < 7U);
  }

  return ok;
}

/* Step 5: the page's fields, texts and looks. */
static owlink_result_t prov_check_page(const owlink_prov_config_t *c)
{
#if OWLINK_PROV_FIELDS_MAX > 0
  bool ok = (c->field_count <= OWLINK_PROV_FIELDS_MAX) &&
            ((c->fields != NULL) || (c->field_count == 0U));
#else
  bool ok = (c->field_count == 0U); /* no room for any */
#endif
  uint8_t i;
  uint8_t j;

  for (i = 0U; ok && (i < c->field_count); i++)
  {
    const owlink_prov_field_t *f = &c->fields[i];

    ok = owlink_store_key_ok(f->key) && (f->type <= OWLINK_PROV_FIELD_CHECKBOX) &&
         (f->max_len >= 1U) && (f->max_len <= OWLINK_STORE_VALUE_MAX) &&
         !(f->required && (f->type == OWLINK_PROV_FIELD_CHECKBOX)) &&
         prov_utf8_ok(f->label, 48U) && prov_utf8_ok(f->placeholder, 48U);
    for (j = 0U; ok && (j < i); j++)
    {
      ok = (strcmp(c->fields[j].key, f->key) != 0);
    }
  }
  ok = ok && prov_utf8_ok(c->page_title, 48U) && prov_css_ok(c->accent) &&
       prov_css_ok(c->accent_dark) && prov_logo_ok(c->logo_svg);
  ok = ok && (c->text_count <= (uint8_t)OWLINK_PROV_TEXT_COUNT) &&
       ((c->text != NULL) || (c->text_count == 0U));
  for (i = 0U; ok && (i < c->text_count); i++)
  {
    ok = prov_utf8_ok(c->text[i], OWLINK_PROV_TEXT_MAX);
  }

  return ok ? OWLINK_OK : OWLINK_ERR_CONFIG;
}

/* The page's settings, the lists and the values at init: the store's list loaded only when the
 * manager is initialised (nothing is given to one that doesn't exist). */
static void prov_init_page(owlink_prov_t *p, size_t setup_count)
{
  uint32_t now = prov_now(p);
  uint8_t i;

  p->live = -1;
  p->live_stored = false;
  p->mgr_list = p->mgr_init ? LIST_OTHER : LIST_NONE;
  p->req_slot = -1;
  prov_slots_reset(p);
  p->site.text = p->cfg.text;
  p->site.text_count = p->cfg.text_count;
  p->site.title = p->cfg.page_title;
  p->site.accent = p->cfg.accent;
  p->site.accent_dark = p->cfg.accent_dark;
  p->site.logo_svg = p->cfg.logo_svg;
  p->site.fields = p->cfg.fields;
  p->site.field_count = p->cfg.field_count;
  p->site.tok = (p->port.rand32 != NULL) ? p->port.rand32(p->port.ctx) : now;
  for (i = 0U; i < p->cfg.field_count; i++)
  {
#if OWLINK_PROV_FIELDS_MAX > 0
    p->field_keys[i] = p->cfg.fields[i].key;
#endif
  }
  if (prov_store_open(p))
  {
#if OWLINK_PROV_FIELDS_MAX > 0
    prov_values_read(p, now);
#endif
    if ((setup_count > 0U) && (owlink_store_reload(p->store, &p->own[0]) == OWLINK_OK))
    {
      prov_make_live(p, 0U, true);
    }
  }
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
    result = prov_check_page(&cfg);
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
    prov_init_page(p, setup->count);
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

const char *owlink_prov_value(const owlink_prov_t *p, const char *key)
{
  const char *value = NULL;

#if OWLINK_PROV_FIELDS_MAX > 0
  if ((p != NULL) && p->initialised && p->values_known && (key != NULL))
  {
    value = owlink_store_value(&p->values, key);
  }
#else
  (void)p;
  (void)key;
#endif

  return value;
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
