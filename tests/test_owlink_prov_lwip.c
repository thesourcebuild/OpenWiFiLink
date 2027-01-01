/**
 * @file test_owlink_prov_lwip.c
 * @brief Host test of the setup page's lwIP interface (SCENARIOS.md: L02). C only.
 *
 * Built against lwIP's own headers (tests/lwip_host), no lwIP source: this file fakes the raw
 * API, keeps pbuf chains, runs the callbacks as lwIP does (tcp_abort() calls a set err callback
 * at once), and counts a violation for an lwIP call outside the run hook and lwIP's callbacks, a
 * call on a freed PCB, a recv/sent/err/poll call on a listening PCB, or an err callback met on
 * an abort or close of the interface's own.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "extensions/provisioning/lwip/owlink_prov_lwip.h"

#if !OWLINK_PROV_LWIP_ON
#error "build with OWLINK_PROV_LWIP=1 and lwIP's headers"
#endif

static int s_checks = 0;
static int s_failures = 0;
static int s_violations = 0;

#define CHECK(cond)                                                                        \
  do                                                                                       \
  {                                                                                        \
    s_checks++;                                                                            \
    if (!(cond))                                                                           \
    {                                                                                      \
      s_failures++;                                                                        \
      printf("  FAIL line %d: %s\n", (int)__LINE__, #cond);                                \
    }                                                                                      \
  } while (0)

static void violation(const char *what)
{
  s_violations++;
  printf("  VIOLATION: %s\n", what);
}

/* ---- The context: the run hook and lwIP's callbacks -------------------------------------- */

static int s_in_run = 0;  /* inside the run hook */
static int s_lwip = 0;    /* inside a callback the fake runs */
static int s_runs = 0;    /* run hook calls */
static uint32_t s_clock = 1000U;

static void in_context(const char *call)
{
  if ((s_in_run == 0) && (s_lwip == 0))
  {
    printf("  (%s)\n", call);
    violation("an lwIP call outside the run hook and lwIP's callbacks");
  }
}

static void t_run(void *ctx, owlink_prov_lwip_fn_t fn, void *arg)
{
  (void)ctx;
  if (s_in_run != 0)
  {
    violation("the run hook nested");
  }
  s_runs++;
  s_in_run++;
  fn(arg);
  s_in_run--;
}

static uint32_t t_now(void *ctx)
{
  (void)ctx;
  return s_clock;
}

/* lwIP's own constant (ip.c), which IP4_ADDR_ANY names. */
const ip_addr_t ip_addr_any = IPADDR4_INIT(IPADDR_ANY);

/* ---- pbufs ------------------------------------------------------------------------------- */

static int s_pbufs = 0; /* nodes alive */

static struct pbuf *node(const uint8_t *data, u16_t len)
{
  struct pbuf *p = (struct pbuf *)calloc(1U, sizeof(struct pbuf) + len);

  p->payload = (void *)(p + 1);
  p->len = len;
  p->tot_len = len;
  p->ref = 1U;
  if (data != NULL)
  {
    memcpy(p->payload, data, len);
  }
  s_pbufs++;
  return p;
}

struct pbuf *pbuf_alloc(pbuf_layer layer, u16_t length, pbuf_type type)
{
  (void)layer;
  (void)type;
  in_context("pbuf_alloc");
  return node(NULL, length);
}

u8_t pbuf_free(struct pbuf *p)
{
  u8_t n = 0U;

  in_context("pbuf_free");
  while (p != NULL)
  {
    struct pbuf *next = p->next;

    free(p);
    s_pbufs--;
    n++;
    p = next;
  }
  return n;
}

err_t pbuf_take(struct pbuf *buf, const void *dataptr, u16_t len)
{
  in_context("pbuf_take");
  memcpy(buf->payload, dataptr, len);
  return ERR_OK;
}

u16_t pbuf_copy_partial(const struct pbuf *p, void *dataptr, u16_t len, u16_t offset)
{
  u16_t n = 0U;

  in_context("pbuf_copy_partial");
  while ((p != NULL) && (n < len))
  {
    if (offset >= p->len)
    {
      offset = (u16_t)(offset - p->len);
    }
    else
    {
      u16_t k = (u16_t)(p->len - offset);

      if (k > (u16_t)(len - n))
      {
        k = (u16_t)(len - n);
      }
      memcpy((uint8_t *)dataptr + n, (const uint8_t *)p->payload + offset, k);
      n = (u16_t)(n + k);
      offset = 0U;
    }
    p = p->next;
  }
  return n;
}

