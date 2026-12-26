/**
 * @file test_owlink_lwip.c
 * @brief Host test of the cyw43 ports' lwIP probe modules (SCENARIOS.md: L01). C only.
 *
 * Built against lwIP's own headers (tests/lwip_host: the platform header and the options), no
 * lwIP source: this file fakes the calls, runs the callbacks as lwIP does (tcp_abort() calls
 * the err callback at once), and counts a violation for an lwIP call or an err callback under
 * the module's lock, a poller tcp_* call after tcp_connect() returned ERR_OK, a failed
 * connect's PCB not aborted once by its caller, or a callback's return that disagrees.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "probes/lwip/owlink_lwip_dns.h"
#include "probes/lwip/owlink_lwip_http.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "owlink_map.h"

#if !OWLINK_LWIP_DNS_ON || !OWLINK_LWIP_HTTP_ON
#error "build with OWLINK_LWIP_DNS=1 and OWLINK_LWIP_HTTP=1"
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

/* ---- The module's lock hooks ------------------------------------------------------------ */

static bool s_locked = false;
static int s_notifies = 0;

static void t_lock(void *arg)
{
  (void)arg;
  if (s_locked)
  {
    violation("the module's lock nested");
  }
  s_locked = true;
}

static void t_unlock(void *arg)
{
  (void)arg;
  s_locked = false;
}

static void t_notify(void *arg)
{
  (void)arg;
  s_notifies++;
}

/* ---- The fake lwIP ---------------------------------------------------------------------- */

#define MAX_PCB 64

typedef struct
{
  struct udp_pcb pcb; /* first: the module gets its address */
  bool live;
  udp_recv_fn recv;
  void *recv_arg;
  uint8_t addr[4];
  uint16_t port;
  uint8_t sent[OWLINK_DNS_QUERY_MAX];
  uint16_t sent_len;
} fake_udp_t;

typedef struct
{
  struct tcp_pcb pcb; /* first */
  bool live;
  void *arg;
  tcp_err_fn err;
  tcp_recv_fn recv;
  tcp_sent_fn sent;
  tcp_poll_fn poll;
  tcp_connected_fn connected;
  bool connect_ok;
  bool connect_failed;
  int fail_ctx; /* the lwIP context depth of the failed tcp_connect() */
  int aborts;
  uint8_t addr[4];
  uint16_t port;
  char written[OWLINK_HTTP_REQUEST_MAX + 1U];
  uint16_t written_len;
} fake_tcp_t;

static fake_udp_t s_udp[MAX_PCB];
static fake_tcp_t s_tcp[MAX_PCB];
static int s_udp_n = 0; /* never reused within a case: a freed PCB stays freed */
static int s_tcp_n = 0;
static int s_lwip = 0;  /* above 0 while a callback runs (lwIP's context) */
static int s_pbufs = 0; /* alive */
static int s_udp_removes = 0;
static int s_tcp_connects = 0;
/* Failures on command. */
static bool s_fail_udp_new = false;
static bool s_fail_tcp_new = false;
static bool s_fail_pbuf = false;
static err_t s_udp_send_err = ERR_OK;
static err_t s_connect_err = ERR_OK;
static err_t s_write_err = ERR_OK;
static err_t s_output_err = ERR_OK;
static bool s_connect_inline = false; /* the connected callback before tcp_connect() returns */

static void unlocked(const char *call)
{
  if (s_locked)
  {
    printf("  (%s)\n", call);
    violation("an lwIP call under the module's lock");
  }
}

static fake_udp_t *fu(struct udp_pcb *pcb)
{
  return (fake_udp_t *)(void *)pcb;
}

static fake_tcp_t *ft(struct tcp_pcb *pcb)
{
  return (fake_tcp_t *)(void *)pcb;
}

/* A tcp_* call on @p pcb: alive, unlocked, and never the poller's once connected. */
static fake_tcp_t *tcp_use(struct tcp_pcb *pcb, const char *call)
{
  fake_tcp_t *f = ft(pcb);

  unlocked(call);
  if (!f->live)
  {
    printf("  (%s)\n", call);
    violation("a tcp_* call on a freed PCB");
  }
  if ((s_lwip == 0) && f->connect_ok)
  {
    printf("  (%s)\n", call);
    violation("the poller's tcp_* call after tcp_connect() returned ERR_OK");
  }
  return f;
}

