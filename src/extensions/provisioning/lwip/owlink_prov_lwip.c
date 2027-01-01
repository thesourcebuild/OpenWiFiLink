/**
 * @file owlink_prov_lwip.c
 * @brief The setup page's network interface over lwIP's raw API (see owlink_prov_lwip.h).
 *
 * A slot is free, open (accepted; its PCB alive), or closed (its PCB gone: tcp_close() or
 * tcp_abort() returned, or the err callback released it) until ended() reads 1. Before every
 * close or abort the callbacks are cleared and the slot released, since tcp_abort() calls the
 * err callback at once and a PCB in LAST_ACK may still call it later.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/lwip/owlink_prov_lwip.h"

#if OWLINK_PROV_LWIP_ON

#include <string.h>

#define SLOT_FREE 0U
#define SLOT_OPEN 1U
#define SLOT_CLOSED 2U

#define LINGER_MS 2000U /* after the last ACK, the client's FIN at most this long */
#define END_MS 5000U    /* from end() to the close at most */

#define SVC_DNS 0U
#define SVC_DHCP 1U

/* One operation's arguments and result, run through the platform's hook. */
typedef struct
{
  owlink_prov_lwip_t *l;
  int32_t slot;
  uint8_t *buf;
  const uint8_t *data;
  size_t len;
  uint8_t svc;
  uint8_t *from;
  uint16_t *from_port;
  const uint8_t *to;
  uint16_t to_port;
  bool dhcp;
  int32_t result;
  bool ok;
} lwip_op_t;

static uint32_t lwip_now(const owlink_prov_lwip_t *l)
{
  return l->cfg.now_ms(l->cfg.now_ctx);
}

static void lwip_run(owlink_prov_lwip_t *l, owlink_prov_lwip_fn_t fn, lwip_op_t *op)
{
  l->cfg.run(l->cfg.run_ctx, fn, op);
}

static bool lwip_slot_ok(const owlink_prov_lwip_t *l, int32_t slot)
{
  (void)l;
  return (slot >= 0) && (slot < (int32_t)OWLINK_PROV_WEB_SLOTS);
}

/*---------------------------------------------------------------------------------------
 * Slots
 *-------------------------------------------------------------------------------------*/

/* The PCB gone: its chain freed, the slot closed. */
static void slot_release(owlink_prov_lwip_slot_t *s)
{
  if (s->chain != NULL)
  {
    (void)pbuf_free(s->chain);
    s->chain = NULL;
  }
  s->pcb = NULL;
  s->state = SLOT_CLOSED;
}

static void pcb_detach(struct tcp_pcb *pcb)
{
  tcp_arg(pcb, NULL);
  tcp_err(pcb, NULL);
  tcp_recv(pcb, NULL);
  tcp_sent(pcb, NULL);
  tcp_poll(pcb, NULL, 0U);
}

/* The callbacks cleared and the slot released, then the abort (it calls no callback now). */
static void slot_abort(owlink_prov_lwip_slot_t *s)
{
  struct tcp_pcb *pcb = s->pcb;

  if (pcb != NULL)
  {
    s->owner->stats.aborted++;
    pcb_detach(pcb);
    slot_release(s);
    tcp_abort(pcb);
  }
}

/* The passive close (the client's FIN came, everything acknowledged); a refused close is an
 * abort. True when aborted: a callback then returns ERR_ABRT. */
static bool slot_close(owlink_prov_lwip_slot_t *s)
{
  struct tcp_pcb *pcb = s->pcb;
  bool aborted = false;

  pcb_detach(pcb);
  slot_release(s);
  if (tcp_close(pcb) != ERR_OK)
  {
    tcp_abort(pcb);
    aborted = true;
    s->owner->stats.aborted++;
  }
  else
  {
    s->owner->stats.closed++;
  }

  return aborted;
}

/*---------------------------------------------------------------------------------------
 * lwIP's callbacks
 *-------------------------------------------------------------------------------------*/