struct pbuf *pbuf_free_header(struct pbuf *q, u16_t size)
{
  in_context("pbuf_free_header");
  while ((q != NULL) && (size > 0U))
  {
    if (size >= q->len)
    {
      struct pbuf *next = q->next;

      size = (u16_t)(size - q->len);
      free(q);
      s_pbufs--;
      q = next;
    }
    else
    {
      q->payload = (uint8_t *)q->payload + size;
      q->len = (u16_t)(q->len - size);
      q->tot_len = (u16_t)(q->tot_len - size);
      size = 0U;
    }
  }
  return q;
}

void pbuf_cat(struct pbuf *head, struct pbuf *tail)
{
  struct pbuf *p = head;

  in_context("pbuf_cat");
  for (;;)
  {
    p->tot_len = (u16_t)(p->tot_len + tail->tot_len);
    if (p->next == NULL)
    {
      break;
    }
    p = p->next;
  }
  p->next = tail;
}

/* ---- UDP --------------------------------------------------------------------------------- */

#define MAX_PCB 64

typedef struct
{
  struct udp_pcb pcb; /* first */
  bool live;
  const struct netif *netif;
  u16_t port;
  udp_recv_fn recv;
  void *recv_arg;
  int sends;
  bool sent_if;
  const struct netif *sent_netif;
  uint8_t sent_to[4];
  u16_t sent_port;
  uint8_t sent[700];
  u16_t sent_len;
} fake_udp_t;

static fake_udp_t s_udp[MAX_PCB];
static int s_udp_n = 0;

static fake_udp_t *fu(struct udp_pcb *pcb)
{
  fake_udp_t *f = (fake_udp_t *)(void *)pcb;

  if (!f->live)
  {
    violation("a udp_* call on a freed PCB");
  }
  return f;
}

struct udp_pcb *udp_new_ip_type(u8_t type)
{
  fake_udp_t *f = &s_udp[s_udp_n++];

  (void)type;
  in_context("udp_new_ip_type");
  memset(f, 0, sizeof(*f));
  f->live = true;
  return &f->pcb;
}

void udp_bind_netif(struct udp_pcb *pcb, const struct netif *netif)
{
  in_context("udp_bind_netif");
  fu(pcb)->netif = netif;
}

err_t udp_bind(struct udp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port)
{
  (void)ipaddr;
  in_context("udp_bind");
  fu(pcb)->port = port;
  return ERR_OK;
}

void udp_recv(struct udp_pcb *pcb, udp_recv_fn recv, void *recv_arg)
{
  in_context("udp_recv");
  fu(pcb)->recv = recv;
  fu(pcb)->recv_arg = recv_arg;
}

static void udp_record(fake_udp_t *f, struct pbuf *p, const ip_addr_t *dst, u16_t port)
{
  u32_t a = ip4_addr_get_u32(ip_2_ip4(dst));

  f->sends++;
  memcpy(f->sent_to, &a, 4U);
  f->sent_port = port;
  f->sent_len = pbuf_copy_partial(p, f->sent, (u16_t)sizeof(f->sent), 0U);
}

err_t udp_sendto(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *dst_ip, u16_t dst_port)
{
  fake_udp_t *f = fu(pcb);

  in_context("udp_sendto");
  f->sent_if = false;
  udp_record(f, p, dst_ip, dst_port);
  return ERR_OK;
}

err_t udp_sendto_if(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *dst_ip, u16_t dst_port,
                    struct netif *netif)
{
  fake_udp_t *f = fu(pcb);

  in_context("udp_sendto_if");
  f->sent_if = true;
  f->sent_netif = netif;
  udp_record(f, p, dst_ip, dst_port);
  return ERR_OK;
}

void udp_remove(struct udp_pcb *pcb)
{
  in_context("udp_remove");
  fu(pcb)->live = false;
}

/* ---- TCP --------------------------------------------------------------------------------- */

typedef struct
{
  struct tcp_pcb pcb; /* first */
  bool live;          /* lwIP still has it */
  bool listening;
  bool closed;        /* tcp_close() returned: LAST_ACK, alive in lwIP */
  int aborts;
  int closes;
  void *arg;
  tcp_accept_fn accept;
  tcp_recv_fn recv;
  tcp_sent_fn sent;
  tcp_err_fn err;
  tcp_poll_fn poll;
  const struct netif *netif;
  u16_t port;
  uint8_t written[8192];
  size_t written_len;
  uint32_t recved; /* tcp_recved() total */
} fake_tcp_t;

