/**
 * @file owlink_lwip_http.c
 * @brief An HTTP GET over lwIP's raw TCP API, a name resolved first (see owlink_lwip_http.h).
 *
 * Two slots, each a TCP PCB, so a start finds one while the last PCB is still being aborted.
 * A slot is taken at the start and released only by its PCB's err callback, which every end of
 * a PCB calls (lwIP's own and tcp_abort()). connect_requested marks a PCB whose freeing is
 * lwIP's: once set, the poller only marks the slot abandoned, and the PCB's callbacks (the poll
 * one within 500 ms) abort it. A result reached in a callback is recorded, then the PCB aborted.
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_lwip_http.h"

#if OWLINK_LWIP_HTTP_ON

#include <string.h>
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "owlink_map.h"

#define HTTP_IDLE      0U
#define HTTP_RESOLVING 1U
#define HTTP_TCP       2U
#define HTTP_DONE      3U

#define HTTP_SLOTS 2U

typedef struct
{
  struct tcp_pcb *pcb;    /* NULL once released */
  bool used;              /* taken at a start, released by its err callback */
  bool abandoned;         /* its callbacks abort it */
  bool connect_requested; /* its freeing is lwIP's (a connect asked for, or the poller's abort) */
  uint32_t probe;         /* the probe it belongs to */
  uint16_t port;
  uint16_t request_len;
  uint16_t head_len;
  char request[OWLINK_HTTP_REQUEST_MAX]; /* written before the connect */
  uint8_t head[OWLINK_HTTP_STATUS_MAX];  /* lwIP's context only: the response's first bytes */
} http_slot_t;

static owlink_lwip_http_hook_t s_lock = NULL;
static owlink_lwip_http_hook_t s_unlock = NULL;
static owlink_lwip_http_hook_t s_notify = NULL;
static void *s_arg = NULL;
/* Under the hooks: the slots' flags, the current probe and its result; the resolution's PCB
 * (made and freed by the poller). */
static http_slot_t s_slots[HTTP_SLOTS];
static uint32_t s_probe = 0U;
static uint8_t s_slot = 0U;
static uint8_t s_state = HTTP_IDLE;
static struct udp_pcb *s_udp = NULL;
static uint16_t s_dns_id = 0U;
static const char *s_host = NULL;
static uint32_t s_start_ms = 0U;
static uint32_t s_timeout_ms = 0U;
static owlink_probe_read_t s_result = OWLINK_PROBE_RUNNING;
static int32_t s_code = 0;
/* lwIP's context only: the latest DNS reply. */
static uint8_t s_reply[OWLINK_DNS_REPLY_MAX];

static void http_lock(void)
{
  if (s_lock != NULL)
  {
    s_lock(s_arg);
  }
}

static void http_unlock(void)
{
  if (s_unlock != NULL)
  {
    s_unlock(s_arg);
  }
}

static void http_end_locked(owlink_probe_read_t result, int32_t code)
{
  s_state = HTTP_DONE;
  s_result = result;
  s_code = code;
  if (s_notify != NULL)
  {
    s_notify(s_arg);
  }
}

/* @p slot belongs to the current probe, not abandoned (under the lock). */
static bool http_current_locked(const http_slot_t *slot)
{
  return slot->used && (slot->probe == s_probe) && !slot->abandoned;
}

/* A failure with @p code for @p slot's probe, when it is current and has no result yet. */
static void http_fail(const http_slot_t *slot, int32_t code)
{
  http_lock();
  if (http_current_locked(slot) && (s_state != HTTP_DONE) && (s_state != HTTP_IDLE))
  {
    http_end_locked(OWLINK_PROBE_FAILED, code);
  }
  http_unlock();
}

/* @p slot's PCB carries the current probe's GET: else its callback aborts it. */
static bool http_keep(const http_slot_t *slot)
{
  bool keep;

  http_lock();
  keep = http_current_locked(slot) && (s_state == HTTP_TCP);
  http_unlock();

  return keep;
}

/* The PCB's end, whatever it was (lwIP has freed it): the slot released; -1 for the current
 * probe when it has no result yet (a refused or reset connection). */