struct pbuf *pbuf_alloc(pbuf_layer layer, u16_t length, pbuf_type type)
{
  struct pbuf *p = NULL;

  (void)layer;
  (void)type;
  unlocked("pbuf_alloc");
  if (!s_fail_pbuf)
  {
    p = (struct pbuf *)calloc(1U, sizeof(struct pbuf) + length);
    if (p != NULL)
    {
      p->payload = (void *)(p + 1);
      p->len = length;
      p->tot_len = length;
      s_pbufs++;
    }
  }
  return p;
}

u8_t pbuf_free(struct pbuf *p)
{
  unlocked("pbuf_free");
  free(p);
  s_pbufs--;
  return 1U;
}

err_t pbuf_take(struct pbuf *buf, const void *dataptr, u16_t len)
{
  unlocked("pbuf_take");
  memcpy(buf->payload, dataptr, len);
  return ERR_OK;
}

u16_t pbuf_copy_partial(const struct pbuf *p, void *dataptr, u16_t len, u16_t offset)
{
  u16_t n = 0U;

  unlocked("pbuf_copy_partial");
  if (offset < p->tot_len)
  {
    n = (u16_t)(((u16_t)(p->tot_len - offset) < len) ? (p->tot_len - offset) : len);
    memcpy(dataptr, (const uint8_t *)p->payload + offset, n);
  }
  return n;
}

struct udp_pcb *udp_new(void)
{
  fake_udp_t *f = NULL;

  unlocked("udp_new");
  if (!s_fail_udp_new && (s_udp_n < MAX_PCB))
  {
    f = &s_udp[s_udp_n++];
    memset(f, 0, sizeof(*f));
    f->live = true;
  }
  return (f != NULL) ? &f->pcb : NULL;
}

void udp_remove(struct udp_pcb *pcb)
{
  unlocked("udp_remove");
  if (!fu(pcb)->live)
  {
    violation("udp_remove() of a freed PCB");
  }
  fu(pcb)->live = false;
  s_udp_removes++;
}

err_t udp_connect(struct udp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port)
{
  fake_udp_t *f = fu(pcb);
  u32_t a = ip4_addr_get_u32(ip_2_ip4(ipaddr));

  unlocked("udp_connect");
  memcpy(f->addr, &a, 4U);
  f->port = port;
  return ERR_OK;
}

err_t udp_send(struct udp_pcb *pcb, struct pbuf *p)
{
  fake_udp_t *f = fu(pcb);

  unlocked("udp_send");
  f->sent_len = pbuf_copy_partial(p, f->sent, (u16_t)sizeof(f->sent), 0U);
  return s_udp_send_err;
}

void udp_recv(struct udp_pcb *pcb, udp_recv_fn recv, void *recv_arg)
{
  unlocked("udp_recv");
  fu(pcb)->recv = recv;
  fu(pcb)->recv_arg = recv_arg;
}

struct tcp_pcb *tcp_new(void)
{
  fake_tcp_t *f = NULL;

  unlocked("tcp_new");
  if (!s_fail_tcp_new && (s_tcp_n < MAX_PCB))
  {
    f = &s_tcp[s_tcp_n++];
    memset(f, 0, sizeof(*f));
    f->live = true;
  }
  return (f != NULL) ? &f->pcb : NULL;
}

void tcp_arg(struct tcp_pcb *pcb, void *arg)
{
  tcp_use(pcb, "tcp_arg")->arg = arg;
}

void tcp_err(struct tcp_pcb *pcb, tcp_err_fn err)
{
  tcp_use(pcb, "tcp_err")->err = err;
}

void tcp_recv(struct tcp_pcb *pcb, tcp_recv_fn recv)
{
  tcp_use(pcb, "tcp_recv")->recv = recv;
}

void tcp_sent(struct tcp_pcb *pcb, tcp_sent_fn sent)
{
  tcp_use(pcb, "tcp_sent")->sent = sent;
}

void tcp_poll(struct tcp_pcb *pcb, tcp_poll_fn poll, u8_t interval)
{
  (void)interval;
  tcp_use(pcb, "tcp_poll")->poll = poll;
}

