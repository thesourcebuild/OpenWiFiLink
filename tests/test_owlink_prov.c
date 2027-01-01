/*
 * test_owlink_prov.c: provisioning (V01 to V11) with the real manager on a fake port, a fake
 * access point and network interface, a fake serial port and a RAM store.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "owlink.h"
#include "extensions/provisioning/owlink_dhcpd.h"
#include "extensions/provisioning/owlink_improv.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/owlink_web.h"
#include "extensions/provisioning/serial/owlink_ring.h"
#include "extensions/storage/owlink_store.h"

/*=======================================================================================
 * Harness
 *=======================================================================================*/

static int s_tests_run = 0;
static int s_tests_fail = 0;
static int s_asserts = 0;
static const char *s_cur_test = NULL;

#define ASSERT(cond)                                                                       \
  do                                                                                       \
  {                                                                                        \
    s_asserts++;                                                                           \
    if (!(cond))                                                                           \
    {                                                                                      \
      fprintf(stderr, "  FAIL [%s] line %d: %s\n", s_cur_test, (int)__LINE__, #cond);     \
      s_tests_fail++;                                                                      \
    }                                                                                      \
  } while (0)

#define ASSERT_TRUE(cond) ASSERT(cond)
#define ASSERT_FALSE(cond) ASSERT(!(cond))

#define ASSERT_EQ(a, b)                                                                    \
  do                                                                                       \
  {                                                                                        \
    long long got_ = (long long)(a); /* each side evaluated once */                        \
    long long want_ = (long long)(b);                                                      \
    s_asserts++;                                                                           \
    if (got_ != want_)                                                                     \
    {                                                                                      \
      fprintf(stderr, "  FAIL [%s] line %d: %s: expected %lld, got %lld\n", s_cur_test,    \
              (int)__LINE__, #a, want_, got_);                                             \
      s_tests_fail++;                                                                      \
    }                                                                                      \
  } while (0)

#define ASSERT_STR(a, b) ASSERT(strcmp((a), (b)) == 0)

#define RUN(test)                                                                          \
  do                                                                                       \
  {                                                                                        \
    int before = s_tests_fail;                                                             \
    s_cur_test = #test;                                                                    \
    s_tests_run++;                                                                         \
    test();                                                                                \
    printf("  %s: %s\n", (s_tests_fail == before) ? "PASS" : "FAIL", #test);               \
  } while (0)

/*=======================================================================================
 * The manager's fake port: a join to a "good" SSID comes UP, to a "bad" one FAILS
 *=======================================================================================*/

#define MAX_BAD 4

static owlink_t s_mgr;
static uint32_t s_clock;
static uint32_t s_rand;
static char s_joined[OWLINK_SSID_MAX_LEN + 1U]; /* the latest join's SSID; "" after leave() */
static char s_join_pass[OWLINK_PASSWORD_MAX_LEN + 1U];
static bool s_join_open;
static int s_joins;
static int s_leaves;
static int s_restarts;
static const char *s_bad[MAX_BAD];      /* a join to one of these fails with s_bad_why */
static owlink_reason_t s_bad_why;
static const char *s_slow[MAX_BAD];     /* a join to one of these stays JOINING */
static const char *s_bad_pass;          /* a join with this password fails too */
static bool s_no_open;
static bool s_drop;                     /* the link reads DOWN (a connection dropped) */
static int s_fail_next;                 /* the next joins that fail with s_bad_why */
static bool s_join_failing;             /* the latest join is one of them */

/* The fake scan. */
#define MAX_SCAN 32
static owlink_scan_entry_t s_scan[MAX_SCAN];
static int s_scan_n;
static bool s_scan_ok;
static owlink_scan_poll_t s_scan_result;
static int s_scan_starts;
static bool s_has_scan;

/* The fake lock: refuse takes made inside owlink_prov_poll() by their number (from 1), and
 * those of the manager's own poll by theirs; a give inside the handler's poll may fail. */
static uint32_t s_refuse_mask;
static int s_take_no;
static uint32_t s_mgr_refuse_mask;
static int s_mgr_take_no;
static bool s_unlock_fail;
static bool s_in_prov;
static bool s_locked;

static bool in_list(const char *const *list, const char *ssid)
{
  bool found = false;
  int i;

  for (i = 0; i < MAX_BAD; i++)
  {
    found = found || ((list[i] != NULL) && (strcmp(list[i], ssid) == 0));
  }
  return found;
}

static bool mp_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  (void)snprintf(s_joined, sizeof(s_joined), "%s", ssid);
  (void)snprintf(s_join_pass, sizeof(s_join_pass), "%s", (password != NULL) ? password : "");
  s_join_open = (password == NULL);
  s_joins++;
  s_drop = false;
  s_join_failing = (s_fail_next > 0);
  if (s_fail_next > 0)
  {
    s_fail_next--;
  }
  return true;
}

static void mp_leave(void *ctx)
{
  (void)ctx;
  s_joined[0] = '\0';
  s_leaves++;
}

static void mp_link(void *ctx, owlink_link_status_t *out)
{
  (void)ctx;
  out->reason = OWLINK_REASON_NONE;
  out->raw = 0;
  if ((s_joined[0] == '\0') || s_drop)
  {
    out->link = OWLINK_LINK_DOWN;
  }
  else if (in_list(s_bad, s_joined) || s_join_failing ||
           ((s_bad_pass != NULL) && (strcmp(s_join_pass, s_bad_pass) == 0)))
  {
    out->link = OWLINK_LINK_FAILED;
    out->reason = s_bad_why;
    out->raw = 7;
  }
  else if (in_list(s_slow, s_joined))
  {
    out->link = OWLINK_LINK_JOINING;
  }
  else
  {
    out->link = OWLINK_LINK_UP;
  }
}

static void mp_restart(void *ctx)
{
  (void)ctx;
  s_restarts++;
  s_joined[0] = '\0';
}

static uint32_t mp_now(void *ctx)
{
  (void)ctx;
  return s_clock;
}

static uint32_t mp_rand(void *ctx)
{
  (void)ctx;
  return s_rand;
}

static uint8_t s_sta_channel; /* the joined network's channel (0: not reported) */

static void mp_info(void *ctx, owlink_info_t *out)
{
  (void)ctx;
  (void)memset(out, 0, sizeof(*out));
  if (s_joined[0] != '\0')
  {
    out->has_channel = (s_sta_channel != 0U);
    out->channel = s_sta_channel;
    out->has_ip = true;
    out->ip[0] = 192U;
    out->ip[1] = 168U;
    out->ip[2] = 1U;
    out->ip[3] = 50U;
  }
}

static bool mp_scan_start(void *ctx)
{
  (void)ctx;
  if (s_scan_ok)
  {
    s_scan_starts++;
  }
  return s_scan_ok;
}

static owlink_scan_poll_t mp_scan_poll(void *ctx)
{
  (void)ctx;
  return s_scan_result;
}

static bool mp_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool ok = (int)index < s_scan_n;

  (void)ctx;
  if (ok)
  {
    *out = s_scan[index];
  }
  return ok;
}

static bool mp_lock(void *arg, bool lock)
{
  bool ok = true;

  (void)arg;
  if (lock)
  {
    if (s_in_prov)
    {
      s_take_no++;
      ok = (s_take_no > 31) || ((s_refuse_mask & (1UL << s_take_no)) == 0U);
    }
    else
    {
      s_mgr_take_no++;
      ok = (s_mgr_take_no > 31) || ((s_mgr_refuse_mask & (1UL << s_mgr_take_no)) == 0U);
    }
    if (ok)
    {
      s_locked = true;
    }
  }
  else
  {
    s_locked = false;
    ok = !(s_in_prov && s_unlock_fail);
  }
  return ok;
}

static owlink_port_t mgr_port(void)
{
  owlink_port_t port;

  (void)memset(&port, 0, sizeof(port));
  port.join = mp_join;
  port.leave = mp_leave;
  port.link_status = mp_link;
  port.radio_restart = mp_restart;
  port.now_ms = mp_now;
  port.rand32 = mp_rand;
  port.info = mp_info;
  port.no_open_networks = s_no_open;
  if (s_has_scan)
  {
    port.scan_start = mp_scan_start;
    port.scan_poll = mp_scan_poll;
    port.scan_entry = mp_scan_entry;
  }
  return port;
}

static uint8_t s_scan_channel; /* the channel add_scan() gives */

static void add_scan(const char *ssid, int16_t rssi, bool open)
{
  if (s_scan_n < MAX_SCAN)
  {
    (void)memset(&s_scan[s_scan_n], 0, sizeof(s_scan[0]));
    (void)snprintf(s_scan[s_scan_n].ssid, sizeof(s_scan[0].ssid), "%s", ssid);
    s_scan[s_scan_n].rssi_dbm = rssi;
    s_scan[s_scan_n].open = open;
    s_scan[s_scan_n].channel = s_scan_channel;
    s_scan_n++;
  }
}

/*=======================================================================================
 * The fake access point and network interface
 *=======================================================================================*/

#define NSLOTS 3
#define RX_MAX 2048
#define TX_MAX 8192
#define UDP_Q 8

typedef struct
{
  bool busy;       /* accepted (or waiting to be) and not yet ended */
  bool pending;    /* waiting for accept() */
  bool reset;      /* the client reset it: recv and send read -1 */
  bool stall;      /* send() takes nothing */
  bool ended;      /* end() called */
  int ended_after; /* ended() reads 1 after this many more calls */
  uint8_t rx[RX_MAX];
  size_t rx_len;
  size_t rx_at;
  uint8_t tx[TX_MAX];
  size_t tx_len;
} nslot_t;

typedef struct
{
  uint8_t data[640];
  size_t len;
} dgram_t;

static nslot_t s_ns[NSLOTS];
static size_t s_send_limit;   /* the most send() takes at once; 0: all */
static bool s_open_ok;
static int s_opens;
static int s_closes;
static bool s_open_dhcp;
static uint8_t s_open_ip[4];
static bool s_net_ended_fn;   /* the interface reports ended() */
static int s_ended_delay;     /* ended() reads 1 after this many calls past end() */
static dgram_t s_udp_q[2][UDP_Q]; /* [0] DNS, [1] DHCP */
static int s_udp_n[2];
static int s_udp_recv_67;
static dgram_t s_udp_out[16];
static uint16_t s_udp_out_service[16];
static uint8_t s_udp_out_to[16][4];
static uint16_t s_udp_out_port[16];
static int s_udp_out_n;
static uint16_t s_http_port = 80U;

static int svc(uint16_t service)
{
  return (service == 53U) ? 0 : 1;
}

static bool nf_open(void *ctx, const uint8_t ip[4], bool dhcp)
{
  (void)ctx;
  s_opens++;
  s_open_dhcp = dhcp;
  (void)memcpy(s_open_ip, ip, 4U);
  return s_open_ok;
}

static void nf_close(void *ctx)
{
  int i;

  (void)ctx;
  s_closes++;
  for (i = 0; i < NSLOTS; i++)
  {
    s_ns[i].busy = false;
    s_ns[i].pending = false;
  }
}

static int32_t nf_accept(void *ctx)
{
  int32_t slot = -1;
  int i;

  (void)ctx;
  for (i = 0; (i < NSLOTS) && (slot < 0); i++)
  {
    if (s_ns[i].pending)
    {
      s_ns[i].pending = false;
      slot = i;
    }
  }
  return slot;
}

static int32_t nf_recv(void *ctx, int32_t slot, uint8_t *buf, size_t len)
{
  nslot_t *s = &s_ns[slot];
  int32_t n = 0;

  (void)ctx;
  if (s->reset)
  {
    n = -1;
  }
  else if (s->rx_at < s->rx_len)
  {
    size_t k = s->rx_len - s->rx_at;

    if (k > len)
    {
      k = len;
    }
    (void)memcpy(buf, &s->rx[s->rx_at], k);
    s->rx_at += k;
    n = (int32_t)k;
  }
  return n;
}

static int32_t nf_send(void *ctx, int32_t slot, const uint8_t *data, size_t len)
{
  nslot_t *s = &s_ns[slot];
  size_t k = len;

  (void)ctx;
  if (s->reset)
  {
    return -1;
  }
  if (s->stall)
  {
    k = 0U;
  }
  if ((s_send_limit > 0U) && (k > s_send_limit))
  {
    k = s_send_limit;
  }
  if (s->tx_len + k > TX_MAX)
  {
    k = TX_MAX - s->tx_len;
  }
  (void)memcpy(&s->tx[s->tx_len], data, k);
  s->tx_len += k;
  return (int32_t)k;
}

static void nf_end(void *ctx, int32_t slot)
{
  (void)ctx;
  s_ns[slot].ended = true;
  s_ns[slot].ended_after = s_ended_delay;
  if (!s_net_ended_fn)
  {
    s_ns[slot].busy = false;
  }
}

static int32_t nf_ended(void *ctx, int32_t slot)
{
  int32_t r = 0;

  (void)ctx;
  if (s_ns[slot].ended_after <= 0)
  {
    r = 1;
    s_ns[slot].busy = false;
  }
  else
  {
    s_ns[slot].ended_after--;
  }
  return r;
}

static int32_t nf_udp_recv(void *ctx, uint16_t service, uint8_t *buf, size_t len, uint8_t from[4],
                           uint16_t *from_port)
{
  int q = svc(service);
  int32_t n = 0;

  (void)ctx;
  if (service == 67U)
  {
    s_udp_recv_67++;
  }
  if (s_udp_n[q] > 0)
  {
    dgram_t d = s_udp_q[q][0];
    int i;

    for (i = 1; i < s_udp_n[q]; i++)
    {
      s_udp_q[q][i - 1] = s_udp_q[q][i];
    }
    s_udp_n[q]--;
    if (d.len > len)
    {
      n = -1;
    }
    else
    {
      (void)memcpy(buf, d.data, d.len);
      n = (int32_t)d.len;
      from[0] = 192U;
      from[1] = 168U;
      from[2] = 4U;
      from[3] = 16U;
      *from_port = 5353U;
    }
  }
  return n;
}

static bool nf_udp_send(void *ctx, uint16_t service, const uint8_t to[4], uint16_t to_port,
                        const uint8_t *data, size_t len)
{
  (void)ctx;
  if ((s_udp_out_n < 16) && (len <= sizeof(s_udp_out[0].data)))
  {
    (void)memcpy(s_udp_out[s_udp_out_n].data, data, len);
    s_udp_out[s_udp_out_n].len = len;
    s_udp_out_service[s_udp_out_n] = service;
    (void)memcpy(s_udp_out_to[s_udp_out_n], to, 4U);
    s_udp_out_port[s_udp_out_n] = to_port;
    s_udp_out_n++;
  }
  return true;
}

static owlink_prov_net_t s_net;

/* The access point. */
static bool s_ap_ok;
static int s_ap_starts;
static int s_ap_stops;
static bool s_ap_up;
static char s_ap_ssid[40];
static bool s_ap_open;
static uint8_t s_ap_addr[4] = {192U, 168U, 4U, 1U};

static uint8_t s_ap_channel; /* the channel of the latest ap_start() */

static bool pp_ap_start(void *ctx, const char *ssid, const char *password, uint8_t channel)
{
  (void)ctx;
  s_ap_channel = channel;
  s_ap_starts++;
  (void)snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s", ssid);
  s_ap_open = (password == NULL);
  s_ap_up = s_ap_ok;
  return s_ap_ok;
}

static void pp_ap_stop(void *ctx)
{
  (void)ctx;
  s_ap_stops++;
  s_ap_up = false;
}

static void pp_ap_address(void *ctx, uint8_t ip[4])
{
  (void)ctx;
  (void)memcpy(ip, s_ap_addr, 4U);
}

static void pp_mac(void *ctx, uint8_t mac[6])
{
  (void)ctx;
  mac[0] = 0x02U;
  mac[1] = 0U;
  mac[2] = 0U;
  mac[3] = 0U;
  mac[4] = 0xABU;
  mac[5] = 0xCDU;
}

static owlink_prov_port_t s_pport;

/*=======================================================================================
 * The fake serial port
 *=======================================================================================*/

#define SER_MAX 16384
static uint8_t s_ser_out[SER_MAX];
static size_t s_ser_out_len;
static uint8_t s_ser_in[2048];
static size_t s_ser_in_len;
static size_t s_ser_in_at;
static bool s_ser_refuse;
static int s_ser_writes;
static size_t s_ser_max_write;
static owlink_prov_serial_t s_serial;

static bool sf_write(void *ctx, const uint8_t *data, size_t len)
{
  bool ok = !s_ser_refuse;

  (void)ctx;
  if (ok && (s_ser_out_len + len <= SER_MAX))
  {
    (void)memcpy(&s_ser_out[s_ser_out_len], data, len);
    s_ser_out_len += len;
    s_ser_writes++;
    if (len > s_ser_max_write)
    {
      s_ser_max_write = len;
    }
  }
  return ok;
}

static size_t sf_read(void *ctx, uint8_t *buf, size_t len)
{
  size_t n = s_ser_in_len - s_ser_in_at;

  (void)ctx;
  if (n > len)
  {
    n = len;
  }
  (void)memcpy(buf, &s_ser_in[s_ser_in_at], n);
  s_ser_in_at += n;
  return n;
}

static void ser_in(const uint8_t *data, size_t len)
{
  (void)memcpy(&s_ser_in[s_ser_in_len], data, len);
  s_ser_in_len += len;
}

/* An Improv command packet (type 3) into @p out: its size. */
static size_t improv_cmd(uint8_t *out, uint8_t cmd, const uint8_t *data, uint8_t len)
{
  uint8_t sum = 0U;
  size_t n = 0U;
  size_t i;

  (void)memcpy(out, "IMPROV", 6U);
  out[6] = 1U;
  out[7] = OWLINK_IMPROV_TYPE_RPC;
  out[8] = (uint8_t)(len + 2U);
  out[9] = cmd;
  out[10] = len;
  if (len > 0U)
  {
    (void)memcpy(&out[11], data, len);
  }
  n = 11U + len;
  for (i = 0U; i < n; i++)
  {
    sum = (uint8_t)(sum + out[i]);
  }
  out[n] = sum;
  return n + 1U;
}

/* Improv's 0x01 with an SSID and a password into the serial input. */
static void improv_wifi(const char *ssid, const char *password)
{
  uint8_t data[120];
  uint8_t pkt[140];
  size_t sl = strlen(ssid);
  size_t pl = strlen(password);

  data[0] = (uint8_t)sl;
  (void)memcpy(&data[1], ssid, sl);
  data[1 + sl] = (uint8_t)pl;
  (void)memcpy(&data[2 + sl], password, pl);
  ser_in(pkt, improv_cmd(pkt, OWLINK_IMPROV_CMD_WIFI, data, (uint8_t)(2U + sl + pl)));
  ser_in((const uint8_t *)"\n", 1U);
}

static void improv_simple(uint8_t cmd)
{
  uint8_t pkt[20];

  ser_in(pkt, improv_cmd(pkt, cmd, NULL, 0U));
  ser_in((const uint8_t *)"\n", 1U);
}

/* The packets the device wrote: type, data and its length, in order. */
#define MAX_PKTS 64
static uint8_t s_pk_type[MAX_PKTS];
static uint8_t s_pk_data[MAX_PKTS][256];
static uint8_t s_pk_len[MAX_PKTS];
static int s_pk_n;
static int s_pk_bad; /* frames without their newlines or with a bad checksum */

static void parse_out(void)
{
  size_t i = 0U;

  s_pk_n = 0;
  s_pk_bad = 0;
  while (i + 11U <= s_ser_out_len)
  {
    if ((s_ser_out[i] == '\n') && (memcmp(&s_ser_out[i + 1U], "IMPROV", 6U) == 0))
    {
      const uint8_t *f = &s_ser_out[i + 1U];
      uint8_t len = f[8];
      uint8_t sum = 0U;
      size_t k;

      for (k = 0U; k < 9U + (size_t)len; k++)
      {
        sum = (uint8_t)(sum + f[k]);
      }
      if ((sum != f[9U + len]) || (f[10U + len] != '\n') || (f[6] != 1U))
      {
        s_pk_bad++;
      }
      if (s_pk_n < MAX_PKTS)
      {
        s_pk_type[s_pk_n] = f[7];
        s_pk_len[s_pk_n] = len;
        (void)memcpy(s_pk_data[s_pk_n], &f[9], len);
        s_pk_n++;
      }
      i += 12U + len;
    }
    else
    {
      i++;
    }
  }
}

/* Packet @p k is of @p type with first data byte @p b0. */
static bool pk_is(int k, uint8_t type, uint8_t b0)
{
  return (k < s_pk_n) && (s_pk_type[k] == type) && (s_pk_len[k] >= 1U) &&
         (s_pk_data[k][0] == b0);
}

/* The index of the first packet from @p from of @p type with first byte @p b0, or -1. */
static int pk_find(int from, uint8_t type, uint8_t b0)
{
  int k;
  int found = -1;

  for (k = from; (k < s_pk_n) && (found < 0); k++)
  {
    if (pk_is(k, type, b0))
    {
      found = k;
    }
  }
  return found;
}

/*=======================================================================================
 * The RAM store
 *=======================================================================================*/

static uint8_t s_mem[2][2048];
static int s_read_fail_at;  /* this read (from 1) fails; 0: none */
static int s_reads;
static bool s_erase_fail;
static bool s_fail_read_after_write; /* after a save, the next header read (a reload's) fails */
static bool s_header_fail;

static bool st_init(void *ctx)
{
  (void)ctx;
  return true;
}

static bool st_read(void *ctx, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len)
{
  (void)ctx;
  s_reads++;
  if (s_reads == s_read_fail_at)
  {
    return false;
  }
  if (s_header_fail && (offset == 0U) && (len == 16U)) /* the read-back reads 32 at a time */
  {
    s_header_fail = false;
    return false;
  }
  (void)memcpy(buf, &s_mem[slot][offset], len);
  return true;
}

static bool st_write(void *ctx, uint8_t slot, const uint8_t *data, size_t len)
{
  (void)ctx;
  if (s_fail_read_after_write)
  {
    s_fail_read_after_write = false;
    s_header_fail = true;
  }
  (void)memcpy(s_mem[slot], data, len);
  return true;
}

static bool st_erase(void *ctx, uint8_t slot)
{
  (void)ctx;
  if (s_erase_fail)
  {
    return false;
  }
  (void)memset(s_mem[slot], 0xFF, sizeof(s_mem[slot]));
  return true;
}

static owlink_store_t s_store;
static owlink_store_data_t s_data;
static owlink_store_data_t s_check;

static owlink_store_backend_t store_backend(void)
{
  owlink_store_backend_t b;

  b.ctx = NULL;
  b.init = st_init;
  b.read = st_read;
  b.write = st_write;
  b.erase = st_erase;
  b.slot_size = 2048U;
  return b;
}

/*=======================================================================================
 * Events, the handler and the run loop
 *=======================================================================================*/

#define MAX_EV 64
static owlink_prov_event_t s_ev[MAX_EV];
static char s_ev_ssid[MAX_EV][OWLINK_SSID_MAX_LEN + 1U];
static int s_ev_n;
static int s_ready_calls;
static bool s_start_in_cb;  /* the STOPPED event calls owlink_prov_start() */
static bool s_stop_mgr_in_cb; /* the STOPPED event calls owlink_stop() */
static bool s_input_in_cb;    /* the STARTED event gives Improv a 0x03 */
static bool s_no_serial;      /* prov_setup() passes no serial port */

static owlink_prov_t s_prov;
static owlink_port_t s_port;
static owlink_config_t s_cfg;
static owlink_prov_config_t s_pcfg;
static owlink_prov_setup_t s_setup;
static owlink_network_t s_home[2];
static char s_home_ssid[2][16];
static char s_home_pass[2][16];

static void ev_cb(const owlink_prov_event_t *e, void *user)
{
  (void)user;
  if (s_ev_n < MAX_EV)
  {
    s_ev[s_ev_n] = *e;
    (void)snprintf(s_ev_ssid[s_ev_n], sizeof(s_ev_ssid[0]), "%s", (e->ssid != NULL) ? e->ssid : "");
    s_ev_n++;
  }
  if ((e->id == OWLINK_PROV_EVENT_STOPPED) && s_start_in_cb)
  {
    s_start_in_cb = false;
    ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  }
  if ((e->id == OWLINK_PROV_EVENT_STOPPED) && s_stop_mgr_in_cb)
  {
    s_stop_mgr_in_cb = false;
    ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  }
  if ((e->id == OWLINK_PROV_EVENT_STARTED) && s_input_in_cb)
  {
    uint8_t pkt[20];
    size_t n;

    s_input_in_cb = false;
    n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, NULL, 0U);
    ASSERT_EQ(owlink_prov_improv_input(&s_prov, pkt, n), OWLINK_OK);
  }
}