static err_t lwip_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
  owlink_prov_lwip_slot_t *s = (owlink_prov_lwip_slot_t *)arg;
  err_t r = ERR_OK;

  if (p == NULL)
  {
    if (s != NULL)
    {
      s->fin = true; /* the client's FIN */
      if (s->ending && (s->unacked == 0U))
      {
        r = slot_close(s) ? ERR_ABRT : ERR_OK;
      }
    }
  }
  else if ((s == NULL) || (err != ERR_OK) || s->ending)
  {
    tcp_recved(tpcb, p->tot_len); /* not wanted any more */
    (void)pbuf_free(p);
  }
  else if (s->chain == NULL)
  {
    s->chain = p; /* kept: recv() reads it, then tcp_recved() for what it read */
  }
  else
  {
    pbuf_cat(s->chain, p);
  }

  return r;
}

static err_t lwip_sent_cb(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
  owlink_prov_lwip_slot_t *s = (owlink_prov_lwip_slot_t *)arg;
  err_t r = ERR_OK;

  (void)tpcb;
  if (s != NULL)
  {
    s->unacked = (len < s->unacked) ? (s->unacked - len) : 0U;
    if (s->ending && (s->unacked == 0U))
    {
      s->ack_ms = lwip_now(s->owner);
      if (s->fin)
      {
        r = slot_close(s) ? ERR_ABRT : ERR_OK;
      }
    }
  }

  return r;
}

/* lwIP freed the PCB (a reset, an abort of its own): the slot closed. */
static void lwip_err_cb(void *arg, err_t err)
{
  owlink_prov_lwip_slot_t *s = (owlink_prov_lwip_slot_t *)arg;

  (void)err;
  if (s != NULL)
  {
    s->owner->stats.reset++;
    slot_release(s);
  }
}

static err_t lwip_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
  owlink_prov_lwip_t *l = (owlink_prov_lwip_t *)arg;
  err_t r = ERR_OK;
  uint8_t i = 0U;

  if ((l == NULL) || (newpcb == NULL) || (err != ERR_OK))
  {
    r = ERR_VAL;
  }
  else
  {
    while ((i < OWLINK_PROV_WEB_SLOTS) && (l->slots[i].state != SLOT_FREE))
    {
      i++;
    }
    if (i == OWLINK_PROV_WEB_SLOTS)
    {
      l->stats.refused++;
      tcp_abort(newpcb); /* all 3 busy: refused */
      r = ERR_ABRT;
    }
    else
    {
      owlink_prov_lwip_slot_t *s = &l->slots[i];

      (void)memset(s, 0, sizeof(*s));
      l->stats.accepted++;
      s->owner = l;
      s->pcb = newpcb;
      s->state = SLOT_OPEN;
      tcp_arg(newpcb, s);
      tcp_recv(newpcb, lwip_recv_cb);
      tcp_sent(newpcb, lwip_sent_cb);
      tcp_err(newpcb, lwip_err_cb);
      l->accepted[l->accepted_n] = i;
      l->accepted_n++;
    }
  }

  return r;
}

static void lwip_udp_keep(owlink_prov_lwip_t *l, uint8_t svc, struct pbuf *p,
                          const ip_addr_t *addr, u16_t port)
{
  uint8_t n = l->queued[svc];

  if (n < OWLINK_PROV_LWIP_UDP_QUEUE)
  {
    l->queue[svc][n] = p;
    ip_addr_copy(l->from[svc][n], *addr);
    l->from_port[svc][n] = port;
    l->queued[svc] = (uint8_t)(n + 1U);
  }
  else
  {
    (void)pbuf_free(p); /* full: the newest dropped */
    l->dropped++;
  }
}

static void lwip_dns_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                        u16_t port)
{
  (void)pcb;
  lwip_udp_keep((owlink_prov_lwip_t *)arg, SVC_DNS, p, addr, port);
}

static void lwip_dhcp_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                         u16_t port)
{
  (void)pcb;
  lwip_udp_keep((owlink_prov_lwip_t *)arg, SVC_DHCP, p, addr, port);
}

/*---------------------------------------------------------------------------------------
 * The operations, in lwIP's context
 *-------------------------------------------------------------------------------------*/

