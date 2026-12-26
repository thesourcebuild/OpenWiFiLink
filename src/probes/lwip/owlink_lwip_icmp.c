/**
 * @file owlink_lwip_icmp.c
 * @brief One ICMP echo at a time over an lwIP raw PCB (see owlink_lwip_icmp.h).
 *
 * The PCB is made on the first probe and kept. Its receive callback copies each ICMP packet
 * outside the lock, matches the copy under it, and eats only the reply to the current probe:
 * everything else goes on to lwIP, so the board still answers pings. Each probe has a new
 * sequence number, so a late reply never counts.
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_lwip_icmp.h"

#if OWLINK_LWIP_ICMP_ON

#include <string.h>
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ip.h"
#include "lwip/raw.h"
#include "owlink_map.h"

#define PING_IDLE    0U
#define PING_RUNNING 1U
#define PING_OK      2U
#define PING_FAILED  3U

/* The echo's id ("OW"); the sequence number tells the probes apart. */
#define PING_ID 0x4F57U

static owlink_lwip_icmp_hook_t s_lock = NULL;
static owlink_lwip_icmp_hook_t s_unlock = NULL;
static owlink_lwip_icmp_hook_t s_notify = NULL;
static void *s_arg = NULL;
/* Made by the poller (owlink_lwip_icmp_start()) and kept. */
static struct raw_pcb *s_pcb = NULL;
/* Under the hooks: the latest probe's state and sequence number. */
static uint8_t s_state = PING_IDLE;
static uint16_t s_seq = 0U;

static void ping_lock(void)
{
  if (s_lock != NULL)
  {
    s_lock(s_arg);
  }
}

static void ping_unlock(void)
{
  if (s_unlock != NULL)
  {
    s_unlock(s_arg);
  }
}

/* lwIP's raw receive callback, the payload at the IPv4 header: 1 (eaten, freed here) for the
 * current probe's reply only. */
static u8_t ping_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
  uint8_t copy[OWLINK_ICMP_COPY_MAX];
  u16_t len;
  bool match = false;

  (void)arg;
  (void)pcb;
  (void)addr;
  len = pbuf_copy_partial(p, copy, (u16_t)sizeof(copy), 0U);
  ping_lock();
  if ((s_state == PING_RUNNING) && owlink_icmp_echo_match(copy, len, PING_ID, s_seq))
  {
    s_state = PING_OK;
    match = true;
    if (s_notify != NULL)
    {
      s_notify(s_arg);
    }
  }
  ping_unlock();
  if (match)
  {
    (void)pbuf_free(p);
  }

  return match ? 1U : 0U;
}

void owlink_lwip_icmp_setup(owlink_lwip_icmp_hook_t lock, owlink_lwip_icmp_hook_t unlock,
                            owlink_lwip_icmp_hook_t notify, void *arg)
{
  s_lock = lock;
  s_unlock = unlock;
  s_notify = notify;
  s_arg = arg;
}

bool owlink_lwip_icmp_start(const uint8_t target[4])
{
  struct pbuf *p = NULL;
  bool sent = false;

  if (s_pcb == NULL)
  {
    s_pcb = raw_new(IP_PROTO_ICMP);
    if (s_pcb != NULL)
    {
      raw_recv(s_pcb, ping_recv, NULL);
    }
  }
  if (s_pcb != NULL)
  {
    p = pbuf_alloc(PBUF_IP, (u16_t)OWLINK_ICMP_ECHO_SIZE, PBUF_RAM);
  }
  if (p != NULL)
  {
    ip_addr_t to;
    uint16_t seq;

    /* RUNNING before the send, so a fast reply finds it. */
    ping_lock();
    s_seq++;
    seq = s_seq;
    s_state = PING_RUNNING;
    ping_unlock();
    owlink_icmp_echo_build((uint8_t *)p->payload, PING_ID, seq);
    IP_ADDR4(&to, target[0], target[1], target[2], target[3]);
    if (raw_sendto(s_pcb, p, &to) != ERR_OK)
    {
      /* Sent nothing (a hung driver gives ERR_IF): a failed probe, unless already replaced. */
      ping_lock();
      if ((s_seq == seq) && (s_state == PING_RUNNING))
      {
        s_state = PING_FAILED;
      }
      ping_unlock();
    }
    (void)pbuf_free(p); /* raw_sendto() never takes it */
    sent = true;
  }

  return sent;
}

owlink_probe_read_t owlink_lwip_icmp_read(void)
{
  owlink_probe_read_t result = OWLINK_PROBE_RUNNING;

  ping_lock();
  if (s_state == PING_OK)
  {
    result = OWLINK_PROBE_OK;
  }
  else if (s_state == PING_FAILED)
  {
    result = OWLINK_PROBE_FAILED;
  }
  else
  {
    /* Running, or abandoned. */
  }
  ping_unlock();

  return result;
}

void owlink_lwip_icmp_abandon(void)
{
  ping_lock();
  s_seq++;
  s_state = PING_IDLE;
  ping_unlock();
}

#else

/* ISO C forbids an empty translation unit. */
typedef int owlink_lwip_icmp_unused_t;

#endif /* OWLINK_LWIP_ICMP_ON */