/* The index of the first event of @p id from @p from, or -1. */
static int ev_find(int from, owlink_prov_event_id_t id)
{
  int k;
  int found = -1;

  for (k = from; (k < s_ev_n) && (found < 0); k++)
  {
    if (s_ev[k].id == id)
    {
      found = k;
    }
  }
  return found;
}

static void ready_cb(owlink_t *m, void *user)
{
  (void)user;
  ASSERT_TRUE(m == &s_mgr);
  s_ready_calls++;
}

static uint32_t s_last_wait;

/* One pass of the application's loop: the manager, then the handler (the calling rule). */
static void step(uint32_t ms)
{
  s_clock += ms;
  s_mgr_take_no = 0;
  (void)owlink_poll(&s_mgr);
  s_take_no = 0;
  s_in_prov = true;
  s_last_wait = owlink_prov_poll(&s_prov);
  s_in_prov = false;
}

static void run(uint32_t ms)
{
  uint32_t t;

  for (t = 0U; t < ms; t += 50U)
  {
    step(50U);
  }
}

static owlink_state_t mgr_state(void)
{
  owlink_status_t st;

  (void)owlink_get_status(&s_mgr, &st);
  return st.state;
}

static owlink_prov_state_t prov_state(void)
{
  owlink_prov_status_t st;

  (void)owlink_prov_get_status(&s_prov, &st);
  return st.state;
}

/* Everything back to a fresh start: no manager, a scanning port, an access point that starts. */
static void reset_all(void)
{
  (void)memset(&s_mgr, 0, sizeof(s_mgr));
  (void)memset(&s_prov, 0, sizeof(s_prov));
  s_clock = 1000U;
  s_rand = 0x80000000U;
  s_joined[0] = '\0';
  s_joins = 0;
  s_leaves = 0;
  s_restarts = 0;
  (void)memset((void *)s_bad, 0, sizeof(s_bad));
  (void)memset((void *)s_slow, 0, sizeof(s_slow));
  s_bad_why = OWLINK_REASON_AUTH_FAILED;
  s_no_open = false;
  s_drop = false;
  s_fail_next = 0;
  s_join_failing = false;
  s_scan_n = 0;
  s_scan_channel = 6U;
  s_sta_channel = 6U;
  s_ap_channel = 0U;
  s_scan_ok = true;
  s_scan_result = OWLINK_SCAN_DONE;
  s_scan_starts = 0;
  s_has_scan = true;
  s_refuse_mask = 0U;
  s_take_no = 0;
  s_mgr_refuse_mask = 0U;
  s_mgr_take_no = 0;
  s_unlock_fail = false;
  s_bad_pass = NULL;
  s_in_prov = false;
  s_locked = false;
  (void)memset(s_ns, 0, sizeof(s_ns));
  s_send_limit = 0U;
  s_open_ok = true;
  s_opens = 0;
  s_closes = 0;
  s_net_ended_fn = true;
  s_ended_delay = 0;
  (void)memset(s_udp_n, 0, sizeof(s_udp_n));
  s_udp_out_n = 0;
  s_udp_recv_67 = 0;
  s_http_port = 80U;
  s_ap_ok = true;
  s_ap_starts = 0;
  s_ap_stops = 0;
  s_ap_up = false;
  s_ap_addr[0] = 192U;
  s_ap_addr[1] = 168U;
  s_ap_addr[2] = 4U;
  s_ap_addr[3] = 1U;
  s_ser_out_len = 0U;
  s_ser_in_len = 0U;
  s_ser_in_at = 0U;
  s_ser_refuse = false;
  s_ser_writes = 0;
  s_ser_max_write = 0U;
  s_reads = 0;
  s_read_fail_at = 0;
  s_erase_fail = false;
  s_fail_read_after_write = false;
  s_header_fail = false;
  (void)memset(s_mem, 0xFF, sizeof(s_mem));
  s_ev_n = 0;
  s_ready_calls = 0;
  s_start_in_cb = false;
  s_stop_mgr_in_cb = false;
  s_input_in_cb = false;
  s_no_serial = false;

  (void)owlink_config_defaults(&s_cfg);
  (void)owlink_prov_config_defaults(&s_pcfg);
  (void)snprintf(s_home_ssid[0], sizeof(s_home_ssid[0]), "Home");
  (void)snprintf(s_home_pass[0], sizeof(s_home_pass[0]), "homepass");
  (void)snprintf(s_home_ssid[1], sizeof(s_home_ssid[1]), "Office");
  (void)snprintf(s_home_pass[1], sizeof(s_home_pass[1]), "officepass");
  s_home[0].ssid = s_home_ssid[0];
  s_home[0].password = s_home_pass[0];
  s_home[1].ssid = s_home_ssid[1];
  s_home[1].password = s_home_pass[1];

  (void)memset(&s_net, 0, sizeof(s_net));
  s_net.http_port = 80U;
  s_net.open = nf_open;
  s_net.close = nf_close;
  s_net.accept = nf_accept;
  s_net.recv = nf_recv;
  s_net.send = nf_send;
  s_net.end = nf_end;
  s_net.ended = nf_ended;
  s_net.udp_recv = nf_udp_recv;
  s_net.udp_send = nf_udp_send;
  (void)memset(&s_pport, 0, sizeof(s_pport));
  s_pport.ap_start = pp_ap_start;
  s_pport.ap_stop = pp_ap_stop;
  s_pport.ap_address = pp_ap_address;
  s_pport.mac = pp_mac;
  s_pport.chip = "TESTCHIP";
  s_pport.ap_with_sta = true;
  s_pport.dhcp = true;
  s_pport.net = &s_net;
  s_serial.ctx = NULL;
  s_serial.write = sf_write;
  s_serial.read = sf_read;
}

/* The manager (with @p count of the home networks, 0: none yet), the store and the handler. */
static owlink_result_t prov_setup(size_t count, bool store)
{
  owlink_store_backend_t b = store_backend();

  s_net.ended = s_net_ended_fn ? nf_ended : NULL;
  s_net.http_port = s_http_port;
  s_port = mgr_port();
  if (count > 0U)
  {
    ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &s_port, &s_cfg, s_home, NULL, count),
              OWLINK_OK);
    ASSERT_EQ(owlink_set_lock(&s_mgr, mp_lock, NULL), OWLINK_OK);
    ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  }
  if (store)
  {
    (void)owlink_store_open(&s_store, &b, NULL, NULL, &s_data);
  }
  (void)memset(&s_setup, 0, sizeof(s_setup));
  s_setup.m = &s_mgr;
  s_setup.port = &s_port;
  s_setup.config = &s_cfg;
  s_setup.networks = (count > 0U) ? s_home : NULL;
  s_setup.bssids = NULL;
  s_setup.count = count;
  s_setup.store = store ? &s_store : NULL;
  s_setup.prov_port = &s_pport;
  s_setup.serial = s_no_serial ? NULL : &s_serial;
  s_setup.cfg = &s_pcfg;
  s_setup.ready = ready_cb;
  s_setup.ready_user = NULL;
  {
    owlink_result_t r = owlink_prov_init(&s_prov, &s_setup);

    if (r == OWLINK_OK)
    {
      ASSERT_EQ(owlink_prov_set_event_cb(&s_prov, ev_cb, NULL), OWLINK_OK);
    }
    return r;
  }
}

/* A connection to the setup page with @p request: its slot. */
static int http_connect(const char *request)
{
  int i;
  int slot = -1;

  for (i = 0; (i < NSLOTS) && (slot < 0); i++)
  {
    if (!s_ns[i].busy)
    {
      slot = i;
    }
  }
  if (slot >= 0)
  {
    nslot_t *s = &s_ns[slot];

    (void)memset(s, 0, sizeof(*s));
    s->busy = true;
    s->pending = true;
    s->rx_len = strlen(request);
    (void)memcpy(s->rx, request, s->rx_len);
  }
  return slot;
}

/* What slot @p i got back, terminated. */
static const char *http_reply(int i)
{
  static char text[TX_MAX + 1];

  (void)memcpy(text, s_ns[i].tx, s_ns[i].tx_len);
  text[s_ns[i].tx_len] = '\0';
  return text;
}

/* A form POST to /save. */
static int http_save(const char *body)
{
  static char req[1024];

  (void)snprintf(req, sizeof(req),
                 "POST /save HTTP/1.1\r\nHost: 192.168.4.1\r\nContent-Type: "
                 "application/x-www-form-urlencoded\r\nContent-Length: %u\r\n\r\n%s",
                 (unsigned int)strlen(body), body);
  return http_connect(req);
}

