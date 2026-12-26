/**
 * @file owlink_lwip_dns.c
 * @brief One DNS query at a time over an lwIP UDP PCB (see owlink_lwip_dns.h).
 *
 * Each query gets a PCB of its own, connected to the server, and a new id, so a late answer
 * never counts. The poller makes and frees the PCB (lwIP never frees a UDP PCB by itself): at
 * the read that finds the result, at the deadline, on abandon and on the next start. The
 * receive callback copies the reply into a static buffer (lwIP's context only), parses it
 * outside the lock and records the result under it.
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_lwip_dns.h"

#if OWLINK_LWIP_DNS_ON

#include <string.h>
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"
#include "owlink_map.h"

#define DNS_IDLE    0U
#define DNS_RUNNING 1U
#define DNS_DONE    2U

static owlink_lwip_dns_hook_t s_lock = NULL;
static owlink_lwip_dns_hook_t s_unlock = NULL;
static owlink_lwip_dns_hook_t s_notify = NULL;
static void *s_arg = NULL;
/* Under the hooks: the query's PCB (made and freed by the poller), state, id, name and
 * deadline, and its result. */
static struct udp_pcb *s_pcb = NULL;
static uint8_t s_state = DNS_IDLE;
static uint16_t s_id = 0U;
static const char *s_name = NULL;
static uint32_t s_start_ms = 0U;
static uint32_t s_timeout_ms = 0U;
static owlink_probe_read_t s_result = OWLINK_PROBE_RUNNING;
static int32_t s_code = 0;
/* lwIP's context only: the latest reply. */
static uint8_t s_reply[OWLINK_DNS_REPLY_MAX];

static void dns_lock(void)
{
  if (s_lock != NULL)
  {
    s_lock(s_arg);
  }
}

static void dns_unlock(void)
{
  if (s_unlock != NULL)
  {
    s_unlock(s_arg);
  }
}

/* The query's end (under the lock): its result, and the wake. */
static void dns_end_locked(owlink_probe_read_t result, int32_t code)
{
  s_state = DNS_DONE;
  s_result = result;
  s_code = code;
  if (s_notify != NULL)
  {
    s_notify(s_arg);
  }
}

/* lwIP's UDP receive callback: the reply to the current query ends it; any other is dropped. */
static void dns_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                     u16_t port)
{
  owlink_dns_answer_t ans = {0U, false, {0U, 0U, 0U, 0U}};
  owlink_dns_parse_t outcome = OWLINK_DNS_FOREIGN;
  u16_t len = pbuf_copy_partial(p, s_reply, (u16_t)sizeof(s_reply), 0U);
  const char *name;
  uint16_t id;
  bool current;

  (void)arg;
  (void)addr;
  (void)port;
  (void)pbuf_free(p);
  dns_lock();
  current = (pcb == s_pcb) && (s_state == DNS_RUNNING);
  name = s_name;
  id = s_id;
  dns_unlock();
  if (current)
  {
    outcome = owlink_dns_answer_parse(s_reply, len, id, name, &ans);
  }
  if (outcome != OWLINK_DNS_FOREIGN)
  {
    dns_lock();
    if ((pcb == s_pcb) && (s_state == DNS_RUNNING) && (s_id == id))
    {
      if (outcome == OWLINK_DNS_MALFORMED)
      {
        dns_end_locked(OWLINK_PROBE_FAILED, OWLINK_INET_BAD_RESPONSE);
      }
      else if ((ans.rcode == 0U) && !ans.has_addr)
      {
        dns_end_locked(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ADDRESS); /* NODATA */
      }
      else
      {
        dns_end_locked(OWLINK_PROBE_OK, (int32_t)ans.rcode); /* the server answered */
      }
    }
    dns_unlock();
  }
}

/* Under the lock, at @p now_ms: the deadline applied; the PCB to free (the query ended, or
 * none is current), taken from the state. */
static struct udp_pcb *dns_settle_locked(uint32_t now_ms)
{
  struct udp_pcb *pcb = NULL;