static fake_tcp_t s_tcp[MAX_PCB];
static int s_tcp_n = 0;
static err_t s_write_err = ERR_OK;
static err_t s_bind_err = ERR_OK;
static bool s_in_abort = false;
static int s_err_calls = 0; /* err callbacks the fake made */

static fake_tcp_t *ft(struct tcp_pcb *pcb, const char *call)
{
  fake_tcp_t *f = (fake_tcp_t *)(void *)pcb;

  in_context(call);
  if (!f->live)
  {
    printf("  (%s)\n", call);
    violation("a tcp_* call on a freed PCB");
  }
  return f;
}

static fake_tcp_t *fconn(struct tcp_pcb *pcb, const char *call)
{
  fake_tcp_t *f = ft(pcb, call);

  if (f->listening)
  {
    printf("  (%s)\n", call);
    violation("a callback set on a listening PCB (lwIP asserts)");
  }
  return f;
}

static fake_tcp_t *tcp_alloc_fake(void)
{
  fake_tcp_t *f = &s_tcp[s_tcp_n++];

  memset(f, 0, sizeof(*f));
  f->live = true;
  f->pcb.snd_buf = 2048U;
  return f;
}

struct tcp_pcb *tcp_new_ip_type(u8_t type)
{
  (void)type;
  in_context("tcp_new_ip_type");
  return &tcp_alloc_fake()->pcb;
}

void tcp_bind_netif(struct tcp_pcb *pcb, const struct netif *netif)
{
  ft(pcb, "tcp_bind_netif")->netif = netif;
}

err_t tcp_bind(struct tcp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port)
{
  (void)ipaddr;
  ft(pcb, "tcp_bind")->port = port;
  return s_bind_err;
}

struct tcp_pcb *tcp_listen_with_backlog_and_err(struct tcp_pcb *pcb, u8_t backlog, err_t *err)
{
  fake_tcp_t *old = ft(pcb, "tcp_listen_with_backlog_and_err");
  fake_tcp_t *l = tcp_alloc_fake();

  (void)backlog;
  l->listening = true;
  l->netif = old->netif;
  l->port = old->port;
  old->live = false; /* lwIP frees the original PCB */
  if (err != NULL)
  {
    *err = ERR_OK;
  }
  return &l->pcb;
}

void tcp_arg(struct tcp_pcb *pcb, void *arg)
{
  ft(pcb, "tcp_arg")->arg = arg;
}

void tcp_accept(struct tcp_pcb *pcb, tcp_accept_fn accept)
{
  ft(pcb, "tcp_accept")->accept = accept;
}

void tcp_recv(struct tcp_pcb *pcb, tcp_recv_fn recv)
{
  fconn(pcb, "tcp_recv")->recv = recv;
}

void tcp_sent(struct tcp_pcb *pcb, tcp_sent_fn sent)
{
  fconn(pcb, "tcp_sent")->sent = sent;
}

void tcp_err(struct tcp_pcb *pcb, tcp_err_fn err)
{
  fconn(pcb, "tcp_err")->err = err;
}

void tcp_poll(struct tcp_pcb *pcb, tcp_poll_fn poll, u8_t interval)
{
  (void)interval;
  fconn(pcb, "tcp_poll")->poll = poll;
}

void tcp_recved(struct tcp_pcb *pcb, u16_t len)
{
  fconn(pcb, "tcp_recved")->recved += len;
}

err_t tcp_write(struct tcp_pcb *pcb, const void *dataptr, u16_t len, u8_t apiflags)
{
  fake_tcp_t *f = fconn(pcb, "tcp_write");

  (void)apiflags;
  if (s_write_err == ERR_OK)
  {
    memcpy(&f->written[f->written_len], dataptr, len);
    f->written_len += len;
  }
  return s_write_err;
}

err_t tcp_output(struct tcp_pcb *pcb)
{
  (void)fconn(pcb, "tcp_output");
  return ERR_OK;
}