static void http_err(void *arg, err_t err)
{
  http_slot_t *slot = (http_slot_t *)arg;

  (void)err;
  http_lock();
  if (http_current_locked(slot) && (s_state != HTTP_DONE) && (s_state != HTTP_IDLE))
  {
    http_end_locked(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
  }
  slot->pcb = NULL;
  slot->used = false;
  http_unlock();
}

static err_t http_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
  http_slot_t *slot = (http_slot_t *)arg;
  bool sent = false;

  (void)err; /* always ERR_OK */
  if (http_keep(slot))
  {
    sent = (tcp_write(pcb, slot->request, slot->request_len, TCP_WRITE_FLAG_COPY) == ERR_OK) &&
           (tcp_output(pcb) == ERR_OK);
    if (!sent)
    {
      http_fail(slot, OWLINK_INET_NO_ANSWER);
    }
  }
  if (!sent)
  {
    tcp_abort(pcb);
  }

  return sent ? ERR_OK : ERR_ABRT;
}

static err_t http_sent(void *arg, struct tcp_pcb *pcb, u16_t len)
{
  bool keep = http_keep((http_slot_t *)arg);

  (void)len;
  if (!keep)
  {
    tcp_abort(pcb);
  }

  return keep ? ERR_OK : ERR_ABRT;
}

/* Every 500 ms while the PCB lives: an abandoned one is aborted, idle or not. */
static err_t http_poll(void *arg, struct tcp_pcb *pcb)
{
  return http_sent(arg, pcb, 0U);
}

/* The response's bytes until its status line decides; the peer's close before that: -1 with
 * no byte, else -3. */
static err_t http_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
  http_slot_t *slot = (http_slot_t *)arg;
  bool keep = false;

  (void)err;
  if (p == NULL)
  {
    http_fail(slot, (slot->head_len == 0U) ? OWLINK_INET_NO_ANSWER : OWLINK_INET_BAD_RESPONSE);
  }
  else
  {
    u16_t total = p->tot_len;
    int32_t status = 0;
    bool decided;

    if (slot->head_len < (uint16_t)sizeof(slot->head))
    {
      slot->head_len = (uint16_t)(slot->head_len +
                                  pbuf_copy_partial(p, &slot->head[slot->head_len],
                                                    (u16_t)(sizeof(slot->head) - slot->head_len),
                                                    0U));
    }
    (void)pbuf_free(p);
    decided = owlink_http_status_parse(slot->head, slot->head_len, &status);
    http_lock();
    keep = http_current_locked(slot) && (s_state == HTTP_TCP);
    if (keep && decided)
    {
      http_end_locked((status > 0) ? OWLINK_PROBE_OK : OWLINK_PROBE_FAILED, status);
      keep = false;
    }
    http_unlock();
    if (keep)
    {
      tcp_recved(pcb, total);
    }
  }
  if (!keep)
  {
    tcp_abort(pcb);
  }

  return keep ? ERR_OK : ERR_ABRT;
}

/* The DNS reply for the current probe's name: its address connects the slot's PCB (the
 * connect asked for under the lock, unless abandoned); any other answer is -2. */
static void http_dns_recv(void *arg, struct udp_pcb *upcb, struct pbuf *p, const ip_addr_t *addr,
                          u16_t port)
{
  owlink_dns_answer_t ans = {0U, false, {0U, 0U, 0U, 0U}};
  owlink_dns_parse_t outcome = OWLINK_DNS_FOREIGN;
  u16_t len = pbuf_copy_partial(p, s_reply, (u16_t)sizeof(s_reply), 0U);
  http_slot_t *slot = NULL;
  struct tcp_pcb *pcb = NULL;
  ip_addr_t to;
  const char *host;
  uint16_t id;
  bool current;

  (void)arg;
  (void)addr;
  (void)port;
  (void)pbuf_free(p);
  ip_addr_set_zero(&to);
  http_lock();
  current = (upcb == s_udp) && (s_state == HTTP_RESOLVING);
  host = s_host;
  id = s_dns_id;
  http_unlock();
  if (current)
  {
    outcome = owlink_dns_answer_parse(s_reply, len, id, host, &ans);
  }
  if (outcome != OWLINK_DNS_FOREIGN)
  {
    http_lock();
    if ((upcb == s_udp) && (s_state == HTTP_RESOLVING) && (s_dns_id == id))
    {
      if ((outcome == OWLINK_DNS_ANSWER) && (ans.rcode == 0U) && ans.has_addr &&
          !s_slots[s_slot].abandoned)
      {
        slot = &s_slots[s_slot];
        slot->connect_requested = true;
        pcb = slot->pcb;
        s_state = HTTP_TCP;
        IP_ADDR4(&to, ans.addr[0], ans.addr[1], ans.addr[2], ans.addr[3]);
      }
      else
      {
        http_end_locked(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ADDRESS); /* PCB: the poller's */
      }
    }
    http_unlock();
  }
  if ((pcb != NULL) && (tcp_connect(pcb, &to, slot->port, http_connected) != ERR_OK))
  {
    /* Still CLOSED, never registered: its caller frees it. */
    http_fail(slot, OWLINK_INET_NO_ANSWER);
    tcp_abort(pcb);
  }
}