void tcp_recved(struct tcp_pcb *pcb, u16_t len)
{
  (void)len;
  (void)tcp_use(pcb, "tcp_recved");
}

static err_t run_connected(fake_tcp_t *f);

err_t tcp_connect(struct tcp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port,
                  tcp_connected_fn connected)
{
  fake_tcp_t *f = tcp_use(pcb, "tcp_connect");
  u32_t a = ip4_addr_get_u32(ip_2_ip4(ipaddr));

  s_tcp_connects++;
  memcpy(f->addr, &a, 4U);
  f->port = port;
  f->connected = connected;
  if (s_connect_err != ERR_OK)
  {
    f->connect_failed = true;
    f->fail_ctx = s_lwip;
    return s_connect_err;
  }
  f->connect_ok = true;
  if (s_connect_inline)
  {
    (void)run_connected(f); /* arduino-pico: lwIP's task runs it before this returns */
  }
  return ERR_OK;
}

err_t tcp_write(struct tcp_pcb *pcb, const void *dataptr, u16_t len, u8_t apiflags)
{
  fake_tcp_t *f = tcp_use(pcb, "tcp_write");

  (void)apiflags;
  if (s_write_err == ERR_OK)
  {
    memcpy(&f->written[f->written_len], dataptr, len);
    f->written_len = (uint16_t)(f->written_len + len);
    f->written[f->written_len] = '\0';
  }
  return s_write_err;
}

err_t tcp_output(struct tcp_pcb *pcb)
{
  (void)tcp_use(pcb, "tcp_output");
  return s_output_err;
}

void tcp_abort(struct tcp_pcb *pcb)
{
  fake_tcp_t *f = ft(pcb);

  unlocked("tcp_abort");
  if (!f->live)
  {
    violation("tcp_abort() of a freed PCB");
    return;
  }
  if ((s_lwip == 0) && f->connect_ok)
  {
    violation("the poller's tcp_abort() after tcp_connect() returned ERR_OK");
  }
  if (f->connect_failed && (f->fail_ctx != s_lwip))
  {
    violation("a failed connect's PCB aborted by another than its caller");
  }
  f->aborts++;
  f->live = false; /* lwIP frees it, then calls the err callback */
  if (f->err != NULL)
  {
    if (s_locked)
    {
      violation("the err callback with the module's lock held");
    }
    f->err(f->arg, ERR_ABRT);
  }
}

/* ---- Driving lwIP's side ---------------------------------------------------------------- */

/* A callback's return agrees with its PCB: ERR_ABRT only once aborted, else still alive. */
static err_t ret_check(fake_tcp_t *f, err_t r)
{
  if ((r == ERR_ABRT) != !f->live)
  {
    violation("a callback's return disagrees with its PCB");
  }
  return r;
}

static err_t run_connected(fake_tcp_t *f)
{
  err_t r;

  s_lwip++;
  r = f->connected(f->arg, &f->pcb, ERR_OK);
  s_lwip--;
  return ret_check(f, r);
}

static err_t run_recv(fake_tcp_t *f, const char *data)
{
  struct pbuf *p = NULL;
  err_t r;

  if (data != NULL)
  {
    p = pbuf_alloc(PBUF_RAW, (u16_t)strlen(data), PBUF_RAM);
    memcpy(p->payload, data, strlen(data));
  }
  s_lwip++;
  r = f->recv(f->arg, &f->pcb, p, ERR_OK);
  s_lwip--;
  return ret_check(f, r);
}

static err_t run_poll(fake_tcp_t *f)
{
  err_t r;

  s_lwip++;
  r = f->poll(f->arg, &f->pcb);
  s_lwip--;
  return ret_check(f, r);
}

static err_t run_sent(fake_tcp_t *f)
{
  err_t r;

  s_lwip++;
  r = f->sent(f->arg, &f->pcb, 1U);
  s_lwip--;
  return ret_check(f, r);
}

/* lwIP ends the PCB itself (an RST: ERR_RST; retransmissions given up: ERR_ABRT). */
static void run_end(fake_tcp_t *f, err_t err)
{
  f->live = false;
  s_lwip++;
  f->err(f->arg, err);
  s_lwip--;
}