err_t tcp_close(struct tcp_pcb *pcb)
{
  fake_tcp_t *f = ft(pcb, "tcp_close");

  f->closes++;
  if (f->listening)
  {
    if (f->accept != NULL)
    {
      violation("a listening PCB closed with its accept callback set");
    }
    f->live = false;
  }
  else
  {
    if ((f->err != NULL) || (f->recv != NULL) || (f->sent != NULL) || (f->arg != NULL))
    {
      violation("tcp_close() with callbacks still set");
    }
    f->closed = true; /* LAST_ACK: lwIP keeps it for a while */
  }
  return ERR_OK;
}

void tcp_abort(struct tcp_pcb *pcb)
{
  fake_tcp_t *f = ft(pcb, "tcp_abort");

  f->aborts++;
  f->live = false;
  if (f->err != NULL)
  {
    s_in_abort = true;
    s_err_calls++;
    if (s_lwip == 0)
    {
      violation("tcp_abort() met an err callback still set (the interface's own abort)");
    }
    f->err(f->arg, ERR_ABRT);
    s_in_abort = false;
  }
}

/* ---- lwIP's side, driven by the test ----------------------------------------------------- */

static struct netif s_netif_a;
static struct netif s_netif_b;
static owlink_prov_lwip_t s_l;
static owlink_prov_net_t s_net;

static void net_event(void)
{
  if (s_in_run != 0)
  {
    violation("a network event inside an operation");
  }
}

static fake_tcp_t *listener(void)
{
  int i;

  for (i = s_tcp_n - 1; i >= 0; i--)
  {
    if (s_tcp[i].live && s_tcp[i].listening)
    {
      return &s_tcp[i];
    }
  }
  return NULL;
}

/* A client connects: a new PCB through the listener's accept callback. */
static fake_tcp_t *client(err_t *accept_r)
{
  fake_tcp_t *l = listener();
  fake_tcp_t *f = tcp_alloc_fake();
  err_t r;

  net_event();
  f->netif = l->netif;
  s_lwip++;
  r = l->accept(l->arg, &f->pcb, ERR_OK);
  s_lwip--;
  if (accept_r != NULL)
  {
    *accept_r = r;
  }
  return f;
}

/* Segments of @p data, @p seg bytes each, as one chain to the recv callback. */
static err_t deliver(fake_tcp_t *f, const char *data, size_t len, size_t seg)
{
  struct pbuf *head = NULL;
  size_t at = 0U;
  err_t r;

  net_event();
  s_lwip++;
  while (at < len)
  {
    size_t k = ((len - at) < seg) ? (len - at) : seg;
    struct pbuf *p = node((const uint8_t *)&data[at], (u16_t)k);

    if (head == NULL)
    {
      head = p;
    }
    else
    {
      pbuf_cat(head, p);
    }
    at += k;
  }
  r = f->recv(f->arg, &f->pcb, head, ERR_OK);
  s_lwip--;
  return r;
}

static err_t fin(fake_tcp_t *f)
{
  err_t r = ERR_OK;

  net_event();
  if (f->recv != NULL)
  {
    s_lwip++;
    r = f->recv(f->arg, &f->pcb, NULL, ERR_OK);
    s_lwip--;
  }
  return r;
}

static err_t ack(fake_tcp_t *f, u16_t n)
{
  err_t r = ERR_OK;

  net_event();
  if (f->sent != NULL)
  {
    s_lwip++;
    r = f->sent(f->arg, &f->pcb, n);
    s_lwip--;
  }
  return r;
}

/* lwIP frees the PCB (an RST, a reclaim, netif removal), then calls a set err callback. */
static void rst(fake_tcp_t *f)
{
  net_event();
  f->live = false;
  if (f->err != NULL)
  {
    s_err_calls++;
    s_lwip++;
    f->err(f->arg, ERR_RST);
    s_lwip--;
  }
}

static void dgram(fake_udp_t *u, const uint8_t *data, u16_t len, uint8_t last, u16_t port)
{
  ip_addr_t from;

  net_event();
  IP_ADDR4(&from, 192, 168, 4, last);
  s_lwip++;
  u->recv(u->recv_arg, &u->pcb, node(data, len), &from, port);
  s_lwip--;
}

static fake_udp_t *udp_on(u16_t port)
{
  int i;

  for (i = s_udp_n - 1; i >= 0; i--)
  {
    if (s_udp[i].live && (s_udp[i].port == port))
    {
      return &s_udp[i];
    }
  }
  return NULL;
}