  if ((s_state == DNS_RUNNING) && ((uint32_t)(now_ms - s_start_ms) >= s_timeout_ms))
  {
    dns_end_locked(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
  }
  if ((s_state != DNS_RUNNING) && (s_pcb != NULL))
  {
    pcb = s_pcb;
    s_pcb = NULL;
  }

  return pcb;
}

void owlink_lwip_dns_setup(owlink_lwip_dns_hook_t lock, owlink_lwip_dns_hook_t unlock,
                           owlink_lwip_dns_hook_t notify, void *arg)
{
  s_lock = lock;
  s_unlock = unlock;
  s_notify = notify;
  s_arg = arg;
}

void owlink_lwip_dns_abandon(void)
{
  struct udp_pcb *pcb;

  dns_lock();
  s_state = DNS_IDLE;
  pcb = s_pcb;
  s_pcb = NULL;
  dns_unlock();
  if (pcb != NULL)
  {
    udp_remove(pcb);
  }
}

bool owlink_lwip_dns_start(const uint8_t server[4], const char *name, uint32_t timeout_ms,
                           uint32_t now_ms)
{
  uint8_t query[OWLINK_DNS_QUERY_MAX];
  struct udp_pcb *pcb;
  struct pbuf *p = NULL;
  uint16_t id = 0U;
  size_t len = 0U;
  bool started = false;

  owlink_lwip_dns_abandon();
  pcb = udp_new();
  if (pcb != NULL)
  {
    dns_lock();
    id = (uint16_t)((uint32_t)s_id + 0x9E37U + (now_ms & 0xFFFFU)); /* a new id each query */
    dns_unlock();
    len = owlink_dns_query_build(query, sizeof(query), id, name);
    if (len != 0U)
    {
      p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM);
    }
    if (p == NULL)
    {
      udp_remove(pcb); /* no buffer (or no valid name): skipped */
    }
  }
  if (p != NULL)
  {
    ip_addr_t to;
    err_t err;

    (void)pbuf_take(p, query, (u16_t)len);
    udp_recv(pcb, dns_recv, NULL);
    /* RUNNING before the send, so a fast answer finds it. */
    dns_lock();
    s_pcb = pcb;
    s_state = DNS_RUNNING;
    s_id = id;
    s_name = name;
    s_start_ms = now_ms;
    s_timeout_ms = timeout_ms;
    s_result = OWLINK_PROBE_RUNNING;
    s_code = 0;
    dns_unlock();
    IP_ADDR4(&to, server[0], server[1], server[2], server[3]);
    err = udp_connect(pcb, &to, 53U);
    if (err == ERR_OK)
    {
      err = udp_send(pcb, p);
    }
    (void)pbuf_free(p); /* udp_send() never takes it */
    if (err != ERR_OK)
    {
      dns_lock();
      if ((s_pcb == pcb) && (s_state == DNS_RUNNING))
      {
        dns_end_locked(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
      }
      dns_unlock();
    }
    started = true;
  }

  return started;
}

owlink_probe_read_t owlink_lwip_dns_read(int32_t *code, uint32_t now_ms)
{
  owlink_probe_read_t result = OWLINK_PROBE_RUNNING;
  struct udp_pcb *pcb;

  dns_lock();
  pcb = dns_settle_locked(now_ms);
  if (s_state == DNS_DONE)
  {
    result = s_result;
    *code = s_code;
  }
  dns_unlock();
  if (pcb != NULL)
  {
    udp_remove(pcb);
  }

  return result;
}

void owlink_lwip_dns_check(uint32_t now_ms)
{
  struct udp_pcb *pcb;

  dns_lock();
  pcb = dns_settle_locked(now_ms);
  dns_unlock();
  if (pcb != NULL)
  {
    udp_remove(pcb);
  }
}

#else

/* ISO C forbids an empty translation unit. */
typedef int owlink_lwip_dns_unused_t;

#endif /* OWLINK_LWIP_DNS_ON */