static void op_close(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_t *l = op->l;
  uint8_t i;
  uint8_t k;

  for (i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
  {
    slot_abort(&l->slots[i]);
    slot_release(&l->slots[i]);
    l->slots[i].state = SLOT_FREE;
  }
  l->accepted_n = 0U;
  if (l->listen != NULL)
  {
    tcp_arg(l->listen, NULL); /* a listening PCB has no recv, sent, err or poll callback */
    tcp_accept(l->listen, NULL);
    (void)tcp_close(l->listen);
    l->listen = NULL;
  }
  for (k = 0U; k < 2U; k++)
  {
    while (l->queued[k] > 0U)
    {
      l->queued[k]--;
      (void)pbuf_free(l->queue[k][l->queued[k]]);
    }
    if (l->udp[k] != NULL)
    {
      udp_recv(l->udp[k], NULL, NULL);
      udp_remove(l->udp[k]);
      l->udp[k] = NULL;
    }
  }
}

static struct udp_pcb *lwip_udp_open(owlink_prov_lwip_t *l, uint16_t port, udp_recv_fn fn)
{
  struct udp_pcb *u = udp_new_ip_type(IPADDR_TYPE_V4);

  if (u != NULL)
  {
    udp_bind_netif(u, l->netif);
    if (udp_bind(u, IP4_ADDR_ANY, port) == ERR_OK)
    {
      udp_recv(u, fn, l);
    }
    else
    {
      udp_remove(u);
      u = NULL;
    }
  }

  return u;
}

static void op_open(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_t *l = op->l;
  struct tcp_pcb *pcb = NULL;
  bool ok = (l->netif != NULL);

  op_close(op); /* every slot free, nothing left of an earlier open */
  if (ok)
  {
    pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    ok = (pcb != NULL);
  }
  if (ok)
  {
    err_t err = ERR_OK;

    tcp_bind_netif(pcb, l->netif);
    ok = (tcp_bind(pcb, IP4_ADDR_ANY, l->cfg.http_port) == ERR_OK);
    if (ok)
    {
      l->listen = tcp_listen_with_backlog_and_err(pcb, (u8_t)OWLINK_PROV_WEB_SLOTS, &err);
      ok = (l->listen != NULL);
    }
    if (ok)
    {
      tcp_arg(l->listen, l);
      tcp_accept(l->listen, lwip_accept_cb);
    }
    else
    {
      (void)tcp_close(pcb); /* not listening yet: freed at once */
    }
  }
  if (ok)
  {
    l->udp[SVC_DNS] = lwip_udp_open(l, l->cfg.dns_port, lwip_dns_cb);
    ok = (l->udp[SVC_DNS] != NULL);
  }
  if (ok && op->dhcp)
  {
    l->udp[SVC_DHCP] = lwip_udp_open(l, l->cfg.dhcp_port, lwip_dhcp_cb);
    ok = (l->udp[SVC_DHCP] != NULL);
  }
  if (!ok)
  {
    op_close(op);
  }
  op->ok = ok;
}

static void op_accept(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_t *l = op->l;

  op->result = -1;
  if (l->accepted_n > 0U)
  {
    uint8_t i;

    op->result = (int32_t)l->accepted[0];
    l->accepted_n--;
    for (i = 0U; i < l->accepted_n; i++)
    {
      l->accepted[i] = l->accepted[i + 1U];
    }
  }
}

static void op_recv(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_slot_t *s = &op->l->slots[op->slot];

  op->result = -1;
  if ((s->state == SLOT_OPEN) && (s->chain != NULL))
  {
    u16_t want = (op->len > 0xFFFFU) ? 0xFFFFU : (u16_t)op->len;
    u16_t n = pbuf_copy_partial(s->chain, op->buf, want, 0U);

    s->chain = pbuf_free_header(s->chain, n);
    tcp_recved(s->pcb, n);
    op->result = (int32_t)n;
  }
  else if ((s->state == SLOT_OPEN) && !s->fin)
  {
    op->result = 0;
  }
  else
  {
    /* Closed, or the client's FIN with nothing left: ended. */
  }
}

static void op_send(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_slot_t *s = &op->l->slots[op->slot];

  op->result = -1;
  if ((s->state == SLOT_OPEN) && !s->ending)
  {
    size_t room = (size_t)tcp_sndbuf(s->pcb);
    u16_t n = (u16_t)((op->len < room) ? op->len : room);
    err_t err = ERR_OK;

    op->result = 0;
    if (n > 0U)
    {
      err = tcp_write(s->pcb, op->data, n, TCP_WRITE_FLAG_COPY);
      if (err == ERR_OK)
      {
        s->unacked += n;
        (void)tcp_output(s->pcb);
        op->result = (int32_t)n;
      }
      else if (err != ERR_MEM)
      {
        op->result = -1;
      }
      else
      {
        /* No room in lwIP's queue now: taken at a later poll. */
      }
    }
  }
}

static void op_end(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_slot_t *s = &op->l->slots[op->slot];
  uint32_t now = lwip_now(op->l);

  if (s->state == SLOT_OPEN)
  {
    s->ending = true;
    s->end_ms = now;
    s->ack_ms = now;
    if (s->chain != NULL)
    {
      tcp_recved(s->pcb, s->chain->tot_len);
      (void)pbuf_free(s->chain);
      s->chain = NULL;
    }
    if (s->fin && (s->unacked == 0U))
    {
      (void)slot_close(s);
    }
  }
}

static void op_ended(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_slot_t *s = &op->l->slots[op->slot];

  op->result = 0;
  if ((s->state == SLOT_OPEN) && s->ending)
  {
    uint32_t now = lwip_now(op->l);

    if ((now - s->end_ms) >= END_MS)
    {
      slot_abort(s); /* not closed within 5 s */
    }
    else if ((s->unacked == 0U) && s->fin)
    {
      (void)slot_close(s);
    }
    else if ((s->unacked == 0U) && ((now - s->ack_ms) >= LINGER_MS))
    {
      slot_abort(s); /* no FIN within 2 s of the last ACK */
    }
    else
    {
      /* Still closing. */
    }
  }
  if (s->state == SLOT_CLOSED)
  {
    s->state = SLOT_FREE; /* read once: the slot may take a new connection */
    op->result = 1;
  }
}

static void op_udp_recv(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_t *l = op->l;
  uint8_t svc = op->svc;

  op->result = 0;
  if (l->queued[svc] > 0U)
  {
    struct pbuf *p = l->queue[svc][0];
    u32_t a = ip4_addr_get_u32(ip_2_ip4(&l->from[svc][0]));
    uint16_t port = l->from_port[svc][0];
    uint8_t i;

    l->queued[svc]--;
    for (i = 0U; i < l->queued[svc]; i++)
    {
      l->queue[svc][i] = l->queue[svc][i + 1U];
      ip_addr_copy(l->from[svc][i], l->from[svc][i + 1U]);
      l->from_port[svc][i] = l->from_port[svc][i + 1U];
    }
    if ((size_t)p->tot_len > op->len)
    {
      op->result = -1; /* didn't fit: dropped */
    }
    else
    {
      op->result = (int32_t)pbuf_copy_partial(p, op->buf, p->tot_len, 0U);
      (void)memcpy(op->from, &a, 4U); /* network order: a.b.c.d */
      *op->from_port = port;
    }
    (void)pbuf_free(p);
  }
}

static void op_udp_send(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;
  owlink_prov_lwip_t *l = op->l;
  struct udp_pcb *u = l->udp[op->svc];
  struct pbuf *p = NULL;

  op->ok = false;
  if ((u != NULL) && (op->len <= 0xFFFFU))
  {
    p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)op->len, PBUF_RAM);
  }
  if (p != NULL)
  {
    ip_addr_t dst;

    IP_ADDR4(&dst, op->to[0], op->to[1], op->to[2], op->to[3]);
    (void)pbuf_take(p, op->data, (u16_t)op->len);
    if (op->svc == SVC_DHCP)
    {
      op->ok = (udp_sendto_if(u, p, &dst, op->to_port, l->netif) == ERR_OK);
    }
    else
    {
      op->ok = (udp_sendto(u, p, &dst, op->to_port) == ERR_OK);
    }
    (void)pbuf_free(p);
  }
}