/* Start a session and run until ACTIVE. */
static void to_active(void)
{
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(300U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
}

/*=======================================================================================
 * V01 sessions
 *=======================================================================================*/

static void test_V01_sessions(void)
{
  int k;

  /* A manager connected on Home; a session: STARTED, the manager stopped, then ACTIVE with the
   * access point (the default SSID) and the interface opened on its address with DHCP. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(s_ev_n, 1);
  ASSERT_EQ(s_ev[0].id, OWLINK_PROV_EVENT_STARTED);
  ASSERT_EQ(s_ev[0].reason, OWLINK_PROV_REASON_APP);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  ASSERT_EQ(s_ap_starts, 0); /* not before the manager reads IDLE */
  run(200U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_STR(s_ap_ssid, "OpenWiFiLink-ABCD");
  ASSERT_TRUE(s_ap_open);
  ASSERT_EQ(s_opens, 1);
  ASSERT_TRUE(s_open_dhcp);
  ASSERT_EQ(s_open_ip[3], 1);
  ASSERT_EQ(s_scan_starts, 1); /* one scan as the session begins */

  /* Stop: the interface closed, the access point stopped, the previous list given back and
   * the manager connected again; STOPPED last. */
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(300U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_closes, 1);
  ASSERT_EQ(s_ap_stops, 1);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(s_ev[s_ev_n - 1].result, OWLINK_OK);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Home");

  /* timeout_ms: the session ends by itself. */
  reset_all();
  s_pcfg.timeout_ms = 30000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(29000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  run(1000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);

  /* owlink_start() then owlink_prov_start() before the manager's first poll: the manager never
   * joins during the session. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  s_in_prov = true;
  (void)owlink_prov_poll(&s_prov); /* the handler first, the manager not polled yet */
  s_in_prov = false;
  run(2000U);
  ASSERT_EQ(s_joins, 0);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);

  /* can't connect: Home keeps failing; a session after cant_connect_ms, CANT_CONNECT; when it
   * times out the networks go back, and another comes only after cant_connect_ms more. */
  reset_all();
  s_bad[0] = "Home";
  s_pcfg.cant_connect_ms = 10000U;
  s_pcfg.timeout_ms = 30000U;
  s_pcfg.ap_password = "setup-1234";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(9800U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  run(1000U);
  ASSERT_TRUE(prov_state() != OWLINK_PROV_OFF);
  k = ev_find(0, OWLINK_PROV_EVENT_STARTED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].reason, OWLINK_PROV_REASON_CANT_CONNECT);
  }
  ASSERT_FALSE(s_ap_open);
  run(30500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  k = s_ev_n;
  run(8000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(ev_find(k, OWLINK_PROV_EVENT_STARTED), -1);
  run(2000U);
  ASSERT_TRUE(ev_find(k, OWLINK_PROV_EVENT_STARTED) >= 0);

  /* STOPPING: a network refused as busy (0xFF), 0x04 the empty result. A lock that refuses
   * every take keeps the handler in STOPPING. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_refuse_mask = 0xFFFFFFFEUL;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(200U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  s_ser_out_len = 0U;
  improv_wifi("Cafe", "cafepass1");
  run(200U);
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_OTHER) >= 0);
  k = pk_find(0, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_pk_len[k], 2); /* the empty result */
  }
  ASSERT_EQ(s_ap_starts, 0);
  s_refuse_mask = 0U;
  run(300U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);

  /* web off: no access point, Improv alone; a try that joins ends the session at once, the
   * manager still CONNECTED; a can't-connect session needs no password then. */
  reset_all();
  s_pcfg.web = false;
  s_pcfg.cant_connect_ms = 10000U;
  s_pcfg.timeout_ms = 30000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(s_ap_starts, 0);
  ASSERT_EQ(s_opens, 0);
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_FAILED), -1); /* its own end: not abandoned */
  parse_out();
  ASSERT_EQ(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNABLE), -1);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Cafe");

  /* An Improv try outside a session: TRYING with the reason NONE, then OFF. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  {
    owlink_prov_status_t st;

    ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
    ASSERT_EQ(st.state, OWLINK_PROV_TRYING);
    ASSERT_EQ(st.reason, OWLINK_PROV_REASON_NONE);
  }
  s_slow[0] = NULL;
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_STARTED), -1);

  /* A start in LINGER: the session ends (close, stop, STOPPED), then a new one (STARTED). */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_LINGER);
  k = s_ev_n;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(s_closes, 1);
  ASSERT_EQ(s_ap_stops, 1);
  ASSERT_EQ(s_ev[k].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(s_ev[k + 1].id, OWLINK_PROV_EVENT_STARTED);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_EQ(s_ap_starts, 2);

  /* A stop during a session's try: FAILED (ABANDONED) then STOPPED, Improv's error 0x03 then
   * Ready, no access point started between. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  s_ser_out_len = 0U;
  k = s_ev_n;
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(300U);
  ASSERT_EQ(s_ev[k].id, OWLINK_PROV_EVENT_FAILED);
  ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_ABANDONED);
  ASSERT_EQ(s_ev[k + 1].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(s_ap_starts, 1);
  parse_out();
  k = pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNABLE);
  ASSERT_TRUE(k >= 0);
  ASSERT_TRUE(pk_find(k, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_READY) > k);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Home");

  /* A start from the handler's own STOPPED event: carried out at the next poll. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_start_in_cb = true;
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);
  step(50U);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STARTED);

  /* The poll's wait: in OFF 1000 without Improv's serial, at most 250 with it; in a session
   * poll_period_ms. */
  reset_all();
  s_pcfg.poll_period_ms = 100U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(s_last_wait, 250);
  to_active();
  ASSERT_EQ(s_last_wait, 100);
  reset_all();
  s_pcfg.improv = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(s_last_wait, 1000);
}

/*=======================================================================================
 * V02 a try that joins
 *=======================================================================================*/

static void test_V02_joins(void)
{
  owlink_store_backend_t b = store_backend();
  owlink_prov_status_t st;
  int k;

  /* A saved record [Home, Office] with a configuration; a session; the page's form sends Cafe:
   * the candidate alone joins, then [Cafe, Home, Office] and the configuration are saved; the
   * manager keeps the candidate until it leaves CONNECTED, then gets the saved list. */
  reset_all();
  s_cfg.cooldown_ms = 45000U;
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, s_home, NULL, 2U, &s_cfg), OWLINK_OK);
  ASSERT_EQ(prov_setup(2U, false), OWLINK_OK);
  s_prov.store = &s_store;
  run(200U);
  to_active();
  k = http_save("ssid=Cafe&password=cafepass1");
  ASSERT_TRUE(k >= 0);
  run(200U);
  ASSERT_TRUE(strstr(http_reply(k), "303 See Other") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "Location: /status") != NULL);
  run(500U);
  ASSERT_STR(s_joined, "Cafe");
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_TRYING) >= 0);
  k = ev_find(0, OWLINK_PROV_EVENT_SAVED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_STR(s_ev_ssid[k], "Cafe");
    ASSERT_TRUE(s_ev[k].saved);
  }
  ASSERT_EQ(prov_state(), OWLINK_PROV_LINGER);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
  ASSERT_EQ(s_check.count, 3);
  ASSERT_STR(s_check.networks[0].ssid, "Cafe");
  ASSERT_STR(s_check.networks[1].ssid, "Home");
  ASSERT_STR(s_check.networks[2].ssid, "Office");
  ASSERT_TRUE(s_check.has_config);
  ASSERT_EQ(s_check.config.cooldown_ms, 45000);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_TRUE(st.saved);
  run(30500U); /* LINGER over (no scan: the channel unknown, 30 s): the session ends */
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Cafe");
  s_drop = true; /* the manager leaves CONNECTED: the deferred switch */
  run(3000U);
  {
    owlink_status_t ms;

    (void)owlink_get_status(&s_mgr, &ms);
    ASSERT_EQ(ms.network_count, 3);
  }

  /* No manager initialised before: the first network through Improv initialises it, ready()
   * once; saved alone with no configuration. */
  reset_all();
  ASSERT_EQ(prov_setup(0U, true), OWLINK_OK);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  ASSERT_EQ(s_ready_calls, 1);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
  ASSERT_EQ(s_check.count, 1);
  ASSERT_FALSE(s_check.has_config);

  /* Without a store: CONNECTED, not saved, OK. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, false), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  k = ev_find(0, OWLINK_PROV_EVENT_CONNECTED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_FALSE(s_ev[k].saved);
    ASSERT_EQ(s_ev[k].result, OWLINK_OK);
  }

  /* A save that fails: CONNECTED with ERR_STORAGE; the next try that joins still saves the new
   * network with the stored ones. */
  reset_all();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, s_home, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(prov_setup(1U, false), OWLINK_OK);
  s_prov.store = &s_store;
  run(200U);
  to_active();
  s_erase_fail = true;
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  k = ev_find(0, OWLINK_PROV_EVENT_CONNECTED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].result, OWLINK_ERR_STORAGE);
  }
  ASSERT_EQ(s_prov.own.count, 1);
  ASSERT_STR(s_prov.own.networks[0].ssid, "Cafe");
  s_erase_fail = false;
  run(11000U);
  to_active();
  improv_wifi("Bar", "barpass12");
  run(600U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
  ASSERT_EQ(s_check.count, 2);
  ASSERT_STR(s_check.networks[0].ssid, "Bar");
  ASSERT_STR(s_check.networks[1].ssid, "Home");

  /* The first reload failing: no save, CONNECTED with ERR_STORAGE, the store still open. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_read_fail_at = s_reads + 1;
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  k = ev_find(0, OWLINK_PROV_EVENT_CONNECTED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].result, OWLINK_ERR_STORAGE);
    ASSERT_FALSE(s_ev[k].saved);
  }
  ASSERT_TRUE(s_store.opened);

  /* The merge: 8 at most, the candidate's SSID once, first. */
  reset_all();
  {
    owlink_network_t eight[8];
    char names[8][8];
    int i;

    for (i = 0; i < 8; i++)
    {
      (void)snprintf(names[i], sizeof(names[i]), "N%d", i);
      eight[i].ssid = names[i];
      eight[i].password = NULL;
    }
    (void)snprintf(names[5], sizeof(names[5]), "Cafe");
    ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
    ASSERT_EQ(owlink_store_save(&s_store, eight, NULL, 8U, NULL), OWLINK_OK);
    ASSERT_EQ(prov_setup(1U, false), OWLINK_OK);
    s_prov.store = &s_store;
    run(200U);
    to_active();
    improv_wifi("Cafe", "cafepass1");
    run(600U);
    ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
    ASSERT_EQ(s_check.count, 8);
    ASSERT_STR(s_check.networks[0].ssid, "Cafe");
    ASSERT_TRUE(s_check.networks[0].password != NULL);
    ASSERT_STR(s_check.networks[1].ssid, "N0");
    ASSERT_STR(s_check.networks[5].ssid, "N4");
    ASSERT_STR(s_check.networks[6].ssid, "N6");
    ASSERT_STR(s_check.networks[7].ssid, "N7");
  }
}

/*=======================================================================================
 * V03 a try that fails
 *=======================================================================================*/

static void test_V03_fails(void)
{
  int k;

  /* A wrong password: FAILED (JOIN, the manager's reason); in the session the manager stays
   * stopped and the handler goes back to ACTIVE; another network then joins. */
  reset_all();
  s_bad[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "wrongpass");
  run(500U);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_JOIN);
    ASSERT_EQ(s_ev[k].join_reason, OWLINK_REASON_AUTH_FAILED);
    ASSERT_EQ(s_ev[k].raw, 7);
  }
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  run(500U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
  improv_wifi("Bar", "barpass12");
  run(500U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_STR(s_joined, "Bar");

  /* A failed try, then the session ends: the previous list given back. */
  reset_all();
  s_bad[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "wrongpass");
  run(500U);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(500U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Home");

  /* The try's timeout (Improv's: 28 s at most). */
  reset_all();
  s_slow[0] = "Cafe";
  s_cfg.join_timeout_ms = 60000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(27500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  run(700U);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_TIMEOUT);
  }

  /* The manager's init refusing the candidate (an invalid configuration): REFUSED. */
  reset_all();
  s_cfg.poll_period_ms = 0U;
  ASSERT_EQ(prov_setup(0U, true), OWLINK_OK);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_REFUSED);
    ASSERT_EQ(s_ev[k].result, OWLINK_ERR_CONFIG);
  }

  /* Outside a session: a failed Improv try gives the previous list back, OFF. */
  reset_all();
  s_bad[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "wrongpass");
  run(600U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  run(1000U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Home");

  /* restart_after_failures 1, the backoff jittered to 0 ms, the handler polled right after the
   * manager: the try's failure never restarts the radio. */
  reset_all();
  s_bad[0] = "Cafe";
  s_bad_why = OWLINK_REASON_ASSOC_FAILED; /* restartable */
  s_cfg.restart_after_failures = 1U;
  s_cfg.jitter_pct = 100U;
  s_rand = 0U;
  s_pcfg.poll_period_ms = 1000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "wrongpass");
  run(3000U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_FAILED) >= 0);
  ASSERT_EQ(s_restarts, 0);
}

/*=======================================================================================
 * V04 the access point and the station
 *=======================================================================================*/

/*=======================================================================================
 * V03 a try that fails: the retries within it
 *=======================================================================================*/

/* The number of FAILED events. */
static int failed_events(void)
{
  int k;
  int n = 0;

  for (k = 0; k < s_ev_n; k++)
  {
    n += (s_ev[k].id == OWLINK_PROV_EVENT_FAILED) ? 1 : 0;
  }
  return n;
}

static void test_V03c_retries(void)
{
  int joins;
  int k;
  uint32_t t0;

  /* The first join fails once with ASSOC_FAILED (cyw43's first join after boot): the manager
   * joins again after its own backoff (810 ms here), and it's saved; no FAILED, Improv stays
   * Provisioning, no error 0x03. In a session and outside one. */
  reset_all();
  s_bad_why = OWLINK_REASON_ASSOC_FAILED;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  joins = s_joins;
  s_fail_next = 1;
  s_ser_out_len = 0U;
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(s_joins - joins, 1); /* the retry waits for the backoff */
  run(1500U);
  ASSERT_EQ(s_joins - joins, 2);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(failed_events(), 0);
  ASSERT_STR(s_joined, "Cafe");
  parse_out();
  ASSERT_EQ(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNABLE), -1);
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_PROVISIONED) >= 0);
  ASSERT_EQ(pk_find(0, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_READY), -1);
  reset_all();
  s_bad_why = OWLINK_REASON_DHCP_TIMEOUT;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_fail_next = 3; /* the third retry joins, after backoffs of 0.8, 1.4 and 4.9 s */
  improv_wifi("Cafe", "cafepass1");
  run(12000U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(failed_events(), 0);

  /* ASSOC_FAILED every time: FAILED after 4 joins (3 retries), each after the manager's backoff,
   * its reason the last one's; never a radio restart (restart_after_failures 5). */
  reset_all();
  s_bad[0] = "Cafe";
  s_bad_why = OWLINK_REASON_ASSOC_FAILED;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  joins = s_joins;
  s_ser_out_len = 0U;
  improv_wifi("Cafe", "cafepass1");
  {
    uint32_t at[8];
    int n = 0;
    int i;

    t0 = s_clock;
    while ((s_clock - t0) < 20000U)
    {
      int before = s_joins;

      step(50U);
      if ((s_joins > before) && (n < 8))
      {
        at[n++] = s_clock;
      }
    }
    ASSERT_EQ(n, 4);
    for (i = 1; i < n; i++)
    {
      ASSERT_TRUE((at[i] - at[i - 1]) >= 800U); /* spaced by the backoff, not at once */
    }
  }
  ASSERT_EQ(s_joins - joins, 4);
  ASSERT_EQ(failed_events(), 1);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_JOIN);
    ASSERT_EQ(s_ev[k].join_reason, OWLINK_REASON_ASSOC_FAILED);
  }
  ASSERT_EQ(s_restarts, 0);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  parse_out();
  k = pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNABLE);
  ASSERT_TRUE(k >= 0);
  ASSERT_EQ(pk_find(k + 1, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNABLE), -1);
  /* The next try has its own retries: its first join fails once, then it joins. */
  s_bad[0] = NULL;
  s_fail_next = 1;
  improv_wifi("Cafe", "cafepass1");
  run(3000U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(failed_events(), 1);

  /* Fewer failures than restart_after_failures: 3 allows 2 retries (3 joins), 1 none; with the
   * backoff at 0 ms, never a radio restart. */
  {
    static const uint8_t restart[2] = {3U, 1U};
    static const int expect[2] = {3, 1};
    int r;

    for (r = 0; r < 2; r++)
    {
      reset_all();
      s_bad[0] = "Cafe";
      s_bad_why = OWLINK_REASON_ASSOC_FAILED;
      s_cfg.restart_after_failures = restart[r];
      s_cfg.jitter_pct = 100U;
      s_rand = 0U;
      ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
      run(200U);
      to_active();
      joins = s_joins;
      improv_wifi("Cafe", "cafepass1");
      run(5000U);
      ASSERT_EQ(s_joins - joins, expect[r]);
      ASSERT_EQ(failed_events(), 1);
      ASSERT_EQ(s_restarts, 0);
    }
  }

  /* A wrong password, no such network, the whole join timeout: one join, then FAILED. */
  reset_all();
  s_bad[0] = "Cafe";
  s_bad_why = OWLINK_REASON_AUTH_FAILED;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  joins = s_joins;
  improv_wifi("Cafe", "wrongpass");
  run(2000U);
  ASSERT_EQ(s_joins - joins, 1);
  ASSERT_EQ(failed_events(), 1);
  reset_all();
  s_bad[0] = "Cafe";
  s_bad_why = OWLINK_REASON_AP_NOT_FOUND;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  joins = s_joins;
  improv_wifi("Cafe", "cafepass1");
  run(2000U);
  ASSERT_EQ(s_joins - joins, 1);
  ASSERT_EQ(failed_events(), 1);
  reset_all();
  s_slow[0] = "Cafe"; /* the manager's own join timeout: JOIN_TIMEOUT at 20 s */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  joins = s_joins;
  improv_wifi("Cafe", "cafepass1");
  run(23000U);
  ASSERT_EQ(failed_events(), 1);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].join_reason, OWLINK_REASON_JOIN_TIMEOUT);
  }
  ASSERT_EQ(s_joins - joins, 1);

  /* A retry never outlives the try: the first join fails, the second hangs; FAILED (TIMEOUT)
   * 28 s after the try began, not after the retry. */
  reset_all();
  s_bad_why = OWLINK_REASON_ASSOC_FAILED;
  s_slow[0] = "Cafe";
  s_cfg.join_timeout_ms = 60000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_fail_next = 1;
  improv_wifi("Cafe", "cafepass1");
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  t0 = s_clock;
  while ((prov_state() == OWLINK_PROV_TRYING) && ((s_clock - t0) < 40000U))
  {
    step(50U);
  }
  ASSERT_TRUE((s_clock - t0) >= 27900U);
  ASSERT_TRUE((s_clock - t0) <= 28100U);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  ASSERT_TRUE((k >= 0) && (s_ev[k].fail == OWLINK_PROV_FAIL_TIMEOUT));

  /* A retry sends the manager nothing: no requests owed, the same intent; it joins again on its
   * own after the backoff. */
  reset_all();
  s_bad_why = OWLINK_REASON_ASSOC_FAILED;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_fail_next = 1;
  improv_wifi("Cafe", "cafepass1");
  for (k = 0; (k < 40) && (s_prov.try_retries == 0U); k++)
  {
    step(50U);
  }
  ASSERT_EQ(s_prov.try_retries, 1);
  {
    owlink_prov_status_t st;

    ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
    ASSERT_EQ(st.requests_owed, 0);
  }
  run(2000U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(failed_events(), 0);
}