/* Under the lock, at @p now_ms: the deadline applied (the PCB abandoned); the UDP PCB to free
 * once resolved, and the current never-connected TCP PCB to abort once the probe ended. */
static void http_settle_locked(uint32_t now_ms, struct udp_pcb **udp, struct tcp_pcb **tcp)
{
  http_slot_t *slot = &s_slots[s_slot];
  bool mine = slot->used && (slot->probe == s_probe);

  if (((s_state == HTTP_RESOLVING) || (s_state == HTTP_TCP)) &&
      ((uint32_t)(now_ms - s_start_ms) >= s_timeout_ms))
  {
    http_end_locked(OWLINK_PROBE_FAILED, (s_state == HTTP_RESOLVING) ? OWLINK_INET_NO_ADDRESS
                                                                     : OWLINK_INET_NO_ANSWER);
    if (mine)
    {
      slot->abandoned = true;
    }
  }
  if ((s_state != HTTP_RESOLVING) && (s_udp != NULL))
  {
    *udp = s_udp;
    s_udp = NULL;
  }
  if (mine && (s_state == HTTP_DONE) && !slot->connect_requested)
  {
    slot->connect_requested = true;
    slot->abandoned = true;
    *tcp = slot->pcb;
  }
}

static void http_free(struct udp_pcb *udp, struct tcp_pcb *tcp)
{
  if (udp != NULL)
  {
    udp_remove(udp);
  }
  if (tcp != NULL)
  {
    tcp_abort(tcp); /* never connected: its err callback releases the slot */
  }
}

void owlink_lwip_http_setup(owlink_lwip_http_hook_t lock, owlink_lwip_http_hook_t unlock,
                            owlink_lwip_http_hook_t notify, void *arg)
{
  s_lock = lock;
  s_unlock = unlock;
  s_notify = notify;
  s_arg = arg;
}

void owlink_lwip_http_abandon(void)
{
  http_slot_t *slot = &s_slots[s_slot];
  struct udp_pcb *udp;
  struct tcp_pcb *tcp = NULL;

  http_lock();
  if (slot->used && (slot->probe == s_probe))
  {
    slot->abandoned = true;
    if (!slot->connect_requested)
    {
      slot->connect_requested = true;
      tcp = slot->pcb;
    }
  }
  s_probe++;
  s_state = HTTP_IDLE;
  udp = s_udp;
  s_udp = NULL;
  http_unlock();
  http_free(udp, tcp);
}

/* A free slot's index, or HTTP_SLOTS. */
static uint8_t http_free_slot(void)
{
  uint8_t i = 0U;

  http_lock();
  while ((i < HTTP_SLOTS) && s_slots[i].used)
  {
    i++;
  }
  http_unlock();

  return i;
}

/* The resolution's query to @p server for @p host: its PCB connected and the query sent;
 * false when it couldn't be sent. */
static bool http_resolve(struct udp_pcb *udp, struct pbuf *p, const uint8_t server[4])
{
  ip_addr_t to;
  err_t err;

  IP_ADDR4(&to, server[0], server[1], server[2], server[3]);
  err = udp_connect(udp, &to, 53U);
  if (err == ERR_OK)
  {
    err = udp_send(udp, p);
  }
  (void)pbuf_free(p); /* udp_send() never takes it */

  return err == ERR_OK;
}