/*---------------------------------------------------------------------------------------
 * The interface's functions (owlink_prov_net_t)
 *-------------------------------------------------------------------------------------*/

static void lwip_op_init(lwip_op_t *op, void *ctx, int32_t slot)
{
  (void)memset(op, 0, sizeof(*op));
  op->l = (owlink_prov_lwip_t *)ctx;
  op->slot = slot;
}

static bool net_open(void *ctx, const uint8_t ip[4], bool dhcp)
{
  lwip_op_t op;

  (void)ip; /* bound by the netif, which has this address */
  lwip_op_init(&op, ctx, 0);
  op.dhcp = dhcp;
  lwip_run(op.l, op_open, &op);
  return op.ok;
}

static void net_close(void *ctx)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, 0);
  lwip_run(op.l, op_close, &op);
}

static int32_t net_accept(void *ctx)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, 0);
  lwip_run(op.l, op_accept, &op);
  return op.result;
}

static int32_t net_recv(void *ctx, int32_t slot, uint8_t *buf, size_t len)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, slot);
  op.result = -1;
  if (lwip_slot_ok(op.l, slot))
  {
    op.buf = buf;
    op.len = len;
    lwip_run(op.l, op_recv, &op);
  }
  return op.result;
}

static int32_t net_send(void *ctx, int32_t slot, const uint8_t *data, size_t len)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, slot);
  op.result = -1;
  if (lwip_slot_ok(op.l, slot))
  {
    op.data = data;
    op.len = len;
    lwip_run(op.l, op_send, &op);
  }
  return op.result;
}