static void test_V04_access_point(void)
{
  int k;

  /* ap_with_sta false: the final page, end(), then close() and ap_stop() once ended() reads 1,
   * then the try's requests. */
  reset_all();
  s_pport.ap_with_sta = false;
  s_ended_delay = 2;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  k = http_save("ssid=Cafe&password=cafepass1");
  step(50U);
  step(50U); /* the final page: 2 KB a poll */
  ASSERT_TRUE(strstr(http_reply(k), "This setup network goes away") != NULL);
  ASSERT_EQ(s_ap_stops, 0);
  ASSERT_EQ(s_joins, 1); /* only Home so far */
  run(300U);
  ASSERT_EQ(s_ap_stops, 1);
  ASSERT_EQ(s_closes, 1);
  run(500U);
  ASSERT_STR(s_joined, "Cafe");
  /* It joined with no access point: the session ends at once, SAVED then STOPPED. */
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_FAILED), -1);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(s_ev[s_ev_n - 2].id, OWLINK_PROV_EVENT_SAVED);

  /* Without ended(): 1500 ms after end(). */
  reset_all();
  s_pport.ap_with_sta = false;
  s_net_ended_fn = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  (void)http_save("ssid=Cafe&password=cafepass1");
  run(1200U);
  ASSERT_EQ(s_ap_stops, 0);
  run(500U);
  ASSERT_EQ(s_ap_stops, 1);

  /* A failed try: the access point started again with the address the port gives now. */
  reset_all();
  s_pport.ap_with_sta = false;
  s_bad[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "wrongpass");
  run(200U);
  ASSERT_EQ(s_ap_stops, 1);
  s_ap_addr[2] = 42U;
  run(1000U);
  ASSERT_EQ(s_ap_starts, 2);
  ASSERT_EQ(s_open_ip[2], 42);

  /* A session ending in the final page's window: TRYING, FAILED (ABANDONED), STOPPED, and no
   * request for the candidate. */
  reset_all();
  s_pport.ap_with_sta = false;
  s_ended_delay = 1000;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  (void)http_save("ssid=Cafe&password=cafepass1");
  run(200U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(500U);
  k = ev_find(0, OWLINK_PROV_EVENT_FAILED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_ABANDONED);
    ASSERT_EQ(s_ev[k + 1].id, OWLINK_PROV_EVENT_STOPPED);
  }
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_STR(s_joined, "Home");

  /* ap_with_sta true: kept through the try, LINGER, then the end; the manager CONNECTED. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_LINGER);
  ASSERT_EQ(s_ap_stops, 0);
  run(30000U); /* no scan: the channel unknown, 30 s */
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ap_stops, 1);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);

  /* ap_start() refusing: retried for 5 s, then the session ends with ERR_PLATFORM. */
  reset_all();
  s_ap_ok = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(4000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  run(1600U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(s_ev[s_ev_n - 1].result, OWLINK_ERR_PLATFORM);

  /* open() refusing once, then working: the session goes on. */
  reset_all();
  s_open_ok = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(300U);
  ASSERT_TRUE(s_ap_stops >= 1); /* undone */
  s_open_ok = true;
  run(200U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  run(6000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);

  /* An Improv try during the retry cancels it: no ERR_PLATFORM end mid-try. */
  reset_all();
  s_ap_ok = false;
  s_slow[0] = "Cafe";
  s_cfg.join_timeout_ms = 60000U; /* the try ends at Improv's 28 s */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(1000U);
  improv_wifi("Cafe", "cafepass1");
  step(50U); /* this poll's retry, then the try */
  k = s_ap_starts;
  run(8000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  ASSERT_EQ(s_ap_starts, k);
  run(20500U); /* the try times out at 28 s: ACTIVE, the retry starting afresh */
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_FAILED) >= 0);
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  run(5500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ev[s_ev_n - 1].result, OWLINK_ERR_PLATFORM);
}

/*=======================================================================================
 * V05 the scan list
 *=======================================================================================*/

static bool length_agrees(const char *reply);

static void test_V05_scan(void)
{
  int k;
  int i;

  /* Each SSID once with the strongest entry, no hidden ones, 16 at most. */
  reset_all();
  add_scan("Alpha", -70, false);
  add_scan("", -40, false);
  add_scan("Alpha", -50, true);
  add_scan("<b>&\"'", -60, false);
  for (i = 0; i < 20; i++)
  {
    char name[8];

    (void)snprintf(name, sizeof(name), "W%02d", i);
    add_scan(name, (int16_t)(-80 - i), false);
  }
  add_scan("Mid", -70, false);
  add_scan("Late", -45, false); /* the list full: in place of the weakest */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  {
    owlink_prov_status_t st;

    ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
    ASSERT_EQ(st.scan_count, 16);
  }
  /* The 16 strongest, strongest first. */
  ASSERT_STR(s_prov.nets[0].ssid, "Late");
  ASSERT_STR(s_prov.nets[1].ssid, "Alpha");
  ASSERT_EQ(s_prov.nets[1].rssi_dbm, -50);
  ASSERT_STR(s_prov.nets[2].ssid, "<b>&\"'");
  ASSERT_STR(s_prov.nets[3].ssid, "Mid");
  ASSERT_STR(s_prov.nets[4].ssid, "W00");
  ASSERT_STR(s_prov.nets[15].ssid, "W11");
  for (i = 0; i < (int)s_prov.net_count; i++)
  {
    ASSERT_TRUE(s_prov.nets[i].ssid[0] != '\0'); /* no hidden one */
    ASSERT_TRUE((i == 0) || (s_prov.nets[i - 1].rssi_dbm >= s_prov.nets[i].rssi_dbm));
  }
  ASSERT_TRUE(s_prov.nets[1].open);

  /* The dropdown lists them, escaped: a lock or "open", the signal's bars as text. */
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(300U); /* about 4 KB, 2 KB a poll */
  ASSERT_TRUE(s_ns[k].ended);
  ASSERT_TRUE(length_agrees(http_reply(k)));
  ASSERT_TRUE(strstr(http_reply(k), "&lt;b&gt;&amp;&quot;&#39;") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "<b>&") == NULL);
  ASSERT_TRUE(strstr(http_reply(k), "<select name=\"ssid\" onchange=\"this.form.other.hidden="
                                    "this.value!=''\"><option value=\"Late\">Late &middot; "
                                    "&#128274; &middot; &#9602;&#9604;&#9606;&#9608;</option>"
                                    "<option value=\"Alpha\">Alpha &middot; open &middot; "
                                    "&#9602;&#9604;&#9606;&#9608;</option>") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "<option value=\"&lt;b&gt;&amp;&quot;&#39;\">&lt;b&gt;&amp;"
                                    "&quot;&#39; &middot; &#128274; &middot; &#9602;&#9604;"
                                    "&#9606;</option><option value=\"Mid\">Mid &middot; &#128274;"
                                    " &middot; &#9602;&#9604;</option><option value=\"W00\">W00 "
                                    "&middot; &#128274; &middot; &#9602;</option>") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "W12") == NULL);
  ASSERT_TRUE(strstr(http_reply(k), "<option value=\"\">Other network&hellip;</option></select>"
                                    "</label><input name=\"other\" placeholder=\"Network name\""
                                    " maxlength=\"32\" autocapitalize=\"none\" "
                                    "autocomplete=\"off\" hidden>") != NULL);

  /* A refused scan_start() tried again for 5 s, then the list stays. */
  reset_all();
  s_scan_ok = false;
  add_scan("Alpha", -70, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(3000U);
  s_scan_ok = true;
  run(200U);
  ASSERT_EQ(s_scan_starts, 1);
  ASSERT_EQ(s_prov.net_count, 1);

  /* A scan still running is given up after 10 s. */
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  add_scan("Alpha", -70, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(10500U);
  ASSERT_FALSE(s_prov.scan_running);
  ASSERT_EQ(s_prov.net_count, 0);

  /* A port without a scan: an empty list. */
  reset_all();
  s_has_scan = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(s_prov.net_count, 0);
}

/*=======================================================================================
 * V06 HTTP
 *=======================================================================================*/

/* The body after the headers, and its declared Content-Length, agree. */
static bool length_agrees(const char *reply)
{
  const char *cl = strstr(reply, "Content-Length: ");
  const char *body = strstr(reply, "\r\n\r\n");
  unsigned long n = 0UL;

  if ((cl == NULL) || (body == NULL))
  {
    return false;
  }
  n = strtoul(cl + 16, NULL, 10);
  return strlen(body + 4) == n;
}

static void test_V06_http(void)
{
  int k;
  int a;
  int b;
  int c;
  owlink_web_request_t r;
  size_t used;
  char ssid[33];
  char pass[65];

  reset_all();
  add_scan("Alpha", -70, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();

  /* GET /: the page, with its length. */
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\nUser-Agent: x\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "HTTP/1.0 200 OK") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "name=\"ssid\"") != NULL);
  ASSERT_TRUE(length_agrees(http_reply(k)));
  ASSERT_TRUE(s_ns[k].ended);

  /* Another Host, or an unknown path: 302 to the access point. */
  k = http_connect("GET /generate_204 HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "302 Found") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "Location: http://192.168.4.1/\r\n") != NULL);
  k = http_connect("GET /hotspot-detect.html HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "302 Found") != NULL);

  /* No Host: served by its path. */
  k = http_connect("GET / HTTP/1.0\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "200 OK") != NULL);

  /* GET /scan: a scan, 303 to /. */
  a = s_scan_starts;
  k = http_connect("GET /scan HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(200U);
  ASSERT_TRUE(strstr(http_reply(k), "Location: /\r\n") != NULL);
  ASSERT_EQ(s_scan_starts, a + 1);

  /* GET /status before any try. */
  k = http_connect("GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "No network tried yet") != NULL);

  /* The icons browsers ask for: an empty 404 on the access point's host, not the redirect. */
  {
    static const char *const icons[] = {
        "GET /favicon.ico HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",
        "GET /favicon.ico?v=2 HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",
        "GET /apple-touch-icon.png HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",
        "GET /apple-touch-icon-precomposed.png HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",
    };
    size_t j;

    for (j = 0U; j < (sizeof(icons) / sizeof(icons[0])); j++)
    {
      k = http_connect(icons[j]);
      run(100U);
      ASSERT_STR(http_reply(k), "HTTP/1.0 404 Not Found\r\nConnection: close\r\n"
                                "Content-Length: 0\r\n\r\n");
    }
  }
  k = http_connect("GET /favicon.ico HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "302 Found") != NULL);
  k = http_connect("POST /favicon.ico HTTP/1.1\r\nHost: 192.168.4.1\r\nContent-Length: 0\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "302 Found") != NULL);
  k = http_connect("GET /favicon.icon HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "302 Found") != NULL);

  /* A request split over reads, 3 connections at once, a response in pieces. */
  s_send_limit = 137U;
  a = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  b = http_connect("GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  c = http_connect("GET /x HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(2000U);
  ASSERT_TRUE(length_agrees(http_reply(a)));
  ASSERT_TRUE(length_agrees(http_reply(b)));
  ASSERT_TRUE(strstr(http_reply(c), "302") != NULL);
  s_send_limit = 0U;

  /* A body over 512 bytes: 400. A line over 256: 400. */
  {
    static char big[700];

    (void)memset(big, 'a', 600U);
    big[600] = '\0';
    k = http_save(big);
    run(100U);
    ASSERT_TRUE(strstr(http_reply(k), "400 Bad Request") != NULL);
    (void)memset(big, 'b', 300U);
    (void)memcpy(big, "GET /", 5U);
    (void)memcpy(&big[300], " HTTP/1.1\r\n\r\n", 14U);
    k = http_connect(big);
    run(100U);
    ASSERT_TRUE(strstr(http_reply(k), "400 Bad Request") != NULL);
  }

  /* Too slow: 400 after 5 s. */
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.");
  run(4800U);
  ASSERT_EQ(s_ns[k].tx_len, 0);
  run(400U);
  ASSERT_TRUE(strstr(http_reply(k), "400") != NULL);

  /* A form with + and escapes; a bad escape and %00 refused; an over-long field refused. */
  k = http_save("ssid=bad%2&password=x");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "malformed") != NULL);
  k = http_save("ssid=a%00b&password=x");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "malformed") != NULL);
  k = http_save("ssid=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa&password=x");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "too long") != NULL);
  k = http_save("password=x");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "no network name") != NULL);

  /* The decoder on its own. */
  {
    const char *body = "ssid=My+Net%21&password=p%26w&other=1";

    ASSERT_EQ(owlink_web_form((const uint8_t *)body, strlen(body), ssid, pass),
              OWLINK_WEB_FORM_OK);
    ASSERT_STR(ssid, "My Net!");
    ASSERT_STR(pass, "p&w");
  }

  /* "other": the typed network, used only when no listed one is chosen. */
  {
    static const struct
    {
      const char *body;
      uint8_t outcome;
      const char *ssid;
    } cases[] = {
        {"ssid=&other=Hidden+Net&password=pw", OWLINK_WEB_FORM_OK, "Hidden Net"},
        {"other=Typed&password=pw", OWLINK_WEB_FORM_OK, "Typed"},
        {"ssid=Alpha&other=Typed", OWLINK_WEB_FORM_OK, "Alpha"},
        {"ssid=Alpha&other=%zz", OWLINK_WEB_FORM_OK, "Alpha"},
        {"ssid=Alpha&other=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", OWLINK_WEB_FORM_OK, "Alpha"},
        {"ssid=&other=%zz", OWLINK_WEB_FORM_BAD, NULL},
        {"ssid=&other=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", OWLINK_WEB_FORM_LONG, NULL},
        {"ssid=&other=&password=pw", OWLINK_WEB_FORM_NO_SSID, NULL},
    };
    size_t j;

    for (j = 0U; j < (sizeof(cases) / sizeof(cases[0])); j++)
    {
      ASSERT_EQ(owlink_web_form((const uint8_t *)cases[j].body, strlen(cases[j].body), ssid,
                                pass),
                cases[j].outcome);
      if (cases[j].ssid != NULL)
      {
        ASSERT_STR(ssid, cases[j].ssid);
      }
    }
  }

  /* With no list, the typed network is the one choice: no dropdown, the name required. */
  {
    owlink_web_page_t pg;
    static uint8_t out[8192];
    size_t total = 0U;
    size_t n;

    (void)memset(&pg, 0, sizeof(pg));
    pg.port = 80U;
    pg.kind = OWLINK_WEB_PAGE_SETUP;
    n = owlink_web_response(&pg, out, sizeof(out) - 1U, 0U, &total);
    out[n] = 0U;
    ASSERT_TRUE(strstr((const char *)out, "<label>Network<input name=\"other\" "
                                          "placeholder=\"Network name\" maxlength=\"32\" "
                                          "autocapitalize=\"none\" autocomplete=\"off\" "
                                          "required></label>") != NULL);
    ASSERT_TRUE(strstr((const char *)out, "<select") == NULL);
  }

  /* The parser on its own: streamed headers, a long header that isn't kept passes, Host with a
   * port. */
  {
    static char req[600];
    uint8_t outcome;

    (void)snprintf(req, sizeof(req),
                   "GET /status?x=1 HTTP/1.1\r\nCookie: %0200d\r\nhOsT:  10.0.0.1:8080 \r\n\r\n",
                   0);
    owlink_web_request_reset(&r);
    outcome = owlink_web_feed(&r, (const uint8_t *)req, 10U, &used);
    ASSERT_EQ(outcome, OWLINK_WEB_REQ_MORE);
    outcome = owlink_web_feed(&r, (const uint8_t *)&req[10], strlen(req) - 10U, &used);
    ASSERT_EQ(outcome, OWLINK_WEB_REQ_DONE);
    ASSERT_STR(r.path, "/status?x=1");
    ASSERT_TRUE(r.has_host);
    ASSERT_STR(r.host, "10.0.0.1:8080");
    ASSERT_EQ(r.method, OWLINK_WEB_GET);
  }

  /* A reset before the response: the slot ended, the next connection served. */
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n");
  s_ns[k].reset = true;
  run(100U);
  ASSERT_TRUE(s_ns[k].ended);
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "200 OK") != NULL);

  /* Host with the test's high port, and the redirect carrying it. */
  reset_all();
  s_http_port = 8080U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1:8080\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "200 OK") != NULL);
  k = http_connect("GET / HTTP/1.1\r\nHost: example.com\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "Location: http://192.168.4.1:8080/\r\n") != NULL);

  /* The status page through a try: trying, then saved with the station's address. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  (void)http_save("ssid=Cafe&password=cafepass1");
  run(200U);
  k = http_connect("GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "Joining <b>Cafe</b>") != NULL);
  /* While trying: fetched again in the background, a plain reload without JavaScript. */
  ASSERT_TRUE(strstr(http_reply(k), "fetch('/status'") != NULL);
  ASSERT_TRUE(strstr(http_reply(k), "<noscript><meta http-equiv=\"refresh\" content=\"2\">"
                                    "</noscript>") != NULL);
  s_slow[0] = NULL;
  run(500U);
  k = http_connect("GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "Connected to <b>Cafe</b> as 192.168.1.50, and saved") !=
              NULL);
  ASSERT_TRUE(strstr(http_reply(k), "<script>") == NULL);
  ASSERT_TRUE(strstr(http_reply(k), "refresh") == NULL);

  /* A typed network (no listed one chosen) tried like a listed one. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  (void)http_save("ssid=&other=Cafe&password=cafepass1");
  step(50U);
  {
    owlink_prov_status_t st;

    ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
    ASSERT_EQ(st.state, OWLINK_PROV_TRYING);
    ASSERT_STR(st.ssid, "Cafe");
  }
}

/*=======================================================================================
 * V07 DNS, V08 DHCP
 *=======================================================================================*/

/* A DNS query for example.com of @p type into @p out: its size. */
static size_t dns_query(uint8_t *out, uint16_t type)
{
  static const uint8_t q[] = {0x12U, 0x34U, 0x01U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U,
                              0x00U, 0x00U, 0x00U, 0x00U, 7U,    'e',   'x',   'a',
                              'm',   'p',   'l',   'e',   3U,    'c',   'o',   'm',
                              0U,    0x00U, 0x01U, 0x00U, 0x01U};

  (void)memcpy(out, q, sizeof(q));
  out[sizeof(q) - 3U] = (uint8_t)type;
  return sizeof(q);
}

static void udp_in(uint16_t service, const uint8_t *data, size_t len)
{
  int q = svc(service);

  (void)memcpy(s_udp_q[q][s_udp_n[q]].data, data, len);
  s_udp_q[q][s_udp_n[q]].len = len;
  s_udp_n[q]++;
}

static void test_V07_dns(void)
{
  uint8_t m[64];
  size_t n;
  int i;

  /* An A query: answered with the access point's address, TTL 60. */
  n = dns_query(m, 1U);
  ASSERT_EQ(owlink_web_dns(m, n, sizeof(m), s_ap_addr), n + 16U);
  ASSERT_EQ(m[2], 0x85); /* response, authoritative, RD kept */
  ASSERT_EQ(m[7], 1);
  ASSERT_EQ(m[n + 9U], 60);
  ASSERT_EQ(m[n + 15U], 1);

  /* AAAA: no record. A response: ignored. A short packet: ignored. */
  n = dns_query(m, 28U);
  ASSERT_EQ(owlink_web_dns(m, n, sizeof(m), s_ap_addr), n);
  ASSERT_EQ(m[7], 0);
  n = dns_query(m, 1U);
  m[2] = 0x81U;
  ASSERT_EQ(owlink_web_dns(m, n, sizeof(m), s_ap_addr), 0);
  ASSERT_EQ(owlink_web_dns(m, 11U, sizeof(m), s_ap_addr), 0);

  /* Through the handler: 4 queries between two polls, all answered; one too big skipped. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_udp_out_n = 0;
  for (i = 0; i < 4; i++)
  {
    n = dns_query(m, 1U);
    udp_in(53U, m, n);
  }
  step(50U);
  ASSERT_EQ(s_udp_out_n, 4);
  ASSERT_EQ(s_udp_out_service[0], 53);
  ASSERT_EQ(s_udp_out_port[0], 5353);
  s_udp_out_n = 0;
  s_udp_q[0][0].len = 620U; /* larger than the handler's buffer */
  s_udp_n[0] = 1;
  n = dns_query(m, 1U);
  udp_in(53U, m, n);
  step(50U);
  ASSERT_EQ(s_udp_out_n, 1);
}

/* A DHCP request of @p type from MAC ...:@p last asking for @p asked (0: none). */
static size_t dhcp_msg(uint8_t *out, uint8_t type, uint8_t last, uint8_t asked)
{
  size_t at = 240U;

  (void)memset(out, 0, 400U);
  out[0] = 1U;
  out[1] = 1U;
  out[2] = 6U;
  out[4] = 0xAAU;
  out[28] = 0x02U;
  out[33] = last;
  out[236] = 99U;
  out[237] = 130U;
  out[238] = 83U;
  out[239] = 99U;
  out[at++] = 53U;
  out[at++] = 1U;
  out[at++] = type;
  if (asked != 0U)
  {
    out[at++] = 50U;
    out[at++] = 4U;
    out[at++] = 192U;
    out[at++] = 168U;
    out[at++] = 4U;
    out[at++] = asked;
  }
  out[at++] = 255U;
  return at;
}

/* Option @p code's first value byte in a reply, or -1. */
static int dhcp_opt(const uint8_t *r, uint8_t code)
{
  size_t at = 240U;
  int v = -1;

  while ((at < 300U) && (r[at] != 255U) && (v < 0))
  {
    if (r[at] == code)
    {
      v = r[at + 2U];
    }
    at += 2U + r[at + 1U];
  }
  return v;
}

static void test_V08_dhcp(void)
{
  owlink_dhcpd_t d;
  uint8_t ip[4] = {192U, 168U, 4U, 1U};
  uint8_t m[400];
  uint8_t r[300];
  size_t n;

  owlink_dhcpd_init(&d, ip);
  n = dhcp_msg(m, 1U, 1U, 0U); /* DISCOVER */
  ASSERT_EQ(owlink_dhcpd_input(&d, m, n, 0U, r, sizeof(r)), 300);
  ASSERT_EQ(r[0], 2);
  ASSERT_EQ(r[19], 16);
  ASSERT_EQ(dhcp_opt(r, 53U), 2);
  ASSERT_EQ(dhcp_opt(r, 3U), 192);
  ASSERT_EQ(dhcp_opt(r, 6U), 192);
  ASSERT_EQ(dhcp_opt(r, 114U), -1);
  n = dhcp_msg(m, 3U, 1U, 16U); /* REQUEST */
  ASSERT_EQ(owlink_dhcpd_input(&d, m, n, 10U, r, sizeof(r)), 300);
  ASSERT_EQ(dhcp_opt(r, 53U), 5);
  n = dhcp_msg(m, 3U, 1U, 17U); /* another address */
  ASSERT_EQ(owlink_dhcpd_input(&d, m, n, 20U, r, sizeof(r)), 300);
  ASSERT_EQ(dhcp_opt(r, 53U), 6);
  n = dhcp_msg(m, 1U, 2U, 0U);
  (void)owlink_dhcpd_input(&d, m, n, 30U, r, sizeof(r));
  ASSERT_EQ(r[19], 17);
  n = dhcp_msg(m, 1U, 3U, 0U);
  (void)owlink_dhcpd_input(&d, m, n, 30U, r, sizeof(r));
  n = dhcp_msg(m, 1U, 4U, 0U);
  (void)owlink_dhcpd_input(&d, m, n, 30U, r, sizeof(r));
  ASSERT_EQ(r[19], 19);
  n = dhcp_msg(m, 1U, 5U, 0U); /* the 5th client */
  ASSERT_EQ(owlink_dhcpd_input(&d, m, n, 40U, r, sizeof(r)), 0);
  n = dhcp_msg(m, 7U, 2U, 0U); /* RELEASE */
  ASSERT_EQ(owlink_dhcpd_input(&d, m, n, 50U, r, sizeof(r)), 0);
  n = dhcp_msg(m, 1U, 5U, 0U);
  ASSERT_EQ(owlink_dhcpd_input(&d, m, n, 60U, r, sizeof(r)), 300);
  ASSERT_EQ(r[19], 17);

  /* Through the handler: answered to the broadcast address. With dhcp false, service 67 is
   * never read. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_udp_out_n = 0;
  n = dhcp_msg(m, 1U, 9U, 0U);
  udp_in(67U, m, n);
  step(50U);
  ASSERT_EQ(s_udp_out_n, 1);
  ASSERT_EQ(s_udp_out_to[0][0], 255);
  ASSERT_EQ(s_udp_out_port[0], 68);
  reset_all();
  s_pport.dhcp = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_FALSE(s_open_dhcp);
  ASSERT_EQ(s_udp_recv_67, 0);
}

/*=======================================================================================
 * V09 Improv
 *=======================================================================================*/

static void test_V09_improv(void)
{
  owlink_improv_parser_t p;
  uint8_t pkt[300];
  size_t n;
  size_t i;
  int k;
  uint8_t outcome;
  char rssi[8];

  /* The parser: log text and newlines around a packet; a bad checksum. */
  owlink_improv_reset(&p);
  n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, NULL, 0U);
  {
    const char *log = "I (123) wifi: IMPRO\n";

    for (i = 0U; log[i] != '\0'; i++)
    {
      ASSERT_EQ(owlink_improv_feed(&p, (uint8_t)log[i]), OWLINK_IMPROV_IN_MORE);
    }
  }
  outcome = OWLINK_IMPROV_IN_MORE;
  for (i = 0U; i < n; i++)
  {
    outcome = owlink_improv_feed(&p, pkt[i]);
  }
  ASSERT_EQ(outcome, OWLINK_IMPROV_IN_PACKET);
  pkt[n - 1U] ^= 0x55U;
  for (i = 0U; i < n; i++)
  {
    outcome = owlink_improv_feed(&p, pkt[i]);
  }
  ASSERT_EQ(outcome, OWLINK_IMPROV_IN_BAD);

  /* 0x0A, 0x0D and 0x03 inside a packet: a 10-byte SSID. */
  {
    uint8_t data[40] = {10U, 'a', '\n', 'b', '\r', 0x03U, 'c', 'd', 'e', 'f', 'g', 0U};
    uint8_t cmd = 0U;
    const uint8_t *d = NULL;
    uint8_t len = 0U;
    char s[33];
    char w[65];

    n = improv_cmd(pkt, OWLINK_IMPROV_CMD_WIFI, data, 12U);
    owlink_improv_reset(&p);
    for (i = 0U; i < n; i++)
    {
      outcome = owlink_improv_feed(&p, pkt[i]);
    }
    ASSERT_EQ(outcome, OWLINK_IMPROV_IN_PACKET);
    ASSERT_TRUE(owlink_improv_rpc(&p, &cmd, &d, &len));
    ASSERT_EQ(cmd, OWLINK_IMPROV_CMD_WIFI);
    ASSERT_TRUE(owlink_improv_wifi(d, len, s, w));
    ASSERT_EQ(strlen(s), 10U);
    ASSERT_EQ(s[1], '\n');
    ASSERT_STR(w, "");
    data[0] = 12U; /* lengths that don't fit */
    ASSERT_FALSE(owlink_improv_wifi(data, 12U, s, w));
    data[0] = 10U; /* a NUL inside */
    data[3] = 0U;
    ASSERT_FALSE(owlink_improv_wifi(data, 12U, s, w));
  }

  /* The RSSI's text. */
  owlink_improv_rssi(rssi, -9);
  ASSERT_STR(rssi, "-09");
  owlink_improv_rssi(rssi, -50);
  ASSERT_STR(rssi, "-50");
  owlink_improv_rssi(rssi, -100);
  ASSERT_STR(rssi, "-100");
  owlink_improv_rssi(rssi, 5);
  ASSERT_STR(rssi, "005");

  /* Through the handler: device info, current state, an unknown command, a bad packet. */
  reset_all();
  s_pcfg.url = "http://x.local";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  ser_in((const uint8_t *)"noise\r\n", 7U);
  improv_simple(OWLINK_IMPROV_CMD_STATE);
  improv_simple(0x42U);
  n = improv_cmd(pkt, OWLINK_IMPROV_CMD_STATE, NULL, 0U);
  pkt[n - 1U] ^= 1U;
  ser_in(pkt, n);
  run(1000U);
  parse_out();
  ASSERT_EQ(s_pk_bad, 0);
  ASSERT_TRUE(pk_is(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_NONE));
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));
  ASSERT_TRUE(memcmp(&s_pk_data[1][2], "\x0cOpenWiFiLink\x06" "0.15.0\x08TESTCHIP", 29U) == 0);
  ASSERT_TRUE(pk_is(2, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_NONE));
  ASSERT_TRUE(pk_is(3, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_PROVISIONED));
  ASSERT_TRUE(pk_is(4, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_STATE));
  ASSERT_TRUE(pk_is(5, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_NONE));
  ASSERT_TRUE(pk_is(6, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNKNOWN));
  ASSERT_TRUE(pk_is(7, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_INVALID));
  for (k = 0; k < s_pk_n; k++)
  {
    ASSERT_TRUE(s_pk_len[k] != 10U); /* the browser client drops a length byte of 10 */
  }

  /* A try through Improv: error 0x00, Provisioning, Provisioned, the result with the url. */
  s_ser_out_len = 0U;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(300U);
  improv_wifi("Cafe", "cafepass1");
  run(1000U);
  parse_out();
  k = pk_find(0, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_PROVISIONING);
  ASSERT_TRUE(k >= 0);
  k = pk_find(k, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_PROVISIONED);
  ASSERT_TRUE(k >= 0);
  k = pk_find(k, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_WIFI);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_EQ(s_pk_data[k][1], 15);
    ASSERT_TRUE(memcmp(&s_pk_data[k][3], "http://x.local", 14U) == 0);
  }

  /* 0x04 in ACTIVE waits for its scan; one result per network, then the empty one, one packet
   * a poll. */
  reset_all();
  add_scan("Alpha", -9, true);
  add_scan("B", -60, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_ser_out_len = 0U;
  s_scan_result = OWLINK_SCAN_RUNNING;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(200U);
  parse_out();
  ASSERT_EQ(s_pk_n, 1); /* error 0x00 only, the scan running */
  s_scan_result = OWLINK_SCAN_DONE;
  k = s_ser_writes;
  run(400U);
  parse_out();
  ASSERT_EQ(s_pk_n, 4);
  ASSERT_TRUE(s_ser_writes - k == 3);
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN));
  ASSERT_TRUE(memcmp(&s_pk_data[1][2], "\x05" "Alpha\x03-09\x02NO", 13U) == 0);
  ASSERT_TRUE(memcmp(&s_pk_data[2][2], "\x01" "B\x03-60\x03YES", 10U) == 0);
  ASSERT_EQ(s_pk_len[3], 2);

  /* A write that refuses: the packet sent whole later; refusing for 2 s drops the reply. */
  s_ser_out_len = 0U;
  s_ser_refuse = true;
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  run(1000U);
  s_ser_refuse = false;
  run(200U);
  parse_out();
  ASSERT_TRUE(pk_is(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_NONE));
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));
  s_ser_out_len = 0U;
  s_ser_refuse = true;
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  run(2500U);
  s_ser_refuse = false;
  run(500U);
  parse_out();
  ASSERT_EQ(s_pk_n, 0);
  improv_simple(OWLINK_IMPROV_CMD_STATE);
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_STATE, OWLINK_IMPROV_STATE_READY));

  /* Input fed through owlink_prov_improv_input() (no read()). */
  reset_all();
  s_serial.read = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, NULL, 0U);
  ASSERT_EQ(owlink_prov_improv_input(&s_prov, pkt, n), OWLINK_OK);
  run(200U);
  parse_out();
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));

  /* improv off: nothing read, nothing written. */
  reset_all();
  s_pcfg.improv = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  run(300U);
  ASSERT_EQ(s_ser_out_len, 0U);

  /* A busy refusal: a second network during a try. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  s_ser_out_len = 0U;
  improv_wifi("Bar", "barpass12");
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_OTHER) >= 0);
  ASSERT_TRUE(s_ser_max_write <= 211U);

  /* Busy in LINGER too. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_LINGER);
  s_ser_out_len = 0U;
  improv_wifi("Bar", "barpass12");
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_OTHER) >= 0);
  ASSERT_EQ(prov_state(), OWLINK_PROV_LINGER);

  /* Five commands at once: each waits for the reply before it, so none is lost (the queue
   * holds 8 entries). */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_ser_out_len = 0U;
  for (k = 0; k < 5; k++)
  {
    improv_simple(OWLINK_IMPROV_CMD_INFO);
  }
  run(1000U);
  parse_out();
  ASSERT_EQ(s_pk_n, 10);

  /* A match broken by an "I" starts over on it; a bad type byte starts over too, so the packet
   * right after either is read. */
  s_ser_out_len = 0U;
  ser_in((const uint8_t *)"IMP", 3U);
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));
  s_ser_out_len = 0U;
  ser_in((const uint8_t *)"IMPROV\x01\x07", 8U);
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));
}