static void setup(void)
{
  owlink_prov_lwip_config_t cfg;

  memset(&cfg, 0, sizeof(cfg));
  cfg.run = t_run;
  cfg.now_ms = t_now;
  cfg.http_port = 8080U;
  cfg.dns_port = 5353U;
  cfg.dhcp_port = 6767U;
  s_tcp_n = 0;
  s_udp_n = 0;
  s_write_err = ERR_OK;
  s_bind_err = ERR_OK;
  CHECK(owlink_prov_lwip_init(&s_l, &s_net, &cfg) == OWLINK_OK);
  owlink_prov_lwip_set_netif(&s_l, &s_netif_a);
}

/* Each net operation is one run. */
static int runs_of(void (*fn)(void))
{
  int before = s_runs;

  fn();
  return s_runs - before;
}

static const uint8_t s_ip[4] = {192U, 168U, 4U, 1U};

static void open_dhcp(void)
{
  CHECK(s_net.open(s_net.ctx, s_ip, true));
}

static int live_pcbs(void)
{
  int i;
  int n = 0;

  for (i = 0; i < s_tcp_n; i++)
  {
    n += (s_tcp[i].live && !s_tcp[i].closed) ? 1 : 0;
  }
  for (i = 0; i < s_udp_n; i++)
  {
    n += s_udp[i].live ? 1 : 0;
  }
  return n;
}

/* ---- The cases --------------------------------------------------------------------------- */

static void test_open_and_bind(void)
{
  fake_tcp_t *l;
  owlink_prov_lwip_config_t bad;

  memset(&bad, 0, sizeof(bad));
  CHECK(owlink_prov_lwip_init(NULL, &s_net, &bad) == OWLINK_ERR_NULL);
  CHECK(owlink_prov_lwip_init(&s_l, &s_net, &bad) == OWLINK_ERR_NULL); /* no run, no clock */
  setup();
  CHECK(s_net.http_port == 8080U);
  CHECK(runs_of(open_dhcp) == 1);
  l = listener();
  CHECK((l != NULL) && (l->netif == &s_netif_a) && (l->port == 8080U));
  CHECK((udp_on(5353U) != NULL) && (udp_on(5353U)->netif == &s_netif_a));
  CHECK((udp_on(6767U) != NULL) && (udp_on(6767U)->netif == &s_netif_a));
  s_net.close(s_net.ctx);
  CHECK(live_pcbs() == 0);
  CHECK(s_pbufs == 0);
  /* Without DHCP: no 67; without a netif or with tcp_bind() refused: false, nothing left */
  CHECK(s_net.open(s_net.ctx, s_ip, false));
  CHECK(udp_on(6767U) == NULL);
  s_net.close(s_net.ctx);
  owlink_prov_lwip_set_netif(&s_l, NULL);
  CHECK(!s_net.open(s_net.ctx, s_ip, false));
  owlink_prov_lwip_set_netif(&s_l, &s_netif_a);
  s_bind_err = ERR_USE;
  CHECK(!s_net.open(s_net.ctx, s_ip, false));
  CHECK(live_pcbs() == 0);
  s_bind_err = ERR_OK;
}