/* The DNS reply to @p u's query: its id (+ @p id_delta), @p rcode, an A record of @p addr
 * when @p with_a, @p cut bytes dropped from the end; delivered as lwIP does (a pbuf the
 * callback frees). */
static void run_dns(fake_udp_t *u, uint8_t rcode, bool with_a, const uint8_t addr[4],
                    int id_delta, size_t cut)
{
  static const uint8_t rr[12] = {0xC0U, 0x0CU, 0x00U, 0x01U, 0x00U, 0x01U,
                                 0x00U, 0x00U, 0x00U, 0x3CU, 0x00U, 0x04U};
  uint8_t r[OWLINK_DNS_QUERY_MAX + 16U];
  size_t n = u->sent_len;
  uint16_t id = (uint16_t)((((uint32_t)u->sent[0] << 8U) | u->sent[1]) + (uint32_t)id_delta);
  struct pbuf *p;
  ip_addr_t from;

  memcpy(r, u->sent, n);
  r[0] = (uint8_t)(id >> 8U);
  r[1] = (uint8_t)(id & 0xFFU);
  r[2] = 0x81U;
  r[3] = (uint8_t)(0x80U | rcode);
  r[7] = with_a ? 1U : 0U;
  if (with_a)
  {
    memcpy(&r[n], rr, sizeof(rr));
    n += sizeof(rr);
    memcpy(&r[n], addr, 4U);
    n += 4U;
  }
  n -= cut;
  p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
  memcpy(p->payload, r, n);
  IP_ADDR4(&from, u->addr[0], u->addr[1], u->addr[2], u->addr[3]);
  s_lwip++;
  u->recv(u->recv_arg, &u->pcb, p, &from, 53U);
  s_lwip--;
}

static int live_tcp(void)
{
  int i;
  int n = 0;

  for (i = 0; i < s_tcp_n; i++)
  {
    n += s_tcp[i].live ? 1 : 0;
  }
  return n;
}

static int live_udp(void)
{
  int i;
  int n = 0;

  for (i = 0; i < s_udp_n; i++)
  {
    n += s_udp[i].live ? 1 : 0;
  }
  return n;
}

/* The end of a case: nothing left alive, every failed connect's PCB aborted exactly once,
 * no pbuf leaked; the fake reset for the next. */
static void case_end(void)
{
  int i;

  CHECK(live_tcp() == 0);
  CHECK(live_udp() == 0);
  CHECK(s_pbufs == 0);
  for (i = 0; i < s_tcp_n; i++)
  {
    if (s_tcp[i].connect_failed && (s_tcp[i].aborts != 1))
    {
      violation("a failed connect's PCB not aborted exactly once");
    }
  }
  s_udp_n = 0;
  s_tcp_n = 0;
  s_udp_removes = 0;
  s_tcp_connects = 0;
  s_notifies = 0;
  s_fail_udp_new = false;
  s_fail_tcp_new = false;
  s_fail_pbuf = false;
  s_udp_send_err = ERR_OK;
  s_connect_err = ERR_OK;
  s_write_err = ERR_OK;
  s_output_err = ERR_OK;
  s_connect_inline = false;
}

/* ---- The DNS module --------------------------------------------------------------------- */

static const uint8_t s_server[4] = {9U, 9U, 9U, 9U};
static const uint8_t s_addr[4] = {10U, 0U, 0U, 7U};

static void dns_one(uint8_t rcode, bool with_a, size_t cut, owlink_probe_read_t want,
                    int32_t want_code)
{
  int32_t code = 99;

  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  CHECK(live_udp() == 1);
  CHECK(s_udp[0].port == 53U);
  CHECK(memcmp(s_udp[0].addr, s_server, 4U) == 0);
  CHECK(s_udp[0].sent_len == 29U);
  run_dns(&s_udp[0], rcode, with_a, s_addr, 0, cut);
  CHECK(s_notifies == 1);
  CHECK(live_udp() == 1); /* freed by the poller, at the read */
  CHECK(owlink_lwip_dns_read(&code, 1010U) == want);
  CHECK(code == want_code);
  CHECK(live_udp() == 0);
  case_end();
}