/*=======================================================================================
 * V10 results and refusals
 *=======================================================================================*/

static void test_V10_results(void)
{
  owlink_prov_status_t st;
  owlink_prov_t q;
  uint8_t b = 0U;

  /* The defaults. */
  {
    owlink_prov_config_t d;

    ASSERT_EQ(owlink_prov_config_defaults(&d), OWLINK_OK);
    ASSERT_TRUE(d.web && d.improv && d.start_on_give_back);
    ASSERT_TRUE((d.ap_ssid == NULL) && (d.ap_password == NULL) && (d.url == NULL));
    ASSERT_EQ(d.ap_channel, 0);
    ASSERT_EQ(d.cant_connect_ms, 0);
    ASSERT_EQ(d.timeout_ms, 0);
    ASSERT_EQ(d.try_timeout_ms, 30000);
    ASSERT_EQ(d.ap_linger_ms, 15000);
    ASSERT_EQ(d.poll_period_ms, 50);
  }

  /* NULL and not initialised. */
  ASSERT_EQ(owlink_prov_config_defaults(NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_prov_init(NULL, &s_setup), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_prov_init(&q, NULL), OWLINK_ERR_NULL);
  (void)memset(&q, 0, sizeof(q));
  ASSERT_EQ(owlink_prov_start(&q), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_prov_stop(&q), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_prov_improv_input(&q, &b, 1U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_prov_improv_input(&q, NULL, 1U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_prov_set_event_cb(&q, ev_cb, NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_prov_get_status(&q, &st), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_prov_get_status(&q, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_prov_poll(&q), 1000);
  ASSERT_EQ(owlink_prov_start(NULL), OWLINK_ERR_NULL);

  /* Init's order: NULL, then the port's functions, then the manager's state, then values. */
  reset_all();
  s_pport.ap_stop = NULL;
  s_pcfg.poll_period_ms = 1U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_PORT);
  s_pport.ap_stop = pp_ap_stop;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  s_pcfg.poll_period_ms = 50U;
  s_pcfg.web = false;
  s_pport.ap_stop = NULL; /* not needed without the page */
  reset_all();
  s_pcfg.web = false;
  s_pport.ap_stop = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_net.udp_send = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_PORT);
  reset_all();
  s_pport.chip = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_PORT);

  /* The manager's state: an initialised one with count 0, an uninitialised one with a list. */
  reset_all();
  s_port = mgr_port();
  ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &s_port, &s_cfg, s_home, NULL, 1U), OWLINK_OK);
  (void)memset(&s_setup, 0, sizeof(s_setup));
  s_setup.m = &s_mgr;
  s_setup.port = &s_port;
  s_setup.prov_port = &s_pport;
  s_setup.serial = &s_serial;
  s_setup.cfg = &s_pcfg;
  ASSERT_EQ(owlink_prov_init(&s_prov, &s_setup), OWLINK_ERR_CONFIG);
  reset_all();
  s_port = mgr_port();
  (void)memset(&s_setup, 0, sizeof(s_setup));
  s_setup.m = &s_mgr;
  s_setup.port = &s_port;
  s_setup.prov_port = &s_pport;
  s_setup.networks = s_home;
  s_setup.count = 1U;
  s_setup.cfg = &s_pcfg;
  s_setup.serial = &s_serial;
  ASSERT_EQ(owlink_prov_init(&s_prov, &s_setup), OWLINK_ERR_CONFIG);
  s_setup.networks = NULL;
  ASSERT_EQ(owlink_prov_init(&s_prov, &s_setup), OWLINK_ERR_NULL);

  /* A lock that refuses the status read at init: ERR_LOCK, nothing set up. */
  reset_all();
  s_port = mgr_port();
  ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &s_port, &s_cfg, s_home, NULL, 1U), OWLINK_OK);
  ASSERT_EQ(owlink_set_lock(&s_mgr, mp_lock, NULL), OWLINK_OK);
  s_setup.m = &s_mgr;
  s_setup.networks = s_home;
  s_setup.count = 1U;
  s_in_prov = true;
  s_take_no = 0;
  s_refuse_mask = 0x2U;
  ASSERT_EQ(owlink_prov_init(&s_prov, &s_setup), OWLINK_ERR_LOCK);
  s_in_prov = false;
  s_refuse_mask = 0U;
  ASSERT_FALSE(s_prov.initialised);

  /* The values. */
  reset_all();
  s_pcfg.cant_connect_ms = 10000U; /* without timeout_ms */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  s_pcfg.timeout_ms = 30000U; /* without ap_password */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  s_pcfg.ap_password = "setup-1234";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.ap_password = "short";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.url = "1234567"; /* 7 bytes: a length byte of 10 */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  s_pcfg.url = "123456";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.url = "12345678";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pport.chip = "AB"; /* device info: 2 + 4 + "AB" + "C" + "" + "D" = 10 */
  s_pcfg.firmware_name = "C";
  s_pcfg.firmware_version = "";
  s_pcfg.device_name = "D";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  s_pcfg.device_name = ""; /* 9 */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  s_pcfg.device_name = "DE"; /* 11 */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.try_timeout_ms = 4999U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  s_pcfg.try_timeout_ms = 5000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.timeout_ms = 29999U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_linger_ms = 60001U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.poll_period_ms = 1001U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_channel = 14U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);

  /* An open network on a port that can't join one: refused (Improv's error 0x03). */
  reset_all();
  s_no_open = true;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Open", "");
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_UNABLE) >= 0);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_TRYING), -1);

  /* The two candidate buffers in turn. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(s_prov.cand_cur, 0);
  improv_wifi("Bar", "barpass12");
  run(500U);
  ASSERT_EQ(s_prov.cand_cur, 1);
  ASSERT_STR(s_joined, "Bar");

  /* A lock refusing the session's stop: retried at the next poll; requests_owed counts. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  s_refuse_mask = 0xFFFFFFFEUL;
  step(50U);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 2);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  s_refuse_mask = 0U;
  run(300U);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 0);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);

  /* With start_on_give_back false the give-back starts nothing. */
  reset_all();
  s_pcfg.start_on_give_back = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(500U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
}