static void test_request_and_passive_close(void)
{
  static const char req[] = "GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n";
  uint8_t buf[64];
  fake_tcp_t *c;
  fake_tcp_t *d[3];
  err_t r = ERR_OK;
  int32_t n;
  int i;

  setup();
  open_dhcp();
  c = client(&r);
  CHECK(r == ERR_OK);
  CHECK(s_net.accept(s_net.ctx) == 0);
  CHECK(s_net.accept(s_net.ctx) == -1);
  CHECK(s_net.recv(s_net.ctx, 0, buf, sizeof(buf)) == 0);
  /* Two deliveries, the second a chain of segments: kept, read in pieces */
  CHECK(deliver(c, req, 10U, 10U) == ERR_OK);
  CHECK(deliver(c, &req[10], sizeof(req) - 11U, 7U) == ERR_OK);
  n = s_net.recv(s_net.ctx, 0, buf, 12U);
  CHECK((n == 12) && (memcmp(buf, req, 12U) == 0) && (c->recved == 12U));
  n = s_net.recv(s_net.ctx, 0, buf, sizeof(buf));
  CHECK((n == (int32_t)(sizeof(req) - 13U)) && (memcmp(buf, &req[12], (size_t)n) == 0));
  CHECK(c->recved == sizeof(req) - 1U);
  CHECK(s_net.recv(s_net.ctx, 0, buf, sizeof(buf)) == 0);
  /* The response, end(), the ACK, then the client's FIN: tcp_close(), no abort */
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"HTTP/1.0 200 OK\r\n\r\nhi", 21U) == 21);
  CHECK(c->written_len == 21U);
  s_net.end(s_net.ctx, 0);
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"x", 1U) == -1);
  CHECK(s_net.ended(s_net.ctx, 0) == 0);
  CHECK(ack(c, 21U) == ERR_OK);
  CHECK((c->closes == 0) && (s_net.ended(s_net.ctx, 0) == 0));
  CHECK(fin(c) == ERR_OK);
  CHECK((c->closes == 1) && (c->aborts == 0) && c->closed);
  /* The closed PCB's err callback (an RST in LAST_ACK, a reclaim, netif removal): none set */
  rst(c);
  CHECK(s_err_calls == 0);
  /* Until ended() reads 1 the slot takes no connection: two new ones get 1 and 2, the third
   * is refused */
  for (i = 0; i < 3; i++)
  {
    d[i] = client(&r);
    CHECK(r == ((i < 2) ? ERR_OK : ERR_ABRT));
  }
  CHECK((d[2]->aborts == 1) && !d[2]->live);
  CHECK(s_net.accept(s_net.ctx) == 1);
  CHECK(s_net.accept(s_net.ctx) == 2);
  CHECK(s_net.ended(s_net.ctx, 0) == 1);
  (void)client(&r);
  CHECK((r == ERR_OK) && (s_net.accept(s_net.ctx) == 0));
  s_net.close(s_net.ctx);
  CHECK((live_pcbs() == 0) && (s_pbufs == 0));
  /* The counts: 4 accepted, 1 refused, 1 closed by the client first, close() aborting 3 */
  {
    owlink_prov_lwip_stats_t st;
    int runs = s_runs;

    CHECK(owlink_prov_lwip_stats(&s_l, &st) == OWLINK_OK);
    CHECK(s_runs == runs + 1); /* read inside run() */
    CHECK((st.accepted == 4U) && (st.refused == 1U) && (st.closed == 1U) &&
          (st.aborted == 3U) && (st.reset == 0U));
    CHECK(owlink_prov_lwip_stats(NULL, &st) == OWLINK_ERR_NULL);
    CHECK(owlink_prov_lwip_stats(&s_l, NULL) == OWLINK_ERR_NULL);
  }
}

static void test_close_timeouts(void)
{
  fake_tcp_t *c;

  /* No FIN within 2 s of the last ACK: the abort */
  setup();
  open_dhcp();
  c = client(NULL);
  CHECK(s_net.accept(s_net.ctx) == 0);
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"abc", 3U) == 3);
  s_net.end(s_net.ctx, 0);
  (void)ack(c, 3U);
  s_clock += 1999U;
  CHECK(s_net.ended(s_net.ctx, 0) == 0);
  s_clock += 2U;
  CHECK(s_net.ended(s_net.ctx, 0) == 1);
  CHECK((c->aborts == 1) && (c->closes == 0) && (s_err_calls == 0));
  /* Never acknowledged: the abort at 5 s */
  c = client(NULL);
  CHECK(s_net.accept(s_net.ctx) == 0);
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"abc", 3U) == 3);
  s_net.end(s_net.ctx, 0);
  s_clock += 4999U;
  CHECK(s_net.ended(s_net.ctx, 0) == 0);
  s_clock += 1U;
  CHECK((s_net.ended(s_net.ctx, 0) == 1) && (c->aborts == 1));
  /* The FIN before end(), everything acknowledged: closed at end() */
  c = client(NULL);
  CHECK(s_net.accept(s_net.ctx) == 0);
  (void)fin(c);
  s_net.end(s_net.ctx, 0);
  CHECK((c->closes == 1) && (s_net.ended(s_net.ctx, 0) == 1));
  /* Data after end(): taken and dropped */
  c = client(NULL);
  CHECK(s_net.accept(s_net.ctx) == 0);
  s_net.end(s_net.ctx, 0);
  CHECK(deliver(c, "late", 4U, 4U) == ERR_OK);
  CHECK(c->recved == 4U);
  s_net.close(s_net.ctx);
  CHECK((live_pcbs() == 0) && (s_pbufs == 0) && (s_err_calls == 0));
}