static void test_L01_dns(void)
{
  int32_t code = 99;

  printf("L01 the lwIP DNS module\n");
  owlink_lwip_dns_setup(t_lock, t_unlock, t_notify, NULL);
  dns_one(0U, true, 0U, OWLINK_PROBE_OK, 0);
  dns_one(3U, false, 0U, OWLINK_PROBE_OK, 3);
  dns_one(0U, false, 0U, OWLINK_PROBE_FAILED, -2);
  dns_one(0U, true, 2U, OWLINK_PROBE_FAILED, -3);

  /* A foreign id first: ignored; then the answer. */
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  run_dns(&s_udp[0], 0U, true, s_addr, 1, 0U);
  CHECK(owlink_lwip_dns_read(&code, 1010U) == OWLINK_PROBE_RUNNING);
  run_dns(&s_udp[0], 0U, true, s_addr, 0, 0U);
  CHECK(owlink_lwip_dns_read(&code, 1020U) == OWLINK_PROBE_OK);
  case_end();

  /* The deadline: -1 at the read, the PCB freed; also from check() alone. */
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  CHECK(owlink_lwip_dns_read(&code, 1299U) == OWLINK_PROBE_RUNNING);
  CHECK(live_udp() == 1);
  CHECK(owlink_lwip_dns_read(&code, 1300U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  owlink_lwip_dns_check(1299U);
  CHECK(live_udp() == 1);
  owlink_lwip_dns_check(1300U);
  CHECK(live_udp() == 0);
  case_end();

  /* Abandon frees it, a read then RUNNING; the next start frees the last, and the old id's
   * answer to the new PCB is ignored. */
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  owlink_lwip_dns_abandon();
  CHECK(live_udp() == 0);
  CHECK(owlink_lwip_dns_read(&code, 1001U) == OWLINK_PROBE_RUNNING);
  case_end();
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 2000U));
  CHECK(live_udp() == 1);
  CHECK(!s_udp[0].live);
  memcpy(s_udp[1].sent, s_udp[0].sent, 2U); /* the old query's id */
  run_dns(&s_udp[1], 0U, true, s_addr, 0, 0U);
  CHECK(owlink_lwip_dns_read(&code, 2010U) == OWLINK_PROBE_RUNNING);
  owlink_lwip_dns_abandon();
  case_end();

  /* No PCB, no buffer: skipped, nothing kept. A send error: FAILED -1. */
  s_fail_udp_new = true;
  CHECK(!owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  case_end();
  s_fail_pbuf = true;
  CHECK(!owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  CHECK(live_udp() == 0);
  case_end();
  s_udp_send_err = ERR_RTE;
  CHECK(owlink_lwip_dns_start(s_server, "example.com", 300U, 1000U));
  CHECK(owlink_lwip_dns_read(&code, 1001U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();
}

/* ---- The HTTP module -------------------------------------------------------------------- */

/* A probe of a name started and its DNS answer given: the TCP PCB's connect requested. */
static fake_tcp_t *http_resolved(uint32_t now)
{
  int u = s_udp_n;
  int t = s_tcp_n;

  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/generate_204", 80U, 3000U, now));
  CHECK(s_udp_n == u + 1);
  CHECK(s_tcp_n == t + 1);
  run_dns(&s_udp[u], 0U, true, s_addr, 0, 0U);
  CHECK(s_tcp[t].connect_ok);
  CHECK(memcmp(s_tcp[t].addr, s_addr, 4U) == 0);
  CHECK(s_tcp[t].port == 80U);
  return &s_tcp[t];
}

static void test_L01_http(void)
{
  char want[OWLINK_HTTP_REQUEST_MAX + 1U];
  fake_tcp_t *f;
  int32_t code = 99;
  size_t n;

  printf("L01 the lwIP HTTP module\n");
  owlink_lwip_http_setup(t_lock, t_unlock, t_notify, NULL);

  /* A pass: the name resolved, the connect requested from the answer's callback, the request
   * written when connected, the status line in a receive callback: recorded, the PCB aborted,
   * ERR_ABRT returned, the slot released by the err callback; the UDP PCB freed at the read. */
  f = http_resolved(1000U);
  CHECK(run_connected(f) == ERR_OK);
  n = owlink_http_request_build(want, sizeof(want), "probe.test", 80U, "/generate_204");
  want[n] = '\0';
  CHECK(strcmp(f->written, want) == 0);
  CHECK(run_sent(f) == ERR_OK);
  CHECK(run_recv(f, "HTTP/1.1 204 No Content\r\n") == ERR_ABRT);
  CHECK(f->aborts == 1);
  CHECK(live_udp() == 1);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_OK);
  CHECK(code == 204);
  case_end();

  /* A refused connection (an RST): -1 at once, the slot released. */
  f = http_resolved(1000U);
  run_end(f, ERR_RST);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();

  /* tcp_write() and tcp_output() failing in the connected callback: -1, aborted. */
  f = http_resolved(1000U);
  s_write_err = ERR_MEM;
  CHECK(run_connected(f) == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();
  f = http_resolved(1000U);
  s_output_err = ERR_RTE;
  CHECK(run_connected(f) == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();

  /* tcp_connect() failing in the answer's callback: -1, aborted there once. */
  s_connect_err = ERR_RTE;
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  run_dns(&s_udp[0], 0U, true, s_addr, 0, 0U);
  CHECK(s_tcp[0].connect_failed && (s_tcp[0].aborts == 1));
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();

  /* The name not resolved (NXDOMAIN): -2; the never-connected PCB aborted by the poller. */
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  run_dns(&s_udp[0], 3U, false, s_addr, 0, 0U);
  CHECK(s_tcp_connects == 0);
  CHECK(s_tcp[0].live);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -2);
  CHECK(s_tcp[0].aborts == 1);
  case_end();

  /* A strict IPv4 host: no UDP PCB, the connect from the start; the status line in pieces. */
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.5", "/", 8080U, 3000U, 1000U));
  CHECK(s_udp_n == 0);
  CHECK(s_tcp[0].connect_ok && (s_tcp[0].port == 8080U));
  CHECK(run_connected(&s_tcp[0]) == ERR_OK);
  CHECK(strstr(s_tcp[0].written, "Host: 10.0.0.5:8080\r\n") != NULL);
  CHECK(run_recv(&s_tcp[0], "HTTP/1.") == ERR_OK);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_RUNNING);
  CHECK(run_recv(&s_tcp[0], "1 302 Found\r\n") == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 1020U) == OWLINK_PROBE_OK);
  CHECK(code == 302);
  case_end();

  /* A strict IPv4 start whose tcp_connect() fails: true, -1 at the next read, aborted by the
   * start once; its connected callback run before the start returns: the request written,
   * one result. */
  s_connect_err = ERR_RTE;
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.5", "/", 80U, 3000U, 1000U));
  CHECK(s_tcp[0].aborts == 1);
  CHECK(owlink_lwip_http_read(&code, 1001U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();
  s_connect_inline = true;
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.5", "/", 80U, 3000U, 1000U));
  CHECK(s_tcp[0].written_len > 0U);
  CHECK(run_recv(&s_tcp[0], "HTTP/1.1 204 \r\n") == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 1001U) == OWLINK_PROBE_OK);
  CHECK(s_notifies == 1);
  case_end();

  /* The peer's close before the status line: -1 with no byte, -3 after some. */
  f = http_resolved(1000U);
  CHECK(run_connected(f) == ERR_OK);
  CHECK(run_recv(f, NULL) == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();
  f = http_resolved(1000U);
  CHECK(run_connected(f) == ERR_OK);
  CHECK(run_recv(f, "HTT") == ERR_OK);
  CHECK(run_recv(f, NULL) == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 1010U) == OWLINK_PROBE_FAILED);
  CHECK(code == -3);
  case_end();

  /* An abandon before the DNS answer: the poller aborts the never-connected PCB (its err
   * callback inside, the lock free) and frees the UDP PCB; the answer's callback, running
   * late (arduino-pico: in lwIP's task meanwhile), leaves the PCB alone. */
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  owlink_lwip_http_abandon();
  CHECK(s_tcp[0].aborts == 1);
  CHECK(live_udp() == 0);
  run_dns(&s_udp[0], 0U, true, s_addr, 0, 0U); /* the late callback */
  CHECK(s_tcp_connects == 0);
  CHECK(owlink_lwip_http_read(&code, 1001U) == OWLINK_PROBE_RUNNING);
  case_end();

  /* The connect requested before the abandon: the poller only marks it; the next callback
   * (the poll one, then a connected one) aborts it. */
  f = http_resolved(1000U);
  owlink_lwip_http_abandon();
  CHECK(f->live);
  CHECK(run_poll(f) == ERR_ABRT);
  case_end();
  f = http_resolved(1000U);
  owlink_lwip_http_abandon();
  CHECK(run_connected(f) == ERR_ABRT);
  case_end();

  /* The UDP PCB freed at the deadline (-2 while resolving; the TCP PCB aborted by the poller)
   * and by the next start; the old id's answer to the new PCB is ignored. */
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  CHECK(owlink_lwip_http_read(&code, 3999U) == OWLINK_PROBE_RUNNING);
  CHECK(owlink_lwip_http_read(&code, 4000U) == OWLINK_PROBE_FAILED);
  CHECK(code == -2);
  case_end();
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 2000U));
  CHECK(!s_udp[0].live && s_udp[1].live);
  CHECK(s_tcp[0].aborts == 1);
  memcpy(s_udp[1].sent, s_udp[0].sent, 2U);
  run_dns(&s_udp[1], 0U, true, s_addr, 0, 0U);
  CHECK(s_tcp_connects == 0);
  owlink_lwip_http_abandon();
  case_end();

  /* Both slots taken (two connects requested, abandoned, not yet aborted): the start is a
   * skip; once their poll callbacks aborted them, a start goes. */
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.5", "/", 80U, 3000U, 1000U));
  owlink_lwip_http_abandon();
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.6", "/", 80U, 3000U, 1100U));
  owlink_lwip_http_abandon();
  CHECK(!owlink_lwip_http_start(s_server, "10.0.0.7", "/", 80U, 3000U, 1200U));
  CHECK(s_tcp_n == 2);
  CHECK(run_poll(&s_tcp[0]) == ERR_ABRT);
  CHECK(run_poll(&s_tcp[1]) == ERR_ABRT);
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.7", "/", 80U, 3000U, 1300U));
  owlink_lwip_http_abandon();
  CHECK(run_poll(&s_tcp[2]) == ERR_ABRT);
  case_end();

  /* The deadline from check() alone (link_status()): -1, the PCB marked, aborted by its poll
   * callback; lwIP's own abort after that result records nothing more. */
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.5", "/", 80U, 3000U, 1000U));
  owlink_lwip_http_check(3999U);
  CHECK(s_notifies == 0);
  owlink_lwip_http_check(4000U);
  CHECK(s_notifies == 1);
  CHECK(run_poll(&s_tcp[0]) == ERR_ABRT);
  CHECK(owlink_lwip_http_read(&code, 4001U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();
  CHECK(owlink_lwip_http_start(s_server, "10.0.0.5", "/", 80U, 3000U, 1000U));
  owlink_lwip_http_check(4000U);
  run_end(&s_tcp[0], ERR_ABRT);
  CHECK(s_notifies == 1);
  CHECK(owlink_lwip_http_read(&code, 4001U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  case_end();

  /* No PCB or buffer: skipped, nothing kept. */
  s_fail_tcp_new = true;
  CHECK(!owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  case_end();
  s_fail_udp_new = true;
  CHECK(!owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  case_end();
  s_fail_pbuf = true;
  CHECK(!owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  case_end();
  /* The query not sent: -2, both PCBs freed at the read. */
  s_udp_send_err = ERR_RTE;
  CHECK(owlink_lwip_http_start(s_server, "probe.test", "/", 80U, 3000U, 1000U));
  CHECK(owlink_lwip_http_read(&code, 1001U) == OWLINK_PROBE_FAILED);
  CHECK(code == -2);
  case_end();
}

int main(void)
{
  printf("OpenWiFiLink lwIP probe tests\n");
  test_L01_dns();
  test_L01_http();
  printf("L01 ran: %d checks, %d failures, %d violations\n", s_checks, s_failures,
         s_violations);
  return ((s_failures == 0) && (s_violations == 0)) ? 0 : 1;
}