/*=======================================================================================
 * V11 the ring
 *=======================================================================================*/

static void test_V11_ring(void)
{
  owlink_ring_t r;
  uint8_t store[8];
  uint8_t out[16];
  uint8_t data[16] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U};
  uint32_t i;

  ASSERT_EQ(owlink_ring_init(NULL, store, 8U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_ring_init(&r, NULL, 8U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_ring_init(&r, store, 6U), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_ring_init(&r, store, 1U), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_ring_init(&r, store, 8U), OWLINK_OK);
  ASSERT_EQ(owlink_ring_free(&r), 8U);
  ASSERT_TRUE(owlink_ring_put(&r, data, 5U));
  ASSERT_FALSE(owlink_ring_put(&r, data, 4U)); /* all or nothing */
  ASSERT_EQ(owlink_ring_used(&r), 5U);
  ASSERT_EQ(owlink_ring_get(&r, out, 3U), 3U);
  ASSERT_EQ(out[2], 3);
  ASSERT_TRUE(owlink_ring_put(&r, &data[5], 5U)); /* across the wrap */
  ASSERT_EQ(owlink_ring_free(&r), 1U);
  ASSERT_EQ(owlink_ring_get(&r, out, 16U), 7U);
  for (i = 0U; i < 7U; i++)
  {
    ASSERT_EQ(out[i], i + 4U);
  }
  ASSERT_EQ(owlink_ring_get(&r, out, 16U), 0U);
  ASSERT_TRUE(owlink_ring_put(&r, data, 8U)); /* full */
  ASSERT_EQ(owlink_ring_free(&r), 0U);
  ASSERT_FALSE(owlink_ring_put(&r, data, 1U));
  ASSERT_TRUE(owlink_ring_put(&r, data, 0U));
}

/*=======================================================================================
 * V01 to V10, continued: the remaining cases
 *=======================================================================================*/

static void test_V01b_sessions(void)
{
  int k;

  /* A stop in STOPPING: STOPPED right after STARTED; the networks back once the lock lets. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_refuse_mask = 0xFFFFFFFEUL;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(200U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ev_n, 2);
  ASSERT_EQ(s_ev[0].id, OWLINK_PROV_EVENT_STARTED);
  ASSERT_EQ(s_ev[1].id, OWLINK_PROV_EVENT_STOPPED);
  s_refuse_mask = 0U;
  run(500U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_ap_starts, 0);

  /* timeout_ms reached during a try: as a stop (FAILED with ABANDONED, then STOPPED). */
  reset_all();
  s_slow[0] = "Cafe";
  s_pcfg.timeout_ms = 30000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(28500U);
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  k = s_ev_n;
  run(1500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(s_ev[k].id, OWLINK_PROV_EVENT_FAILED);
  ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_ABANDONED);
  ASSERT_EQ(s_ev[k + 1].id, OWLINK_PROV_EVENT_STOPPED);

  /* Improv input given from the handler's own STARTED event: answered. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_input_in_cb = true;
  s_ser_out_len = 0U;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO) >= 0);

  /* A deferred switch dropped by a new session: its give-back is the handler's list. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_TRUE(s_prov.switch_pending);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_FALSE(s_prov.switch_pending);
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(1000U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Cafe");

  /* ...and by a new try. */
  reset_all();
  s_slow[0] = "Bar";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_TRUE(s_prov.switch_pending);
  improv_wifi("Bar", "barpass12");
  run(300U);
  ASSERT_FALSE(s_prov.switch_pending);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);

  /* The poll's wait: 0 for a start from the STOPPED event and for a packet to write (also a
   * command left behind a finished reply); poll_period_ms while a refused packet waits (in OFF
   * too) and in TRYING; a partial packet never 0. */
  reset_all();
  s_pcfg.poll_period_ms = 100U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_start_in_cb = true;
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(s_last_wait, 0);
  run(500U);
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  step(50U);
  ASSERT_EQ(s_last_wait, 0);
  step(0U);
  ASSERT_EQ(s_last_wait, 100);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(500U);
  ASSERT_EQ(s_last_wait, 250);
  s_ser_refuse = true;
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  step(50U);
  ASSERT_EQ(s_last_wait, 100);
  s_ser_refuse = false;
  run(300U);
  {
    uint8_t pkt[20];
    size_t n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, NULL, 0U);

    ser_in(pkt, n - 3U);
    step(50U);
    ASSERT_EQ(s_last_wait, 250);
    ser_in(&pkt[n - 3U], 3U);
    step(50U);
    ASSERT_EQ(s_last_wait, 0);
  }
  run(300U);
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  step(50U);
  ASSERT_EQ(s_last_wait, 0);
  step(0U);
  ASSERT_EQ(s_last_wait, 0);
  step(0U);
  ASSERT_EQ(s_last_wait, 0);
  step(0U);
  ASSERT_EQ(s_last_wait, 250);
  parse_out();
  ASSERT_EQ(s_pk_n, 4);
  s_slow[0] = "Cafe";
  improv_wifi("Cafe", "cafepass1");
  run(400U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  ASSERT_EQ(s_last_wait, 100);

  /* A start during an Improv try outside a session: kept, then carried out when it ends; a
   * stop cancels a kept one. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(200U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_STARTED), -1);
  s_slow[0] = NULL;
  run(300U);
  k = ev_find(0, OWLINK_PROV_EVENT_SAVED);
  ASSERT_TRUE(k >= 0);
  ASSERT_TRUE(ev_find(k, OWLINK_PROV_EVENT_STARTED) > k);
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  step(50U);
  s_slow[0] = NULL;
  run(500U);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_STARTED), -1);

  /* cant_connect_ms with the manager connected all along: no session. */
  reset_all();
  s_pcfg.cant_connect_ms = 10000U;
  s_pcfg.timeout_ms = 30000U;
  s_pcfg.ap_password = "setup-1234";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(15000U);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_STARTED), -1);

  /* An Improv try that joins while the access point is retried: the session ends at once. */
  reset_all();
  s_ap_ok = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(1000U);
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_EQ(s_ev[s_ev_n - 1].id, OWLINK_PROV_EVENT_STOPPED);
  ASSERT_EQ(s_ev[s_ev_n - 1].result, OWLINK_OK);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_FAILED), -1);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Cafe");
}

static void test_V02b_joins(void)
{
  owlink_store_backend_t b = store_backend();
  owlink_bssid_t pins[2];
  int k;

  /* The stored pins kept with their networks, the candidate's none. */
  reset_all();
  (void)memset(pins, 0, sizeof(pins));
  pins[1].addr[0] = 0x02U;
  pins[1].addr[5] = 0x77U;
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, s_home, pins, 2U, NULL), OWLINK_OK);
  ASSERT_EQ(prov_setup(2U, false), OWLINK_OK);
  s_prov.store = &s_store;
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
  ASSERT_EQ(s_check.count, 3);
  ASSERT_STR(s_check.networks[0].ssid, "Cafe");
  ASSERT_EQ(s_check.bssids[0].addr[5], 0);
  ASSERT_EQ(s_check.bssids[1].addr[5], 0);
  ASSERT_STR(s_check.networks[2].ssid, "Office");
  ASSERT_EQ(s_check.bssids[2].addr[5], 0x77);

  /* An application's erase between tries: the next merge sees nothing stored. */
  run(31000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
  to_active();
  improv_wifi("Bar", "barpass12");
  run(600U);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
  ASSERT_EQ(s_check.count, 1);
  ASSERT_STR(s_check.networks[0].ssid, "Bar");

  /* Saved, but the reload after it fails: SAVED, the candidate alone, the store still open. */
  reset_all();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, s_home, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(prov_setup(1U, false), OWLINK_OK);
  s_prov.store = &s_store;
  run(200U);
  to_active();
  s_fail_read_after_write = true;
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  k = ev_find(0, OWLINK_PROV_EVENT_SAVED);
  ASSERT_TRUE(k >= 0);
  ASSERT_FALSE(s_header_fail); /* the reload's read did fail */
  ASSERT_TRUE(s_store.opened);
  ASSERT_EQ(s_prov.own.count, 1);
  ASSERT_STR(s_prov.own.networks[0].ssid, "Cafe");
  ASSERT_EQ(owlink_store_reload(&s_store, &s_check), OWLINK_OK);
  ASSERT_EQ(s_check.count, 2);

  /* The application's open had failed: ERR_NOT_INIT, nothing saved. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, false), OWLINK_OK);
  (void)memset(&s_store, 0, sizeof(s_store));
  s_prov.store = &s_store;
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  k = ev_find(0, OWLINK_PROV_EVENT_CONNECTED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_FALSE(s_ev[k].saved);
    ASSERT_EQ(s_ev[k].result, OWLINK_ERR_NOT_INIT);
  }
}

static void test_V03b_fails(void)
{
  int k;

  /* An Improv try right after another joined (the switch still pending): read on its own
   * candidate; the handler's list given back. */
  reset_all();
  s_bad[0] = "Bar";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_TRUE(s_prov.switch_pending);
  k = s_ev_n;
  improv_wifi("Bar", "barpass12");
  run(500U);
  k = ev_find(k, OWLINK_PROV_EVENT_FAILED);
  ASSERT_TRUE(k >= 0);
  if (k >= 0)
  {
    ASSERT_STR(s_ev_ssid[k], "Bar");
    ASSERT_EQ(s_ev[k].fail, OWLINK_PROV_FAIL_JOIN);
  }
  run(1000U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);
  ASSERT_STR(s_joined, "Cafe");
}

static void test_V04b_access_point(void)
{
  int k;
  int c;

  /* The final page's wait: 5 s at the latest; a connection meanwhile gets another slot. */
  reset_all();
  s_pport.ap_with_sta = false;
  s_ended_delay = 100000;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  k = http_save("ssid=Cafe&password=cafepass1");
  run(4700U);
  ASSERT_EQ(s_ap_stops, 0);
  c = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  ASSERT_TRUE((c >= 0) && (c != k));
  step(50U);
  ASSERT_TRUE(strstr(http_reply(c), "200 OK") != NULL);
  run(400U);
  ASSERT_EQ(s_ap_stops, 1);
  ASSERT_EQ(s_closes, 1);

  /* A client's reset after end(): ended() reads 1, the access point goes at once. */
  reset_all();
  s_pport.ap_with_sta = false;
  s_ended_delay = 100000;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  k = http_save("ssid=Cafe&password=cafepass1");
  run(300U);
  ASSERT_EQ(s_ap_stops, 0);
  s_ns[k].ended_after = 0;
  run(100U);
  ASSERT_EQ(s_ap_stops, 1);

  /* A refused ap_start() is undone with ap_stop() too. */
  reset_all();
  s_ap_ok = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(300U);
  ASSERT_TRUE(s_ap_starts >= 1);
  ASSERT_EQ(s_ap_stops, s_ap_starts);
}