static void test_resets(void)
{
  uint8_t buf[16];
  fake_tcp_t *c[3];
  int i;

  /* 3 reset by the client before end(): -1, then ended() 1 at once; a fourth accepted */
  setup();
  open_dhcp();
  for (i = 0; i < 3; i++)
  {
    c[i] = client(NULL);
    CHECK(s_net.accept(s_net.ctx) == i);
    (void)deliver(c[i], "GET", 3U, 3U);
    rst(c[i]);
  }
  CHECK(s_err_calls == 3);
  CHECK(s_pbufs == 0); /* each chain freed once, by the err callback's release */
  for (i = 0; i < 3; i++)
  {
    CHECK(s_net.recv(s_net.ctx, i, buf, sizeof(buf)) == -1);
    CHECK(s_net.send(s_net.ctx, i, buf, 1U) == -1);
    s_net.end(s_net.ctx, i);
    CHECK(s_net.ended(s_net.ctx, i) == 1);
  }
  (void)client(NULL);
  CHECK(s_net.accept(s_net.ctx) == 0);
  s_net.close(s_net.ctx);
  {
    owlink_prov_lwip_stats_t st;

    CHECK(owlink_prov_lwip_stats(&s_l, &st) == OWLINK_OK);
    CHECK((st.accepted == 4U) && (st.reset == 3U) && (st.aborted == 1U) && (st.closed == 0U));
  }
  /* 3 reset between lwIP's accept callback and accept(): still handed out, -1, ended 1 */
  setup();
  open_dhcp();
  for (i = 0; i < 3; i++)
  {
    c[i] = client(NULL);
    rst(c[i]);
  }
  for (i = 0; i < 3; i++)
  {
    CHECK(s_net.accept(s_net.ctx) == i);
    CHECK(s_net.recv(s_net.ctx, i, buf, sizeof(buf)) == -1);
    s_net.end(s_net.ctx, i);
    CHECK(s_net.ended(s_net.ctx, i) == 1);
  }
  for (i = 0; i < 3; i++)
  {
    (void)client(NULL);
    CHECK(s_net.accept(s_net.ctx) == i);
  }
  s_net.close(s_net.ctx);
  CHECK((live_pcbs() == 0) && (s_pbufs == 0));
}

static void test_close_reopen(void)
{
  fake_tcp_t *c[3];
  fake_tcp_t *l;
  int i;
  int before;

  /* close() with 3 open: each aborted with no err callback, the listener closed; reopened on
   * a new netif, 3 new accepted */
  setup();
  open_dhcp();
  for (i = 0; i < 3; i++)
  {
    c[i] = client(NULL);
    CHECK(s_net.accept(s_net.ctx) == i);
    (void)deliver(c[i], "GET / HTTP/1.1\r\n", 16U, 16U);
  }
  l = listener();
  before = s_err_calls;
  s_net.close(s_net.ctx);
  CHECK(s_err_calls == before);
  for (i = 0; i < 3; i++)
  {
    CHECK((c[i]->aborts == 1) && !c[i]->live);
  }
  CHECK((l->closes == 1) && !l->live && (l->accept == NULL));
  CHECK((live_pcbs() == 0) && (s_pbufs == 0));
  owlink_prov_lwip_set_netif(&s_l, &s_netif_b);
  CHECK(s_net.open(s_net.ctx, s_ip, true));
  CHECK((listener() != NULL) && (listener()->netif == &s_netif_b));
  CHECK(udp_on(6767U)->netif == &s_netif_b);
  for (i = 0; i < 3; i++)
  {
    (void)client(NULL);
    CHECK(s_net.accept(s_net.ctx) == i);
  }
  s_net.close(s_net.ctx);
  CHECK(live_pcbs() == 0);
}

static void test_big_and_send_errors(void)
{
  static char big[1460];
  uint8_t buf[256];
  fake_tcp_t *c;
  int32_t got = 0;
  int32_t n;

  setup();
  open_dhcp();
  c = client(NULL);
  CHECK(s_net.accept(s_net.ctx) == 0);
  memset(big, 'x', sizeof(big));
  CHECK(deliver(c, big, sizeof(big), sizeof(big)) == ERR_OK);
  CHECK(deliver(c, big, 300U, 50U) == ERR_OK);
  do
  {
    n = s_net.recv(s_net.ctx, 0, buf, sizeof(buf));
    got += (n > 0) ? n : 0;
    CHECK(c->recved == (uint32_t)got);
  } while (n > 0);
  CHECK((got == 1760) && (s_pbufs == 0));
  /* Room: what tcp_sndbuf() allows; ERR_MEM: 0; another error: -1 */
  c->pcb.snd_buf = 5U;
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"0123456789", 10U) == 5);
  c->pcb.snd_buf = 0U;
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"0", 1U) == 0);
  c->pcb.snd_buf = 100U;
  s_write_err = ERR_MEM;
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"0", 1U) == 0);
  s_write_err = ERR_CONN;
  CHECK(s_net.send(s_net.ctx, 0, (const uint8_t *)"0", 1U) == -1);
  s_write_err = ERR_OK;
  CHECK(s_net.recv(s_net.ctx, 7, buf, 1U) == -1);
  CHECK(s_net.ended(s_net.ctx, -1) == 1);
  s_net.close(s_net.ctx);
}