static void net_end(void *ctx, int32_t slot)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, slot);
  if (lwip_slot_ok(op.l, slot))
  {
    lwip_run(op.l, op_end, &op);
  }
}

static int32_t net_ended(void *ctx, int32_t slot)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, slot);
  op.result = 1;
  if (lwip_slot_ok(op.l, slot))
  {
    lwip_run(op.l, op_ended, &op);
  }
  return op.result;
}

static int32_t net_udp_recv(void *ctx, uint16_t service, uint8_t *buf, size_t len,
                            uint8_t from[4], uint16_t *from_port)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, 0);
  op.svc = (service == 67U) ? SVC_DHCP : SVC_DNS;
  op.buf = buf;
  op.len = len;
  op.from = from;
  op.from_port = from_port;
  lwip_run(op.l, op_udp_recv, &op);
  return op.result;
}

static bool net_udp_send(void *ctx, uint16_t service, const uint8_t to[4], uint16_t to_port,
                         const uint8_t *data, size_t len)
{
  lwip_op_t op;

  lwip_op_init(&op, ctx, 0);
  op.svc = (service == 67U) ? SVC_DHCP : SVC_DNS;
  op.to = to;
  op.to_port = to_port;
  op.data = data;
  op.len = len;
  lwip_run(op.l, op_udp_send, &op);
  return op.ok;
}

owlink_result_t owlink_prov_lwip_init(owlink_prov_lwip_t *l, owlink_prov_net_t *net,
                                      const owlink_prov_lwip_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((l != NULL) && (net != NULL) && (cfg != NULL) && (cfg->run != NULL) &&
      (cfg->now_ms != NULL))
  {
    (void)memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    l->cfg.http_port = (cfg->http_port != 0U) ? cfg->http_port : 80U;
    l->cfg.dns_port = (cfg->dns_port != 0U) ? cfg->dns_port : 53U;
    l->cfg.dhcp_port = (cfg->dhcp_port != 0U) ? cfg->dhcp_port : 67U;
    (void)memset(net, 0, sizeof(*net));
    net->ctx = l;
    net->http_port = l->cfg.http_port;
    net->open = net_open;
    net->close = net_close;
    net->accept = net_accept;
    net->recv = net_recv;
    net->send = net_send;
    net->end = net_end;
    net->ended = net_ended;
    net->udp_recv = net_udp_recv;
    net->udp_send = net_udp_send;
    result = OWLINK_OK;
  }

  return result;
}

void owlink_prov_lwip_set_netif(owlink_prov_lwip_t *l, struct netif *netif)
{
  if (l != NULL)
  {
    l->netif = netif;
  }
}

static void op_stats(void *arg)
{
  lwip_op_t *op = (lwip_op_t *)arg;

  (void)memcpy(op->buf, &op->l->stats, sizeof(op->l->stats));
}

owlink_result_t owlink_prov_lwip_stats(owlink_prov_lwip_t *l, owlink_prov_lwip_stats_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((l != NULL) && (out != NULL) && (l->cfg.run != NULL))
  {
    lwip_op_t op;

    (void)memset(&op, 0, sizeof(op));
    op.l = l;
    op.buf = (uint8_t *)out;
    lwip_run(l, op_stats, &op);
    result = OWLINK_OK;
  }

  return result;
}

#endif /* OWLINK_PROV_LWIP_ON */