static void test_V05b_scan(void)
{
  int k;
  int a;

  /* None while STOPPING. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_refuse_mask = 0xFFFFFFFEUL;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  ASSERT_EQ(s_scan_starts, 0);
  s_refuse_mask = 0U;
  run(300U);
  ASSERT_EQ(s_scan_starts, 1);

  /* The copy waits while a GET / response is sent, then is made. */
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  add_scan("Alpha", -50, false);
  s_pcfg.ap_channel = 6U; /* no wait for the scan: it runs with the page up */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(s_prov.net_count, 0);
  s_send_limit = 100U;
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  step(50U);
  ASSERT_FALSE(s_ns[k].ended);
  s_scan_result = OWLINK_SCAN_DONE;
  step(50U);
  ASSERT_EQ(s_prov.net_count, 0);
  ASSERT_TRUE(s_prov.scan_copy);
  run(3000U);
  ASSERT_TRUE(s_ns[k].ended);
  ASSERT_TRUE(length_agrees(http_reply(k)));
  ASSERT_TRUE(strstr(http_reply(k), "Alpha") == NULL);
  ASSERT_EQ(s_prov.net_count, 1);
  s_send_limit = 0U;

  /* The copy waits while a 0x04 reply is queued (its packets refused), then is made. */
  reset_all();
  add_scan("Alpha", -50, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(s_prov.net_count, 1);
  s_ser_refuse = true;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(300U);
  add_scan("Beta", -60, false);
  (void)http_connect("GET /scan HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(300U);
  ASSERT_EQ(s_prov.net_count, 1);
  ASSERT_TRUE(s_prov.scan_copy);
  s_ser_refuse = false;
  s_ser_out_len = 0U;
  run(300U);
  ASSERT_EQ(s_prov.net_count, 2);
  parse_out();
  ASSERT_EQ(s_pk_n, 3); /* error 0x00, Alpha, the end */
  ASSERT_TRUE(memcmp(&s_pk_data[1][3], "Alpha", 5U) == 0);

  /* A pending copy dropped when a try starts; no scan during a try. */
  reset_all();
  add_scan("Alpha", -50, false);
  s_slow[0] = "Cafe";
  s_scan_result = OWLINK_SCAN_RUNNING;
  s_pcfg.ap_channel = 6U; /* no wait for the scan: it runs with the page up */
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_send_limit = 100U;
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  step(50U);
  s_scan_result = OWLINK_SCAN_DONE;
  step(50U);
  ASSERT_TRUE(s_prov.scan_copy);
  improv_wifi("Cafe", "cafepass1");
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  ASSERT_FALSE(s_prov.scan_copy);
  run(3000U);
  ASSERT_TRUE(s_ns[k].ended);
  ASSERT_EQ(s_prov.net_count, 0);
  s_send_limit = 0U;
  a = s_scan_starts;
  (void)http_connect("GET /scan HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(300U);
  ASSERT_EQ(s_scan_starts, a);
  s_slow[0] = NULL;
  s_bad[0] = "Cafe"; /* the try fails: ACTIVE again, and still no scan */
  run(1000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_EQ(s_scan_starts, a);
}

static void test_V06b_http(void)
{
  int c[3];
  int k;
  int i;

  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();

  /* 3 connections reset before their response, then a fourth served. */
  for (i = 0; i < 3; i++)
  {
    c[i] = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n");
    ASSERT_TRUE(c[i] >= 0);
    s_ns[c[i]].reset = true;
  }
  run(100U);
  for (i = 0; i < 3; i++)
  {
    ASSERT_TRUE(s_ns[c[i]].ended);
    ASSERT_FALSE(s_ns[c[i]].busy);
  }
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "200 OK") != NULL);

  /* A route with a query: served by its path. */
  k = http_connect("GET /status?r=1 HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "No network tried yet") != NULL);

  /* A response the client never takes: dropped (ended) after 5 s. */
  k = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  s_ns[k].stall = true;
  run(4800U);
  ASSERT_FALSE(s_ns[k].ended);
  run(400U);
  ASSERT_TRUE(s_ns[k].ended);

  /* No Host on an unknown path: the 302. */
  k = http_connect("GET /nowhere HTTP/1.0\r\n\r\n");
  run(100U);
  ASSERT_TRUE(strstr(http_reply(k), "302 Found") != NULL);

  /* close() and open() with 3 connections open, then 3 new ones served. */
  for (i = 0; i < 3; i++)
  {
    c[i] = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n");
    ASSERT_TRUE(c[i] >= 0);
  }
  run(100U);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(300U);
  to_active();
  for (i = 0; i < 3; i++)
  {
    c[i] = http_connect("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
    ASSERT_TRUE(c[i] >= 0);
  }
  run(100U);
  for (i = 0; (i < 3) && (c[i] >= 0); i++)
  {
    ASSERT_TRUE(strstr(http_reply(c[i]), "200 OK") != NULL);
  }

  /* /status taken in pieces while the try's outcome changes: its length still agrees. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  (void)http_save("ssid=Cafe&password=cafepass1");
  run(200U);
  s_send_limit = 60U;
  k = http_connect("GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n");
  step(50U);
  s_slow[0] = NULL;
  run(4000U); /* one 60-byte piece a poll */
  ASSERT_TRUE(length_agrees(http_reply(k)));
  ASSERT_TRUE(strstr(http_reply(k), "Joining <b>Cafe</b>") != NULL);
  s_send_limit = 0U;
}

/* The loop sleeping the smaller wait; a 0x02 arriving @p offset ms from now: the time until
 * its state packet is written. */
static uint32_t improv_latency(uint32_t offset, bool feed)
{
  uint32_t t_cmd = s_clock + offset;
  uint32_t seen = 0U;
  bool fed = false;
  uint8_t pkt[20];
  size_t n = improv_cmd(pkt, OWLINK_IMPROV_CMD_STATE, NULL, 0U);
  int i;
  int k;

  s_ser_out_len = 0U;
  for (i = 0; (i < 2000) && (seen == 0U); i++)
  {
    uint32_t w1;
    uint32_t w2;

    if (!fed && (s_clock >= t_cmd))
    {
      fed = true;
      if (feed)
      {
        ASSERT_EQ(owlink_prov_improv_input(&s_prov, pkt, n), OWLINK_OK);
      }
      else
      {
        ser_in(pkt, n);
      }
    }
    w1 = owlink_poll(&s_mgr);
    s_take_no = 0;
    s_in_prov = true;
    w2 = owlink_prov_poll(&s_prov);
    s_in_prov = false;
    parse_out();
    for (k = 0; (k < s_pk_n) && fed; k++)
    {
      if (s_pk_type[k] == OWLINK_IMPROV_TYPE_STATE)
      {
        seen = s_clock;
      }
    }
    s_clock += (w1 < w2) ? w1 : w2;
  }
  return (seen >= t_cmd) ? (seen - t_cmd) : 999999U;
}

static void test_V09b_improv(void)
{
  static const char s48[] = "0123456789abcdef0123456789abcdef0123456789abcdef";
  uint8_t pkt[300];
  size_t n;
  int k;
  int i;
  int scans;

  /* 0x04 in ACTIVE: scan_start() refusing for 5 s, then answered from the list as it is. */
  reset_all();
  s_scan_ok = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(6000U);
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(4500U);
  parse_out();
  ASSERT_EQ(s_pk_n, 1);
  run(1000U);
  parse_out();
  ASSERT_EQ(s_pk_n, 2);
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN));
  ASSERT_EQ(s_pk_len[1], 2);

  /* The scan failing: answered at once from the list as it was. */
  reset_all();
  add_scan("Alpha", -50, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_scan_result = OWLINK_SCAN_FAILED;
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(300U);
  parse_out();
  ASSERT_EQ(s_pk_n, 3);

  /* A scan that never ends: answered after 10 s. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_scan_result = OWLINK_SCAN_RUNNING;
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(9500U);
  parse_out();
  ASSERT_EQ(s_pk_n, 1);
  run(1000U);
  parse_out();
  ASSERT_EQ(s_pk_n, 2);

  /* A try starting, and the session ending, answer a waiting 0x04; a second 0x04 shares it. */
  reset_all();
  s_slow[0] = "Cafe";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_scan_result = OWLINK_SCAN_RUNNING;
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(300U);
  improv_wifi("Cafe", "cafepass1");
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN) >= 0);
  reset_all();
  add_scan("Alpha", -50, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_scan_result = OWLINK_SCAN_RUNNING;
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(200U);
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(200U);
  s_scan_result = OWLINK_SCAN_DONE;
  run(500U);
  parse_out();
  scans = 0;
  for (k = 0; k < s_pk_n; k++)
  {
    scans += pk_is(k, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN) ? 1 : 0;
  }
  ASSERT_EQ(scans, 2); /* Alpha and the end, once */
  ASSERT_EQ(s_pk_n, 4);
  s_scan_result = OWLINK_SCAN_RUNNING;
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(300U);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN) >= 0);

  /* 0x04 in LINGER: this session's list at once, no scan. */
  reset_all();
  add_scan("Alpha", -50, false);
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_LINGER);
  k = s_scan_starts;
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(300U);
  parse_out();
  ASSERT_EQ(s_pk_n, 3);
  ASSERT_EQ(s_scan_starts, k);

  /* 16 networks: 17 results over 17 polls, one packet a poll. */
  reset_all();
  for (i = 0; i < 20; i++)
  {
    char name[8];

    (void)snprintf(name, sizeof(name), "W%02d", i);
    add_scan(name, (int16_t)(-40 - i), false);
  }
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  for (i = 0; i < 40; i++)
  {
    int before = s_ser_writes;

    step(50U);
    ASSERT_TRUE(s_ser_writes - before <= 1);
  }
  parse_out();
  scans = 0;
  for (k = 0; k < s_pk_n; k++)
  {
    scans += pk_is(k, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_SCAN) ? 1 : 0;
  }
  ASSERT_EQ(scans, 17);

  /* A 0x02's state within 1000 ms with poll_period_ms 1000 and the loop sleeping the wait:
   * read through the port, and fed through owlink_prov_improv_input(). */
  reset_all();
  s_cfg.poll_period_ms = 1000U;
  s_pcfg.poll_period_ms = 1000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(3000U);
  ASSERT_TRUE(improv_latency(0U, false) <= 1000U);
  ASSERT_TRUE(improv_latency(137U, false) <= 1000U);
  ASSERT_TRUE(improv_latency(499U, false) <= 1000U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  run(3000U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_TRUE(improv_latency(251U, false) <= 1000U);
  ASSERT_TRUE(improv_latency(777U, false) <= 1000U);
  reset_all();
  s_cfg.poll_period_ms = 1000U;
  s_pcfg.poll_period_ms = 1000U;
  s_serial.read = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(3000U);
  ASSERT_TRUE(improv_latency(0U, true) <= 1000U);
  ASSERT_TRUE(improv_latency(333U, true) <= 1000U);

  /* Device info with every string at 48 bytes: one whole write of 210 bytes. */
  reset_all();
  s_pcfg.firmware_name = s48;
  s_pcfg.firmware_version = s48;
  s_pcfg.device_name = s48;
  s_pport.chip = s48;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_ser_out_len = 0U;
  s_ser_max_write = 0U;
  improv_simple(OWLINK_IMPROV_CMD_INFO);
  run(200U);
  parse_out();
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));
  ASSERT_EQ(s_pk_len[1], 198);
  ASSERT_EQ(s_ser_max_write, 210U);
  ASSERT_EQ(s_pk_bad, 0);

  /* A full input buffer: what doesn't fit dropped, the next command answered. */
  reset_all();
  s_serial.read = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  {
    uint8_t junk[400];

    (void)memset(junk, 'I', sizeof(junk));
    ASSERT_EQ(owlink_prov_improv_input(&s_prov, junk, sizeof(junk)), OWLINK_OK);
    ASSERT_EQ(s_prov.input_len, OWLINK_PROV_INPUT_MAX);
  }
  step(50U);
  n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, NULL, 0U);
  ASSERT_EQ(owlink_prov_improv_input(&s_prov, pkt, n), OWLINK_OK);
  s_ser_out_len = 0U;
  run(200U);
  parse_out();
  ASSERT_TRUE(pk_is(1, OWLINK_IMPROV_TYPE_RESULT, OWLINK_IMPROV_CMD_INFO));

  /* No serial port: input ignored, nothing written, the OFF wait not capped at 250. */
  reset_all();
  s_no_serial = true;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, NULL, 0U);
  ASSERT_EQ(owlink_prov_improv_input(&s_prov, pkt, n), OWLINK_OK);
  run(300U);
  ASSERT_EQ(s_ser_out_len, 0U);
  ASSERT_EQ(s_ser_in_at, 0U);
  ASSERT_EQ(s_last_wait, 1000);

  /* An RPC whose own data length disagrees with the packet's: error 0x01; 0x01 with a byte
   * past the password: error 0x01. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  {
    uint8_t d[8] = {'a', 'b', 'c'};
    uint8_t w[16] = {4U, 'C', 'a', 'f', 'e', 9U, 'c', 'a', 'f', 'e', 'p', 'a', 's', 's', '1', 'X'};

    n = improv_cmd(pkt, OWLINK_IMPROV_CMD_INFO, d, 3U);
    pkt[10] = 2U; /* the command's length byte: 2, the packet's data 5 */
    pkt[n - 1U] = 0U;
    for (i = 0; i < (int)(n - 1U); i++)
    {
      pkt[n - 1U] = (uint8_t)(pkt[n - 1U] + pkt[i]);
    }
    s_ser_out_len = 0U;
    ser_in(pkt, n);
    run(200U);
    parse_out();
    ASSERT_TRUE(pk_is(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_INVALID));
    ASSERT_FALSE(owlink_improv_wifi(w, 16U, (char[33]){0}, (char[65]){0}));
    s_ser_out_len = 0U;
    ser_in(pkt, improv_cmd(pkt, OWLINK_IMPROV_CMD_WIFI, w, 16U));
    run(200U);
    parse_out();
    ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_INVALID) >= 0);
    ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_TRYING), -1);
  }

  /* A packet whose checksum is 0x0A: taken. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  {
    uint8_t data[40];
    char pass[16];
    int x;
    int y;
    bool found = false;

    for (x = 0; (x < 26) && !found; x++)
    {
      for (y = 0; (y < 26) && !found; y++)
      {
        int z;

        for (z = 0; (z < 26) && !found; z++)
        {
          (void)snprintf(pass, sizeof(pass), "password%c%c%c", 'a' + x, 'a' + y, 'A' + z);
          data[0] = 4U;
          (void)memcpy(&data[1], "Cafe", 4U);
          data[5] = 11U;
          (void)memcpy(&data[6], pass, 11U);
          n = improv_cmd(pkt, OWLINK_IMPROV_CMD_WIFI, data, 17U);
          found = (pkt[n - 1U] == 0x0AU);
        }
      }
    }
    ASSERT_TRUE(found);
    ser_in(pkt, n);
    run(600U);
    ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
    ASSERT_STR(s_join_pass, pass);
  }
}

static void test_V10b_lock(void)
{
  owlink_prov_status_t st;
  owlink_store_backend_t b = store_backend();
  int i;

  /* No serial with web off; a serial whose write is NULL. */
  reset_all();
  s_pcfg.web = false;
  s_no_serial = true;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_serial.write = NULL;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);

  /* Each bound, at it and past it. */
  reset_all();
  s_pcfg.poll_period_ms = 9U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.poll_period_ms = 10U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.poll_period_ms = 1000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.try_timeout_ms = 300000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.try_timeout_ms = 300001U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_linger_ms = 60000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.timeout_ms = 30000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.timeout_ms = 86400000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.timeout_ms = 86400001U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.timeout_ms = 30000U;
  s_pcfg.ap_password = "setup-1234";
  s_pcfg.cant_connect_ms = 9999U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.timeout_ms = 30000U;
  s_pcfg.ap_password = "setup-1234";
  s_pcfg.cant_connect_ms = 86400001U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_channel = 13U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.ap_password = "1234567";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_password = "12345678";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.ap_password = "0123456789012345678901234567890123456789012345678901234567890123";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_password = "012345678901234567890123456789012345678901234567890123456789012";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.ap_ssid = "";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.ap_ssid = "0123456789abcdef0123456789abcdef";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  reset_all();
  s_pcfg.ap_ssid = "0123456789abcdef0123456789abcdef0";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);
  reset_all();
  s_pcfg.device_name = "0123456789abcdef0123456789abcdef0123456789abcdef0";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_ERR_CONFIG);

  /* A network while the manager's networks are still changing: busy. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_set_networks_bssid(&s_mgr, &s_home[1], NULL, 1U), OWLINK_OK);
  improv_wifi("Cafe", "cafepass1");
  s_ser_out_len = 0U;
  s_in_prov = true;
  (void)owlink_prov_poll(&s_prov); /* before the manager's poll carries the change out */
  s_in_prov = false;
  run(300U);
  parse_out();
  ASSERT_TRUE(pk_find(0, OWLINK_IMPROV_TYPE_ERROR, OWLINK_IMPROV_ERROR_OTHER) >= 0);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_TRYING), -1);

  /* A try's requests refused: all, then the start alone; retried in order at the next poll. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  s_refuse_mask = 0xFFFFFFFEUL;
  step(50U);
  s_refuse_mask = 0U;
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 3);
  step(50U);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 0);
  run(500U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "cafepass1");
  s_refuse_mask = 1UL << 3; /* the read, the set, then the start */
  step(50U);
  s_refuse_mask = 0U;
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 2);
  run(500U);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);

  /* A give-back refused, then carried out: never cancelled by the earlier stop. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  s_refuse_mask = 0xFFFFFFFCUL; /* the read passes, the give-back doesn't */
  step(50U);
  s_refuse_mask = 0U;
  ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 3);
  run(500U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_CONNECTED);

  /* The deferred switch refused once, then carried out. */
  reset_all();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, s_home, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(prov_setup(1U, false), OWLINK_OK);
  s_prov.store = &s_store;
  run(200U);
  improv_wifi("Cafe", "cafepass1");
  run(500U);
  ASSERT_TRUE(s_prov.switch_pending);
  s_drop = true;
  s_refuse_mask = 0xFFFFFFFCUL;
  for (i = 0; (i < 100) && s_prov.switch_pending; i++)
  {
    step(50U);
  }
  s_refuse_mask = 0U;
  ASSERT_FALSE(s_prov.switch_pending);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 2);
  step(50U);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 0);
  step(50U); /* the manager carries the change out */
  {
    owlink_status_t ms;

    (void)owlink_get_status(&s_mgr, &ms);
    ASSERT_EQ(ms.network_count, 2);
  }

  /* A refused status read is no reading: never taken as IDLE. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  s_refuse_mask = 1UL << 1;
  step(50U);
  s_refuse_mask = 0U;
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  ASSERT_EQ(s_ap_starts, 0);
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);

  /* A stop not taken yet while the manager reads IDLE with a start it hasn't polled: STOPPING
   * until the stop is taken, no access point, no join. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK); /* owlink_start(), not polled yet */
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  s_in_prov = true;
  s_take_no = 0;
  s_refuse_mask = 1UL << 2; /* the read passes, the stop doesn't */
  (void)owlink_prov_poll(&s_prov);
  s_take_no = 0;
  s_refuse_mask = 1UL << 1; /* the owed stop refused again, the read passes */
  (void)owlink_prov_poll(&s_prov);
  s_in_prov = false;
  s_refuse_mask = 0U;
  ASSERT_EQ(prov_state(), OWLINK_PROV_STOPPING);
  ASSERT_EQ(s_ap_starts, 0);
  run(500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_EQ(s_joins, 0);

  /* ERR_UNLOCK counted as done: a whole session and a try. */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_unlock_fail = true;
  to_active();
  improv_wifi("Cafe", "cafepass1");
  run(600U);
  s_unlock_fail = false;
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);

  /* The application's owlink_stop() in the STOPPED event stands (the give-back came first). */
  reset_all();
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  s_stop_mgr_in_cb = true;
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  run(1000U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);

  /* start_on_give_back false and a stop not yet taken: kept ahead of the give-back's set. */
  reset_all();
  s_pcfg.start_on_give_back = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  s_refuse_mask = 0xFFFFFFFEUL;
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(owlink_prov_stop(&s_prov), OWLINK_OK);
  step(50U);
  ASSERT_EQ(owlink_prov_get_status(&s_prov, &st), OWLINK_OK);
  ASSERT_EQ(st.requests_owed, 4);
  s_refuse_mask = 0U;
  run(500U);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);

  /* No manager yet: the scan runs, 0x04 answered from it. */
  reset_all();
  add_scan("Alpha", -50, false);
  ASSERT_EQ(prov_setup(0U, true), OWLINK_OK);
  to_active();
  ASSERT_EQ(s_prov.net_count, 1);
  s_ser_out_len = 0U;
  improv_simple(OWLINK_IMPROV_CMD_SCAN);
  run(500U);
  parse_out();
  ASSERT_EQ(s_pk_n, 3);

  /* Every intent ends with a wake: a manager polling every 30 s stops for the session and
   * starts the try at once. */
  reset_all();
  s_cfg.poll_period_ms = 30000U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
  improv_wifi("Cafe", "cafepass1");
  run(200U);
  ASSERT_TRUE(mgr_state() != OWLINK_STATE_IDLE);

  /* A STARTED commit refused: one STARTING, the stop owed again, the scan run again; no
   * join. */
  reset_all();
  s_cfg.poll_period_ms = 200U;
  s_scan_result = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  ASSERT_EQ(owlink_prov_start(&s_prov), OWLINK_OK);
  s_mgr_refuse_mask = 1UL << 2;
  step(50U);
  s_mgr_refuse_mask = 0U;
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(s_scan_starts, 0); /* the reading came before the stop */
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  ASSERT_EQ(s_scan_starts, 1);
  for (i = 0; (i < 20) && s_mgr.commit_pending; i++)
  {
    step(50U);
  }
  ASSERT_EQ(mgr_state(), OWLINK_STATE_STARTING);
  ASSERT_EQ(s_scan_starts, 1); /* not while STARTING */
  run(500U);
  ASSERT_FALSE(s_mgr.commit_pending);
  ASSERT_EQ(mgr_state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(s_joins, 0);
  ASSERT_EQ(s_scan_starts, 2);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);

  /* A failure the lock held back, landing after a try's requests for the same SSID: not
   * counted; the try reads the candidate's own outcome. */
  reset_all();
  s_bad_pass = "homepass";
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  for (i = 0; (i < 100) && (mgr_state() != OWLINK_STATE_JOINING); i++)
  {
    step(50U);
  }
  ASSERT_EQ(mgr_state(), OWLINK_STATE_JOINING);
  improv_wifi("Home", "newpass12");
  s_mgr_refuse_mask = 1UL << 2;
  step(50U);
  s_mgr_refuse_mask = 0U;
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  step(50U);
  {
    owlink_status_t ms;

    (void)owlink_get_status(&s_mgr, &ms);
    ASSERT_EQ(ms.counters.failures, 1);
    ASSERT_TRUE(ms.network_change_pending);
  }
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  run(1000U);
  ASSERT_EQ(ev_find(0, OWLINK_PROV_EVENT_FAILED), -1);
  ASSERT_TRUE(ev_find(0, OWLINK_PROV_EVENT_SAVED) >= 0);
  ASSERT_STR(s_join_pass, "newpass12");
}