static void test_udp(void)
{
  uint8_t q[5][8];
  uint8_t buf[16];
  uint8_t from[4];
  uint16_t port = 0U;
  fake_udp_t *dns;
  fake_udp_t *dhcp;
  static const uint8_t bcast[4] = {255U, 255U, 255U, 255U};
  static const uint8_t to[4] = {192U, 168U, 4U, 16U};
  int i;

  setup();
  open_dhcp();
  dns = udp_on(5353U);
  dhcp = udp_on(6767U);
  /* 5 queries between two reads: 4 kept and read in order, the fifth dropped */
  for (i = 0; i < 5; i++)
  {
    memset(q[i], 'a' + i, sizeof(q[i]));
    dgram(dns, q[i], 8U, (uint8_t)(16 + i), (u16_t)(5000 + i));
  }
  CHECK((s_l.dropped == 1U) && (s_pbufs == 4));
  for (i = 0; i < 4; i++)
  {
    CHECK(s_net.udp_recv(s_net.ctx, 53U, buf, sizeof(buf), from, &port) == 8);
    CHECK((buf[0] == (uint8_t)('a' + i)) && (from[3] == (uint8_t)(16 + i)));
    CHECK((from[0] == 192U) && (port == (uint16_t)(5000 + i)));
  }
  CHECK(s_net.udp_recv(s_net.ctx, 53U, buf, sizeof(buf), from, &port) == 0);
  /* Too big for the buffer: -1, dropped, the next read */
  dgram(dns, q[0], 8U, 20U, 1U);
  dgram(dns, q[1], 4U, 21U, 2U);
  CHECK(s_net.udp_recv(s_net.ctx, 53U, buf, 6U, from, &port) == -1);
  CHECK(s_net.udp_recv(s_net.ctx, 53U, buf, 6U, from, &port) == 4);
  /* DHCP's own PCB; replies through udp_sendto_if() on the netif, DNS by udp_sendto() */
  dgram(dhcp, q[2], 8U, 0U, 68U);
  CHECK(s_net.udp_recv(s_net.ctx, 53U, buf, sizeof(buf), from, &port) == 0);
  CHECK(s_net.udp_recv(s_net.ctx, 67U, buf, sizeof(buf), from, &port) == 8);
  CHECK(s_net.udp_send(s_net.ctx, 67U, bcast, 68U, q[3], 8U));
  CHECK(dhcp->sent_if && (dhcp->sent_netif == &s_netif_a) && (dhcp->sent_to[0] == 255U));
  CHECK((dhcp->sent_port == 68U) && (dhcp->sent_len == 8U));
  CHECK(s_net.udp_send(s_net.ctx, 53U, to, 5353U, q[4], 8U));
  CHECK(!dns->sent_if && (dns->sent_to[3] == 16U) && (dns->sent_port == 5353U));
  /* Queued datagrams freed at close() */
  dgram(dns, q[0], 8U, 22U, 3U);
  dgram(dhcp, q[1], 8U, 0U, 68U);
  s_net.close(s_net.ctx);
  CHECK((s_pbufs == 0) && (live_pcbs() == 0));
  CHECK(!s_net.udp_send(s_net.ctx, 53U, to, 1U, q[0], 8U));
}

int main(void)
{
  printf("OpenWiFiLink provisioning: the lwIP interface (L02)\n");
  test_open_and_bind();
  test_request_and_passive_close();
  test_close_timeouts();
  test_resets();
  test_close_reopen();
  test_big_and_send_errors();
  test_udp();
  CHECK(s_in_run == 0);
  printf("L02 ran: %d checks, %d failures, %d violations\n", s_checks, s_failures, s_violations);
  return ((s_failures == 0) && (s_violations == 0)) ? 0 : 1;
}