bool owlink_lwip_http_start(const uint8_t server[4], const char *host, const char *path,
                            uint16_t port, uint32_t timeout_ms, uint32_t now_ms)
{
  uint8_t query[OWLINK_DNS_QUERY_MAX];
  uint8_t ip[4];
  bool v4 = owlink_inet_ipv4_parse(host, ip);
  uint8_t i;
  http_slot_t *slot = NULL;
  struct udp_pcb *udp = NULL;
  struct tcp_pcb *pcb = NULL;
  struct pbuf *p = NULL;
  uint16_t id = 0U;
  size_t qlen = 0U;
  size_t rlen = 0U;
  bool ok;

  owlink_lwip_http_abandon();
  i = http_free_slot();
  ok = (i < HTTP_SLOTS);
  if (ok)
  {
    slot = &s_slots[i];
    rlen = owlink_http_request_build(slot->request, sizeof(slot->request), host, port, path);
    ok = (rlen != 0U);
  }
  if (ok && !v4)
  {
    http_lock();
    id = (uint16_t)((uint32_t)s_dns_id + 0x9E37U + (now_ms & 0xFFFFU)); /* a new id */
    http_unlock();
    qlen = owlink_dns_query_build(query, sizeof(query), id, host);
    udp = (qlen != 0U) ? udp_new() : NULL;
    p = (udp != NULL) ? pbuf_alloc(PBUF_TRANSPORT, (u16_t)qlen, PBUF_RAM) : NULL;
    ok = (p != NULL);
  }
  if (ok)
  {
    pcb = tcp_new();
    ok = (pcb != NULL);
  }
  if (!ok)
  {
    /* No slot, PCB or buffer: skipped, nothing kept. */
    if (p != NULL)
    {
      (void)pbuf_free(p);
    }
    if (udp != NULL)
    {
      udp_remove(udp);
    }
  }
  else
  {
    slot->request_len = (uint16_t)rlen;
    slot->head_len = 0U;
    slot->port = port;
    tcp_arg(pcb, slot);
    tcp_err(pcb, http_err);
    tcp_recv(pcb, http_recv);
    tcp_sent(pcb, http_sent);
    tcp_poll(pcb, http_poll, 1U);
    if (udp != NULL)
    {
      (void)pbuf_take(p, query, (u16_t)qlen);
      udp_recv(udp, http_dns_recv, NULL);
    }
    /* Everything in place before the connect or the query: an answer or the connected
     * callback (arduino-pico: in lwIP's task) may come before this returns. */
    http_lock();
    s_probe++;
    slot->pcb = pcb;
    slot->used = true;
    slot->abandoned = false;
    slot->connect_requested = v4;
    slot->probe = s_probe;
    s_slot = i;
    s_state = v4 ? HTTP_TCP : HTTP_RESOLVING;
    s_udp = udp;
    s_dns_id = id;
    s_host = host;
    s_start_ms = now_ms;
    s_timeout_ms = timeout_ms;
    s_result = OWLINK_PROBE_RUNNING;
    s_code = 0;
    http_unlock();
    if (v4)
    {
      ip_addr_t to;

      IP_ADDR4(&to, ip[0], ip[1], ip[2], ip[3]);
      if (tcp_connect(pcb, &to, port, http_connected) != ERR_OK)
      {
        /* Still CLOSED, never registered: aborted here, read FAILED -1 next. */
        http_fail(slot, OWLINK_INET_NO_ANSWER);
        tcp_abort(pcb);
      }
    }
    else if (!http_resolve(udp, p, server))
    {
      http_fail(slot, OWLINK_INET_NO_ADDRESS); /* the PCBs: freed at the next read */
    }
    else
    {
      /* Resolving. */
    }
  }

  return ok;
}

owlink_probe_read_t owlink_lwip_http_read(int32_t *code, uint32_t now_ms)
{
  owlink_probe_read_t result = OWLINK_PROBE_RUNNING;
  struct udp_pcb *udp = NULL;
  struct tcp_pcb *tcp = NULL;

  http_lock();
  http_settle_locked(now_ms, &udp, &tcp);
  if (s_state == HTTP_DONE)
  {
    result = s_result;
    *code = s_code;
  }
  http_unlock();
  http_free(udp, tcp);

  return result;
}

void owlink_lwip_http_check(uint32_t now_ms)
{
  struct udp_pcb *udp = NULL;
  struct tcp_pcb *tcp = NULL;

  http_lock();
  http_settle_locked(now_ms, &udp, &tcp);
  http_unlock();
  http_free(udp, tcp);
}

#else

/* ISO C forbids an empty translation unit. */
typedef int owlink_lwip_http_unused_t;

#endif /* OWLINK_LWIP_HTTP_ON */