/*=======================================================================================
 * V06, V07, V09: the bytes, pinned (P23 checks the twin's against the same values)
 *=======================================================================================*/

static uint32_t crc32_of(const uint8_t *d, size_t n)
{
  uint32_t c = 0xFFFFFFFFUL;
  size_t i;
  int k;

  for (i = 0U; i < n; i++)
  {
    c ^= d[i];
    for (k = 0; k < 8; k++)
    {
      c = ((c & 1UL) != 0U) ? ((c >> 1) ^ 0xEDB88320UL) : (c >> 1);
    }
  }
  return c ^ 0xFFFFFFFFUL;
}

/* @p data of @p n bytes has length @p len and CRC-32 @p crc. */
static bool pinned(const uint8_t *data, size_t n, size_t len, uint32_t crc)
{
  return (n == len) && (crc32_of(data, n) == crc);
}

static bool page_pinned(const owlink_web_page_t *p, size_t len, uint32_t crc)
{
  static uint8_t out[4096];
  size_t total = 0U;
  size_t n = owlink_web_response(p, out, sizeof(out), 0U, &total);

  return (n == total) && pinned(out, n, len, crc);
}

static void test_V06c_bytes(void)
{
  owlink_web_net_t nets[2];
  owlink_web_page_t p;
  uint8_t f[300];
  size_t n;
  const char *info[4] = {"OpenWiFiLink", "0.15.0", "TESTCHIP", "OpenWiFiLink"};
  const char *url[1] = {"http://x.local"};
  uint8_t four = 4U;
  uint8_t dns[64];
  uint8_t ip[4] = {192U, 168U, 4U, 1U};

  (void)memset(nets, 0, sizeof(nets));
  (void)snprintf(nets[0].ssid, sizeof(nets[0].ssid), "Alpha");
  nets[0].rssi_dbm = -50;
  nets[0].open = true;
  (void)snprintf(nets[1].ssid, sizeof(nets[1].ssid), "<b>&\"'");
  nets[1].rssi_dbm = -60;
  (void)memset(&p, 0, sizeof(p));
  (void)memcpy(p.ip, ip, 4U);
  p.port = 80U;
  p.kind = OWLINK_WEB_PAGE_SETUP;
  ASSERT_TRUE(page_pinned(&p, 2347U, 0xE70867B8UL));
  p.nets = nets;
  p.count = 2U;
  ASSERT_TRUE(page_pinned(&p, 2633U, 0x16EDDB05UL));
  p.kind = OWLINK_WEB_PAGE_STATUS;
  p.outcome = OWLINK_WEB_OUT_NONE;
  ASSERT_TRUE(page_pinned(&p, 1787U, 0xC159C278UL));
  (void)snprintf(p.ssid, sizeof(p.ssid), "Caf\xc3\xa9 & Co");
  p.outcome = OWLINK_WEB_OUT_TRYING;
  ASSERT_TRUE(page_pinned(&p, 2379U, 0x5FEAABA4UL));
  p.outcome = OWLINK_WEB_OUT_SAVED;
  p.has_ip = true;
  p.sta_ip[0] = 192U;
  p.sta_ip[1] = 168U;
  p.sta_ip[2] = 1U;
  p.sta_ip[3] = 50U;
  ASSERT_TRUE(page_pinned(&p, 1902U, 0xAFAF0736UL));
  p.outcome = OWLINK_WEB_OUT_UNSAVED;
  p.has_ip = false;
  ASSERT_TRUE(page_pinned(&p, 1890U, 0x3B3CC100UL));
  p.outcome = OWLINK_WEB_OUT_FAILED;
  p.why = "AUTH_FAILED";
  ASSERT_TRUE(page_pinned(&p, 1848U, 0xA6C60217UL));
  p.kind = OWLINK_WEB_PAGE_FINAL;
  ASSERT_TRUE(page_pinned(&p, 1895U, 0x712650FBUL));
  p.kind = OWLINK_WEB_PAGE_REFUSED;
  p.why = "no network name";
  ASSERT_TRUE(page_pinned(&p, 1821U, 0x307970C0UL));
  p.kind = OWLINK_WEB_PAGE_TO_STATUS;
  ASSERT_TRUE(page_pinned(&p, 83U, 0x9745A062UL));
  p.kind = OWLINK_WEB_PAGE_TO_ROOT;
  ASSERT_TRUE(page_pinned(&p, 77U, 0x5427371EUL));
  p.kind = OWLINK_WEB_PAGE_PORTAL;
  ASSERT_TRUE(page_pinned(&p, 91U, 0x85FE9460UL));
  p.port = 8080U;
  ASSERT_TRUE(page_pinned(&p, 96U, 0x0D92AB6BUL));
  p.kind = OWLINK_WEB_PAGE_BAD;
  ASSERT_TRUE(page_pinned(&p, 104U, 0xE73A5322UL));
  p.kind = OWLINK_WEB_PAGE_NOT_FOUND;
  ASSERT_TRUE(page_pinned(&p, 64U, 0x66EBEB89UL));

  n = owlink_improv_frame(f, sizeof(f), OWLINK_IMPROV_TYPE_STATE, &four, 1U);
  ASSERT_TRUE(pinned(f, n, 13U, 0x437BF003UL));
  n = owlink_improv_result(f, sizeof(f), OWLINK_IMPROV_CMD_INFO, info, 4U);
  ASSERT_TRUE(pinned(f, n, 56U, 0x72404B38UL));
  n = owlink_improv_result(f, sizeof(f), OWLINK_IMPROV_CMD_WIFI, url, 1U);
  ASSERT_TRUE(pinned(f, n, 29U, 0x38CF5D8EUL));
  n = owlink_improv_result(f, sizeof(f), OWLINK_IMPROV_CMD_SCAN, NULL, 0U);
  ASSERT_TRUE(pinned(f, n, 14U, 0x7E532EA8UL));

  n = dns_query(dns, 1U);
  n = owlink_web_dns(dns, n, sizeof(dns), ip);
  ASSERT_TRUE(pinned(dns, n, 45U, 0xCEE76514UL));
  n = dns_query(dns, 28U);
  n = owlink_web_dns(dns, n, sizeof(dns), ip);
  ASSERT_TRUE(pinned(dns, n, 29U, 0x07244C01UL));
}

/* Where the access point stays up while the station joins: its channel from the first scan, and
 * a longer linger once it moved to the station's. */
static void test_V04c_channel(void)
{
  /* It waits for the session's first scan, then starts on the strongest network's channel. */
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  add_scan("Alpha", -50, false);
  s_scan[0].channel = 11U;
  add_scan("Beta", -70, false);
  s_scan[1].channel = 3U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(500U);
  ASSERT_EQ(s_ap_starts, 0); /* waiting for the scan */
  s_scan_result = OWLINK_SCAN_DONE;
  run(300U);
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_EQ(s_ap_channel, 11U);

  /* A network the board knows (the setup's Home) wins over a stronger one. */
  reset_all();
  add_scan("Alpha", -50, false);
  s_scan[0].channel = 11U;
  add_scan("Home", -75, false);
  s_scan[1].channel = 1U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(300U);
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_EQ(s_ap_channel, 1U);

  /* A configured channel, or a port that stops the access point for each try: no wait. */
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  add_scan("Alpha", -50, false);
  s_pcfg.ap_channel = 4U;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_EQ(s_ap_channel, 4U);
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  add_scan("Alpha", -50, false);
  s_pport.ap_with_sta = false;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_EQ(s_ap_channel, 0U);

  /* A scan that never ends: the access point once it is given up (10 s), the default channel. */
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  run(9000U);
  ASSERT_EQ(s_ap_starts, 0);
  run(1500U);
  ASSERT_EQ(s_ap_starts, 1);
  ASSERT_EQ(s_ap_channel, 0U);

  /* An Improv try during the wait: no access point during it; after its failure, it starts. */
  reset_all();
  s_scan_result = OWLINK_SCAN_RUNNING;
  s_bad[0] = "Cafe";
  s_bad_why = OWLINK_REASON_AUTH_FAILED;
  ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
  run(200U);
  to_active();
  improv_wifi("Cafe", "wrongpass");
  step(50U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_TRYING);
  run(1500U);
  ASSERT_EQ(prov_state(), OWLINK_PROV_ACTIVE);
  run(500U);
  ASSERT_EQ(s_ap_starts, 1);

  /* The linger: 10 s when the station joined on the access point's channel, 30 s when the access
   * point had to move to the station's, none with ap_linger_ms 0. */
  {
    static const uint8_t sta[3] = {6U, 3U, 3U};
    static const uint32_t linger[3] = {10000U, 10000U, 0U};
    static const uint32_t expect[3] = {10000U, 30000U, 0U};
    int c;

    for (c = 0; c < 3; c++)
    {
      uint32_t t0;

      reset_all();
      add_scan("Alpha", -50, false); /* channel 6 */
      s_sta_channel = sta[c];
      s_pcfg.ap_linger_ms = linger[c];
      ASSERT_EQ(prov_setup(1U, true), OWLINK_OK);
      run(200U);
      to_active();
      run(300U);
      ASSERT_EQ(s_ap_channel, 6U);
      improv_wifi("Cafe", "cafepass1");
      t0 = s_clock;
      while ((prov_state() != OWLINK_PROV_LINGER) && (prov_state() != OWLINK_PROV_OFF) &&
             ((s_clock - t0) < 5000U))
      {
        step(50U);
      }
      t0 = s_clock;
      while ((prov_state() == OWLINK_PROV_LINGER) && ((s_clock - t0) < 40000U))
      {
        step(50U);
      }
      ASSERT_EQ(prov_state(), OWLINK_PROV_OFF);
      ASSERT_TRUE((s_clock - t0) >= expect[c]);
      ASSERT_TRUE((s_clock - t0) <= (expect[c] + 100U));
    }
  }
}

int main(void)
{
  printf("OpenWiFiLink provisioning tests\n");
  RUN(test_V01_sessions);
  RUN(test_V02_joins);
  RUN(test_V03_fails);
  RUN(test_V04_access_point);
  RUN(test_V05_scan);
  RUN(test_V06_http);
  RUN(test_V07_dns);
  RUN(test_V08_dhcp);
  RUN(test_V09_improv);
  RUN(test_V10_results);
  RUN(test_V11_ring);
  RUN(test_V01b_sessions);
  RUN(test_V02b_joins);
  RUN(test_V03b_fails);
  RUN(test_V03c_retries);
  RUN(test_V04b_access_point);
  RUN(test_V04c_channel);
  RUN(test_V05b_scan);
  RUN(test_V06b_http);
  RUN(test_V09b_improv);
  RUN(test_V10b_lock);
  RUN(test_V06c_bytes);
  printf("%d tests, %d asserts, %d failures\n", s_tests_run, s_asserts, s_tests_fail);
  return (s_tests_fail == 0) ? 0 : 1;
}
