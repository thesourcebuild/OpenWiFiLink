/*
 * test_owlink_store.c: the store (K01 to K10) on a RAM fake backend of two 2 KB slots, which
 * can fail, tear or change each step on command.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "owlink.h"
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

#define ASSERT_TRUE(cond)  ASSERT(cond)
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
 * Fake backend: two slots in RAM
 *=======================================================================================*/

#define SLOT_SIZE 2048U
#define NMAX ((size_t)OWLINK_STORE_NETWORKS_MAX) /* this build's network limit */
#define BODY_LEN 1800U /* the body */
#define K06_CRC 0x47C6EF4AU /* K06's record CRC (the twin's P20 checks the same) */
#define BODY 16U /* the body's offset in a slot */

static struct
{
  uint8_t mem[2][SLOT_SIZE];
  bool init_fail;
  int init_calls;
  int read_calls;
  int erase_calls;
  int write_calls;
  int fail_read_call;   /* this read call (from 1) fails; 0: none */
  int fail_erase_from;  /* erase calls from this one fail without erasing; 0: none */
  int fail_erase_only;  /* this erase call alone fails without erasing; 0: none */
  size_t tear_write;    /* a write stores this many bytes and returns false; 0: none */
  bool write_false;     /* a write stores everything and returns false */
  bool corrupt_write;   /* a write stores byte 200 inverted (read back as stored) */
  int flip_read_slot;   /* reads of this slot return byte 300 inverted; -1: none */
  int flip_body_slot;   /* this slot's flip_body_nth body read returns a byte inverted */
  int flip_body_nth;
  int body_reads[2];
  bool erase_header_only; /* erase() sets only the first 16 bytes to 0xFF */
  bool erased[2];         /* erased since its last write */
  bool bad;               /* a call past the slot, or a write not after an erase */
} fk;

static void fk_reset(void)
{
  (void)memset(&fk, 0, sizeof(fk));
  (void)memset(fk.mem, 0xFF, sizeof(fk.mem));
  fk.flip_read_slot = -1;
  fk.flip_body_slot = -1;
}

/* The fault commands off, the memory and the counters kept. */
static void fk_clear_faults(void)
{
  fk.init_fail = false;
  fk.fail_read_call = 0;
  fk.fail_erase_from = 0;
  fk.fail_erase_only = 0;
  fk.tear_write = 0U;
  fk.write_false = false;
  fk.corrupt_write = false;
  fk.flip_read_slot = -1;
  fk.flip_body_slot = -1;
  fk.flip_body_nth = 0;
  fk.body_reads[0] = 0;
  fk.body_reads[1] = 0;
  fk.erase_header_only = false;
}

static bool fk_init(void *ctx)
{
  (void)ctx;
  fk.init_calls++;
  return !fk.init_fail;
}

static bool fk_read(void *ctx, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len)
{
  bool ok = true;

  (void)ctx;
  fk.read_calls++;
  if ((slot > 1U) || (((size_t)offset + len) > SLOT_SIZE))
  {
    fk.bad = true;
    ok = false;
  }
  else if (fk.read_calls == fk.fail_read_call)
  {
    ok = false;
  }
  else
  {
    (void)memcpy(buf, &fk.mem[slot][offset], len);
    if ((fk.flip_read_slot == (int)slot) && (offset <= 300U) && ((size_t)offset + len > 300U))
    {
      buf[300U - offset] ^= 0xFFU;
    }
    if ((offset == BODY) && (fk.flip_body_slot == (int)slot))
    {
      fk.body_reads[slot]++;
      if ((fk.body_reads[slot] == fk.flip_body_nth) && (len > 5U))
      {
        buf[5] ^= 0xFFU;
      }
    }
  }

  return ok;
}

static bool fk_write(void *ctx, uint8_t slot, const uint8_t *data, size_t len)
{
  bool ok = true;

  (void)ctx;
  fk.write_calls++;
  if ((slot > 1U) || (len > SLOT_SIZE) || !fk.erased[slot])
  {
    fk.bad = true;
    ok = false;
  }
  else
  {
    fk.erased[slot] = false;
    if (fk.tear_write != 0U)
    {
      (void)memcpy(fk.mem[slot], data, fk.tear_write);
      ok = false;
    }
    else
    {
      (void)memcpy(fk.mem[slot], data, len);
      if (fk.corrupt_write)
      {
        fk.mem[slot][200] ^= 0xFFU;
      }
      ok = !fk.write_false;
    }
  }

  return ok;
}

static bool fk_erase(void *ctx, uint8_t slot)
{
  bool ok = true;

  (void)ctx;
  fk.erase_calls++;
  if (slot > 1U)
  {
    fk.bad = true;
    ok = false;
  }
  else if ((fk.erase_calls == fk.fail_erase_only) ||
           ((fk.fail_erase_from != 0) && (fk.erase_calls >= fk.fail_erase_from)))
  {
    ok = false;
  }
  else
  {
    (void)memset(fk.mem[slot], 0xFF, fk.erase_header_only ? 16U : SLOT_SIZE);
    fk.erased[slot] = true;
  }

  return ok;
}

static owlink_store_backend_t fk_backend(void)
{
  owlink_store_backend_t b;

  b.ctx = &fk;
  b.init = fk_init;
  b.read = fk_read;
  b.write = fk_write;
  b.erase = fk_erase;
  b.slot_size = SLOT_SIZE;
  return b;
}

/* Little-endian fields of a slot. */
static uint32_t get32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

/* A slot's CRC made right again, over its header and its length body bytes. */
static void fix_crc(uint8_t slot)
{
  uint8_t *m = fk.mem[slot];
  uint32_t length = (uint32_t)m[6] | ((uint32_t)m[7] << 8);
  uint32_t crc = owlink_store_crc32(0U, m, 12U);

  crc = owlink_store_crc32(crc, &m[BODY], length);
  put32(&m[12], crc);
}

static void set_seq(uint8_t slot, uint32_t seq)
{
  put32(&fk.mem[slot][8], seq);
  fix_crc(slot);
}

static void set_length(uint8_t slot, uint16_t length)
{
  fk.mem[slot][6] = (uint8_t)length;
  fk.mem[slot][7] = (uint8_t)(length >> 8);
}

/*=======================================================================================
 * Fake port with every optional function, for owlink_init_networks_bssid()
 *=======================================================================================*/

static bool fp_join(void *c, const char *s, const char *p)
{
  (void)c;
  (void)s;
  (void)p;
  return true;
}

static void fp_leave(void *c)
{
  (void)c;
}

static void fp_link(void *c, owlink_link_status_t *o)
{
  (void)c;
  o->link = OWLINK_LINK_DOWN;
  o->reason = OWLINK_REASON_NONE;
  o->raw = 0;
}

static void fp_restart(void *c)
{
  (void)c;
}

static uint32_t fp_now(void *c)
{
  (void)c;
  return 0U;
}

static void fp_info(void *c, owlink_info_t *o)
{
  (void)c;
  (void)memset(o, 0, sizeof(*o));
}

static bool fp_scan_start(void *c)
{
  (void)c;
  return true;
}

static owlink_scan_poll_t fp_scan_poll(void *c)
{
  (void)c;
  return OWLINK_SCAN_RUNNING;
}

static bool fp_scan_entry(void *c, uint16_t i, owlink_scan_entry_t *o)
{
  (void)c;
  (void)i;
  (void)o;
  return false;
}

static bool fp_probe_start(void *c, const uint8_t t[4], uint32_t ms)
{
  (void)c;
  (void)t;
  (void)ms;
  return true;
}

static owlink_probe_read_t fp_probe_read(void *c)
{
  (void)c;
  return OWLINK_PROBE_RUNNING;
}

static bool fp_join_bssid(void *c, const char *s, const char *p, const uint8_t b[6], uint8_t ch)
{
  (void)c;
  (void)s;
  (void)p;
  (void)b;
  (void)ch;
  return true;
}

static bool fp_inet_start(void *c, const owlink_inet_probe_t *p)
{
  (void)c;
  (void)p;
  return true;
}

static owlink_probe_read_t fp_inet_read(void *c, int32_t *code)
{
  (void)c;
  *code = 0;
  return OWLINK_PROBE_RUNNING;
}

static owlink_port_t full_port(void)
{
  owlink_port_t p;

  (void)memset(&p, 0, sizeof(p));
  p.join = fp_join;
  p.leave = fp_leave;
  p.link_status = fp_link;
  p.radio_restart = fp_restart;
  p.now_ms = fp_now;
  p.rand32 = fp_now;
  p.info = fp_info;
  p.scan_start = fp_scan_start;
  p.scan_poll = fp_scan_poll;
  p.scan_entry = fp_scan_entry;
  p.probe_start = fp_probe_start;
  p.probe_read = fp_probe_read;
  p.join_bssid = fp_join_bssid;
  p.dns_start = fp_inet_start;
  p.dns_read = fp_inet_read;
  p.http_start = fp_inet_start;
  p.http_read = fp_inet_read;
  return p;
}

/*=======================================================================================
 * Inputs
 *=======================================================================================*/

static char s_ssid[8][OWLINK_SSID_MAX_LEN + 1U];
static char s_pass[8][OWLINK_PASSWORD_MAX_LEN + 1U];
static char s_host[OWLINK_STORE_HOST_MAX + 2U];
static char s_path[OWLINK_STORE_PATH_MAX + 2U];
static owlink_store_t s_store;
static owlink_store_t s_store2;
static owlink_store_data_t s_data;
static owlink_t s_mgr;

/* Eight networks: 0 open, 1 with "", 2 with a 64-byte password and a 32-byte SSID, the rest
 * "pass<i>"; pins on 2, 3 and 7. */
static void make_nets(owlink_network_t nets[8], owlink_bssid_t pins[8])
{
  size_t i;

  (void)memset(pins, 0, 8U * sizeof(owlink_bssid_t));
  for (i = 0U; i < 8U; i++)
  {
    (void)snprintf(s_ssid[i], sizeof(s_ssid[i]), "net%u", (unsigned int)i);
    (void)snprintf(s_pass[i], sizeof(s_pass[i]), "pass%u", (unsigned int)i);
    nets[i].ssid = s_ssid[i];
    nets[i].password = s_pass[i];
  }
  nets[0].password = NULL;
  s_pass[1][0] = '\0';
  (void)memset(s_ssid[2], 'S', OWLINK_SSID_MAX_LEN);
  s_ssid[2][OWLINK_SSID_MAX_LEN] = '\0';
  (void)memset(s_pass[2], 'P', OWLINK_PASSWORD_MAX_LEN);
  s_pass[2][OWLINK_PASSWORD_MAX_LEN] = '\0';
  pins[2].addr[0] = 0x02U;
  pins[2].addr[5] = 0x22U;
  pins[3].addr[0] = 0x0AU;
  pins[3].addr[1] = 0x33U;
  pins[7].addr[0] = 0x02U;
  pins[7].addr[4] = 0x77U;
}

/* Every field away from its default, the strings at their longest. */
static void cfg_full(owlink_config_t *c)
{
  size_t i;

  (void)owlink_config_defaults(c);
  /* A 253-byte name: labels of 63, 63, 63 and 61. */
  (void)memset(s_host, 'a', OWLINK_STORE_HOST_MAX);
  s_host[63] = '.';
  s_host[127] = '.';
  s_host[191] = '.';
  s_host[OWLINK_STORE_HOST_MAX] = '\0';
  s_path[0] = '/';
  for (i = 1U; i < OWLINK_STORE_PATH_MAX; i++)
  {
    s_path[i] = (char)('A' + (char)(i % 26U));
  }
  s_path[OWLINK_STORE_PATH_MAX] = '\0';
  c->poll_period_ms = 40U;
  c->start_timeout_ms = 6000U;
  c->join_timeout_ms = 21000U;
  c->recovery_timeout_ms = 22000U;
  c->backoff_base_ms = 1500U;
  c->backoff_max_ms = 31000U;
  c->jitter_pct = 40U;
  c->restart_after_failures = 6U;
  c->leave_timeout_ms = 350U;
  c->select = (uint8_t)OWLINK_SELECT_STRONGEST;
  c->prefer_last = true;
  c->scan_timeout_ms = 11000U;
  c->health_period_ms = 30000U;
  c->health_timeout_ms = 4000U;
  c->health_failures = 3U;
  c->health_target[0] = 10U;
  c->health_target[3] = 1U;
  c->scan_bssid = true;
  c->cooldown_ms = 60000U;
  c->cooldown_failures = 4U;
  c->roam_rssi_dbm = -70;
  c->roam_check_ms = 6000U;
  c->roam_scan_ms = 120000U;
  c->roam_scan_min_ms = 70000U;
  c->roam_margin_db = 9U;
  c->roam_scope = (uint8_t)OWLINK_ROAM_LIST;
  c->inet_period_ms = 60000U;
  c->inet_kind = (uint8_t)OWLINK_INET_HTTP;
  c->inet_host = s_host;
  c->inet_path = s_path;
  c->inet_port = 8080U;
  c->inet_status = 200U;
  c->inet_dns_server[0] = 8U;
  c->inet_dns_server[1] = 8U;
  c->inet_dns_server[2] = 4U;
  c->inet_dns_server[3] = 4U;
  c->inet_timeout_ms = 4500U;
  c->inet_failures = 3U;
  c->inet_rejoin = true;
}

static bool text_same(const char *a, const char *b)
{
  return ((a == NULL) && (b == NULL)) || ((a != NULL) && (b != NULL) && (strcmp(a, b) == 0));
}

/* Every field of two configurations equal, the strings by content. */
static bool cfg_same(const owlink_config_t *a, const owlink_config_t *b)
{
  return (a->poll_period_ms == b->poll_period_ms) &&
         (a->start_timeout_ms == b->start_timeout_ms) &&
         (a->join_timeout_ms == b->join_timeout_ms) &&
         (a->recovery_timeout_ms == b->recovery_timeout_ms) &&
         (a->backoff_base_ms == b->backoff_base_ms) && (a->backoff_max_ms == b->backoff_max_ms) &&
         (a->jitter_pct == b->jitter_pct) &&
         (a->restart_after_failures == b->restart_after_failures) &&
         (a->leave_timeout_ms == b->leave_timeout_ms) && (a->select == b->select) &&
         (a->prefer_last == b->prefer_last) && (a->scan_timeout_ms == b->scan_timeout_ms) &&
         (a->health_period_ms == b->health_period_ms) &&
         (a->health_timeout_ms == b->health_timeout_ms) &&
         (a->health_failures == b->health_failures) &&
         (memcmp(a->health_target, b->health_target, 4U) == 0) &&
         (a->scan_bssid == b->scan_bssid) && (a->cooldown_ms == b->cooldown_ms) &&
         (a->cooldown_failures == b->cooldown_failures) &&
         (a->roam_rssi_dbm == b->roam_rssi_dbm) && (a->roam_check_ms == b->roam_check_ms) &&
         (a->roam_scan_ms == b->roam_scan_ms) && (a->roam_scan_min_ms == b->roam_scan_min_ms) &&
         (a->roam_margin_db == b->roam_margin_db) && (a->roam_scope == b->roam_scope) &&
         (a->inet_period_ms == b->inet_period_ms) && (a->inet_kind == b->inet_kind) &&
         text_same(a->inet_host, b->inet_host) && text_same(a->inet_path, b->inet_path) &&
         (a->inet_port == b->inet_port) && (a->inet_status == b->inet_status) &&
         (memcmp(a->inet_dns_server, b->inet_dns_server, 4U) == 0) &&
         (a->inet_timeout_ms == b->inet_timeout_ms) && (a->inet_failures == b->inet_failures) &&
         (a->inet_rejoin == b->inet_rejoin);
}

/* *d reads empty: nothing loaded. */
static bool data_empty(const owlink_store_data_t *d)
{
  owlink_config_t def;

  (void)owlink_config_defaults(&def);
  return (d->count == 0U) && !d->has_config && (d->sequence == 0U) && cfg_same(&d->config, &def);
}

/* A fresh backend, a store opened on it, and record "A" saved (slot 0, sequence 1); with
 * @p two, record "B" too (slot 1, sequence 2). */
static owlink_store_backend_t setup(bool two)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t a = {"A", "passA"};
  owlink_network_t bb = {"B", "passB"};

  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, &a, NULL, 1U, NULL), OWLINK_OK);
  if (two)
  {
    ASSERT_EQ(owlink_store_save(&s_store, &bb, NULL, 1U, NULL), OWLINK_OK);
  }
  return b;
}

/* Reopen a new store on @p b; true when it loads a record whose first SSID is @p ssid. */
static bool loads(const owlink_store_backend_t *b, const char *ssid)
{
  owlink_result_t r = owlink_store_open(&s_store2, b, NULL, NULL, &s_data);

  return (r == OWLINK_OK) && (s_data.count >= 1U) && (strcmp(s_data.networks[0].ssid, ssid) == 0);
}

/*=======================================================================================
 * K01 to K08
 *=======================================================================================*/

static void test_K01_round_trip(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_config_t cfg;
  owlink_config_t def;
  owlink_port_t port = full_port();
  size_t i;

  make_nets(nets, pins);
  cfg_full(&cfg);
  ASSERT_EQ(owlink_config_check(&cfg), OWLINK_OK);
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, &cfg), OWLINK_OK);

  /* A new store on the same backend loads it whole, every pointer into its own data. */
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  ASSERT_EQ(s_data.sequence, 1);
  ASSERT_TRUE(s_data.has_config);
  for (i = 0U; i < NMAX; i++)
  {
    ASSERT_TRUE(s_data.networks[i].ssid == s_data.ssid[i]);
    ASSERT_TRUE(strcmp(s_data.networks[i].ssid, nets[i].ssid) == 0);
    ASSERT_TRUE(text_same(s_data.networks[i].password, nets[i].password));
    ASSERT_TRUE(memcmp(s_data.bssids[i].addr, pins[i].addr, 6U) == 0);
  }
  ASSERT_TRUE(s_data.networks[0].password == NULL);
  ASSERT_TRUE(s_data.networks[1].password == s_data.password[1]);
  ASSERT_TRUE(cfg_same(&s_data.config, &cfg));
  ASSERT_TRUE(s_data.config.inet_host == s_data.inet_host);
  ASSERT_TRUE(s_data.config.inet_path == s_data.inet_path);
  ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &port, &s_data.config, s_data.networks,
                                       s_data.bssids, s_data.count),
            OWLINK_OK);

  /* One network, no configuration: the defaults, no pins. */
  ASSERT_EQ(owlink_store_save(&s_store2, nets, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_OK);
  (void)owlink_config_defaults(&def);
  ASSERT_EQ(s_data.count, 1);
  ASSERT_EQ(s_data.sequence, 2);
  ASSERT_FALSE(s_data.has_config);
  ASSERT_TRUE(cfg_same(&s_data.config, &def));
  ASSERT_TRUE(memcmp(s_data.bssids[0].addr, "\0\0\0\0\0\0", 6U) == 0);
  ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &port, &s_data.config, s_data.networks,
                                       s_data.bssids, s_data.count),
            OWLINK_OK);

  /* "" and NULL kept apart, with the probe off. */
  def.inet_host = "";
  def.inet_path = NULL;
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, &def), OWLINK_OK);
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_OK);
  ASSERT_TRUE(s_data.has_config);
  ASSERT_TRUE((s_data.config.inet_host != NULL) && (s_data.config.inet_host[0] == '\0'));
  ASSERT_TRUE(s_data.config.inet_path == NULL);
  def.inet_host = NULL;
  def.inet_path = "";
  ASSERT_EQ(owlink_store_save(&s_store2, nets, NULL, 1U, &def), OWLINK_OK);
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_OK);
  ASSERT_TRUE(s_data.config.inet_host == NULL);
  ASSERT_TRUE((s_data.config.inet_path != NULL) && (s_data.config.inet_path[0] == '\0'));
  ASSERT_FALSE(fk.bad);
}

static void test_K02_slots_and_sequence(void)
{
  owlink_store_backend_t b;
  owlink_network_t a = {"A", "passA"};
  owlink_network_t c = {"C", NULL};
  int inits;

  /* The first save writes 1 into slot 0; then the slots alternate, one up each. */
  b = setup(false);
  ASSERT_EQ(get32(&fk.mem[0][8]), 1);
  ASSERT_EQ(owlink_store_save(&s_store, &a, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 2);
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[0][8]), 3);
  ASSERT_TRUE(loads(&b, "C"));
  ASSERT_EQ(s_data.sequence, 3);

  /* A reopen on the same context calls init() again. */
  inits = fk.init_calls;
  ASSERT_TRUE(loads(&b, "C"));
  ASSERT_EQ(fk.init_calls, inits + 1);

  /* After a reopen with slot 0 the newer, a save outranks both. */
  ASSERT_EQ(owlink_store_save(&s_store2, &a, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 4);
  ASSERT_TRUE(loads(&b, "A"));

  /* The later sequence across the 2^32 wrap. */
  b = setup(true);
  set_seq(0, 0xFFFFFFFFU);
  set_seq(1, 0x00000001U);
  ASSERT_TRUE(loads(&b, "B"));
  set_seq(0, 0x00000001U);
  set_seq(1, 0xFFFFFFFFU);
  ASSERT_TRUE(loads(&b, "A"));

  /* Equal sequences: slot 0. */
  set_seq(0, 5U);
  set_seq(1, 5U);
  ASSERT_TRUE(loads(&b, "A"));

  /* A lone record with sequence 0x80000000: it loads, and the next save outranks it. */
  b = setup(false);
  set_seq(0, 0x80000000U);
  ASSERT_TRUE(loads(&b, "A"));
  ASSERT_EQ(s_data.sequence, 0x80000000U);
  ASSERT_EQ(owlink_store_save(&s_store2, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 0x80000001U);
  ASSERT_TRUE(loads(&b, "C"));

  /* Erased flash is invalid; a torn header (good magic, length 0xFFFF) is invalid without a
   * read past the slot. */
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  b = setup(false);
  set_length(0, 0xFFFFU);
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  set_length(0, (uint16_t)(SLOT_SIZE - 15U));
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  set_length(0, (uint16_t)(SLOT_SIZE - 16U));
  (void)memset(&fk.mem[0][BODY + BODY_LEN], 0, SLOT_SIZE - 16U - BODY_LEN);
  fix_crc(0U);
  ASSERT_TRUE(loads(&b, "A"));
  ASSERT_FALSE(fk.bad);
}

static void test_K03_power_cuts(void)
{
  owlink_store_backend_t b;
  owlink_network_t n = {"N", "passN"};
  owlink_network_t c = {"C", "passC"};

  /* The erase fails: the old record loads. */
  b = setup(false);
  fk.fail_erase_from = fk.erase_calls + 1;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "A"));

  /* The write torn partway: re-erased, the old record loads. */
  b = setup(false);
  fk.tear_write = 100U;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  ASSERT_EQ(fk.mem[1][0], 0xFF);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "A"));

  /* Stored whole, write() false: re-erased, the old one loads; the second erase failing too:
   * the new one loads. */
  b = setup(false);
  fk.write_false = true;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(false);
  fk.write_false = true;
  fk.fail_erase_only = fk.erase_calls + 2;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "N"));

  /* Stored whole, the read-back alone differs: the same two outcomes. */
  b = setup(false);
  fk.flip_read_slot = 1;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(false);
  fk.flip_read_slot = 1;
  fk.fail_erase_only = fk.erase_calls + 2;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "N"));

  /* Stored corrupted, read back as stored: found, re-erased; the second erase failing too:
   * its CRC fails and the old one loads. */
  b = setup(false);
  fk.corrupt_write = true;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(false);
  fk.corrupt_write = true;
  fk.fail_erase_only = fk.erase_calls + 2;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "A"));

  /* The store that saw a failure saves into the same target next time. */
  b = setup(false);
  fk.write_false = true;
  ASSERT_EQ(owlink_store_save(&s_store, &n, NULL, 1U, NULL), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 2);
  ASSERT_TRUE(loads(&b, "C"));

  /* A torn erase of the newer record, a flipped header byte, a flipped body byte: the CRC
   * fails and the older one loads. */
  b = setup(true);
  (void)memset(&fk.mem[1][BODY + 500U], 0xFF, 200U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  fk.mem[1][9] ^= 0x01U;
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  fk.mem[1][BODY + 3U] ^= 0x40U;
  ASSERT_TRUE(loads(&b, "A"));

  /* erase() cut after its first slot: the current record still loads. */
  b = setup(true);
  fk.fail_erase_from = fk.erase_calls + 2;
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_TRUE(loads(&b, "B"));

  /* The current slot's erase fails without erasing, then a save: the new record loads (the
   * kept sequence wasn't reset). */
  b = setup(true);
  fk.fail_erase_from = fk.erase_calls + 2;
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[0][8]), 3);
  ASSERT_TRUE(loads(&b, "C"));

  /* At open, the newer slot's body reads differently the second time: the other slot loads,
   * and the skipped slot's sequence still counts for the next save. */
  b = setup(true);
  fk.flip_body_slot = 1;
  fk.flip_body_nth = 2;
  ASSERT_TRUE(loads(&b, "A"));
  ASSERT_EQ(s_store2.current, 0);
  fk_clear_faults();
  ASSERT_EQ(owlink_store_save(&s_store2, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 3);
  ASSERT_TRUE(loads(&b, "C"));
  ASSERT_FALSE(fk.bad);
}

/* Patch one byte of slot 1's body and fix its CRC. */
static void poke(uint32_t body_offset, uint8_t value)
{
  fk.mem[1][BODY + body_offset] = value;
  fix_crc(1U);
}

static void test_K04_layout_and_checks(void)
{
  owlink_store_backend_t b;
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_network_t c = {"C", NULL};
  owlink_config_t cfg;
  uint32_t net0 = (uint32_t)offsetof(owlink_store_body_t, net);
  /* Read from an array: MSVC's /W4 flags a constant comparison. */
  static const size_t sizes[4] = {sizeof(owlink_store_header_t), sizeof(owlink_store_net_t),
                                  sizeof(owlink_store_body_t), sizeof(owlink_store_record_t)};

  ASSERT_EQ(sizes[0], 16);
  ASSERT_EQ(sizes[1], 105);
  ASSERT_EQ(sizes[2], BODY_LEN);
  ASSERT_EQ(sizes[3], OWLINK_STORE_RECORD_SIZE);
  make_nets(nets, pins);
  cfg_full(&cfg);

  /* A longer record (a later version's tail, the CRC over it all): the tail is ignored. */
  b = setup(true);
  set_length(1, BODY_LEN + 20U);
  (void)memset(&fk.mem[1][BODY + BODY_LEN], 0x5A, 20U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "B"));

  /* A shorter one, even with its CRC right: invalid (the shortest accepted is 1800 bytes, so a
   * 0.15.0 record of 1316 is too). */
  b = setup(true);
  set_length(1, 1316U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  set_length(1, BODY_LEN - 1U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));

  /* A bad magic with its CRC right: invalid. */
  b = setup(true);
  fk.mem[1][0] = (uint8_t)'X';
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));

  /* Another version: invalid. */
  b = setup(true);
  fk.mem[1][4] = 2U;
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));

  /* The networks' checks: an SSID without a NUL, a password without one, count 0 and 9, an
   * empty SSID; each makes slot 1 invalid, and slot 0 loads. */
  b = setup(true);
  (void)memset(&fk.mem[1][BODY + net0], 'x', OWLINK_SSID_MAX_LEN + 1U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  (void)memset(&fk.mem[1][BODY + net0 + 33U], 'x', OWLINK_PASSWORD_MAX_LEN + 1U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  poke((uint32_t)offsetof(owlink_store_body_t, count), 0U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  poke((uint32_t)offsetof(owlink_store_body_t, count), 9U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(true);
  poke(net0, 0U);
  ASSERT_TRUE(loads(&b, "A"));

  /* A password without a NUL on an open entry is never read. */
  b = setup(false);
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  (void)memset(&fk.mem[1][BODY + net0 + 33U], 'x', OWLINK_PASSWORD_MAX_LEN + 1U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "C"));

  /* The configuration's checks, with flag bit 0: a boolean of 2, a value the check refuses, a
   * host without a NUL. */
  b = setup(false);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, &cfg), OWLINK_OK);
  poke((uint32_t)offsetof(owlink_store_body_t, prefer_last), 2U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(false);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, &cfg), OWLINK_OK);
  put32(&fk.mem[1][BODY + offsetof(owlink_store_body_t, poll_period_ms)], 0U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));
  b = setup(false);
  cfg.inet_period_ms = 0U; /* the host unchecked by the configuration: only its NUL counts */
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, &cfg), OWLINK_OK);
  cfg.inet_period_ms = 60000U;
  (void)memset(&fk.mem[1][BODY + offsetof(owlink_store_body_t, inet_host)], 'h',
               OWLINK_STORE_HOST_MAX + 1U);
  fix_crc(1U);
  ASSERT_TRUE(loads(&b, "A"));

  /* With flag bit 0 clear nothing of the configuration area is read: the defaults load. */
  b = setup(true);
  poke((uint32_t)offsetof(owlink_store_body_t, prefer_last), 2U);
  put32(&fk.mem[1][BODY + offsetof(owlink_store_body_t, poll_period_ms)], 0U);
  (void)memset(&fk.mem[1][BODY + offsetof(owlink_store_body_t, inet_host)], 'h',
               OWLINK_STORE_HOST_MAX + 1U);
  poke((uint32_t)offsetof(owlink_store_body_t, flags), 0x06U);
  ASSERT_TRUE(loads(&b, "B"));
  ASSERT_FALSE(s_data.has_config);
  ASSERT_TRUE(s_data.config.inet_host == NULL);
  ASSERT_EQ(s_data.config.poll_period_ms, 50);

  /* Unknown flag bits are ignored. */
  b = setup(true);
  poke((uint32_t)offsetof(owlink_store_body_t, flags), 0x80U);
  poke(net0 + 104U, 0x81U);
  ASSERT_TRUE(loads(&b, "B"));
  ASSERT_TRUE(strcmp(s_data.networks[0].password, "passB") == 0);

  /* A newer CRC-valid record whose body fails is skipped; the next save outranks and
   * replaces it. */
  b = setup(true);
  poke((uint32_t)offsetof(owlink_store_body_t, count), 0U);
  ASSERT_TRUE(loads(&b, "A"));
  ASSERT_EQ(owlink_store_save(&s_store2, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 3);
  ASSERT_TRUE(loads(&b, "C"));
  ASSERT_FALSE(fk.bad);
}

static void test_K05_results(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_store_backend_t bad;
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_network_t one[1];
  owlink_network_t nine[9];
  owlink_bssid_t group[1];
  owlink_config_t cfg;
  char long_pass[OWLINK_PASSWORD_MAX_LEN + 2U];
  size_t i;

  make_nets(nets, pins);
  for (i = 0U; i < 9U; i++)
  {
    nine[i] = nets[i % 8U];
  }

  /* open: NULL, a backend lacking a function or with a small slot, init() false, a read false
   * (the store stays closed), and *out empty after each. */
  fk_reset();
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_open(NULL, &b, NULL, NULL, &s_data), OWLINK_ERR_NULL);
  ASSERT_TRUE(data_empty(&s_data));
  /* One NULL argument closes an open store and empties a non-NULL out. */
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_open(&s_store, NULL, NULL, NULL, &s_data), OWLINK_ERR_NULL);
  ASSERT_TRUE(data_empty(&s_data));
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, NULL), OWLINK_ERR_NOT_INIT);
  for (i = 0U; i < 5U; i++)
  {
    bad = b;
    if (i == 0U)
    {
      bad.init = NULL;
    }
    else if (i == 1U)
    {
      bad.read = NULL;
    }
    else if (i == 2U)
    {
      bad.write = NULL;
    }
    else if (i == 3U)
    {
      bad.erase = NULL;
    }
    else
    {
      bad.slot_size = OWLINK_STORE_RECORD_SIZE - 1U;
    }
    (void)memset(&s_data, 0x5A, sizeof(s_data));
    ASSERT_EQ(owlink_store_open(&s_store, &bad, NULL, NULL, &s_data), OWLINK_ERR_PORT);
    ASSERT_TRUE(data_empty(&s_data));
  }
  (void)setup(true);
  fk.init_fail = true;
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_STORAGE);
  ASSERT_TRUE(data_empty(&s_data));
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, NULL), OWLINK_ERR_NOT_INIT);
  fk_clear_faults();
  fk.fail_read_call = fk.read_calls + 1;
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_STORAGE);
  ASSERT_TRUE(data_empty(&s_data));
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_ERR_NOT_INIT);
  fk_clear_faults();
  fk.fail_read_call = fk.read_calls + 5; /* the second pass's first read */
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_STORAGE);
  fk_clear_faults();
  fk_reset();
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_TRUE(data_empty(&s_data));

  /* save, in order: NULL, not opened, the list, the configuration and its strings. */
  ASSERT_EQ(owlink_store_save(NULL, nets, NULL, 1U, NULL), OWLINK_ERR_NULL);
  (void)memset(&s_store2, 0, sizeof(s_store2));
  ASSERT_EQ(owlink_store_save(&s_store2, nets, NULL, 1U, NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_store_save(&s_store, NULL, NULL, 1U, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 0U, NULL), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_store_save(&s_store, nine, NULL, NMAX + 1U, NULL), OWLINK_ERR_NETWORKS);
  one[0].ssid = "";
  one[0].password = NULL;
  ASSERT_EQ(owlink_store_save(&s_store, one, NULL, 1U, NULL), OWLINK_ERR_SSID);
  (void)memset(long_pass, 'p', OWLINK_PASSWORD_MAX_LEN + 1U);
  long_pass[OWLINK_PASSWORD_MAX_LEN + 1U] = '\0';
  one[0].ssid = "X";
  one[0].password = long_pass;
  ASSERT_EQ(owlink_store_save(&s_store, one, NULL, 1U, NULL), OWLINK_ERR_PASSWORD);
  (void)memset(group, 0, sizeof(group));
  group[0].addr[0] = 0x01U;
  ASSERT_EQ(owlink_store_save(&s_store, nets, group, 1U, NULL), OWLINK_ERR_BSSID);
  (void)owlink_config_defaults(&cfg);
  cfg.poll_period_ms = 0U;
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, &cfg), OWLINK_ERR_CONFIG);
  one[0].ssid = "";
  ASSERT_EQ(owlink_store_save(&s_store, one, NULL, 1U, &cfg), OWLINK_ERR_SSID);
  (void)owlink_config_defaults(&cfg);
  cfg_full(&cfg);
  cfg.inet_period_ms = 0U;
  s_host[OWLINK_STORE_HOST_MAX] = 'a';
  s_host[OWLINK_STORE_HOST_MAX + 1U] = '\0';
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, &cfg), OWLINK_ERR_CONFIG);
  cfg_full(&cfg);
  cfg.inet_period_ms = 0U;
  s_path[OWLINK_STORE_PATH_MAX] = 'p';
  s_path[OWLINK_STORE_PATH_MAX + 1U] = '\0';
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, &cfg), OWLINK_ERR_CONFIG);
  ASSERT_EQ(fk.write_calls, 0);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, NULL), OWLINK_OK);

  /* erase: NULL, not opened, then both slots gone. */
  ASSERT_EQ(owlink_store_erase(NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_store_erase(&s_store2), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
  ASSERT_EQ(s_store.current, -1);
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_FALSE(fk.bad);
}

static void test_K06_golden_bytes(void)
{
  static const char host[] = "example.com";
  owlink_store_backend_t b = fk_backend();
  owlink_network_t nets[2] = {{"home", "secret-pass"}, {"cafe", NULL}};
  owlink_bssid_t pins[2] = {{{0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U}}, {{0U}}};
  owlink_config_t cfg;
  const uint8_t *m;
  const uint32_t net0 = BODY + 475U;
  const uint8_t check[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

  ASSERT_EQ(owlink_store_crc32(0U, check, sizeof(check)), 0xCBF43926U);
  ASSERT_EQ(owlink_store_crc32(owlink_store_crc32(0U, check, 4U), &check[4], 5U), 0xCBF43926U);

  cfg_full(&cfg);
  cfg.inet_host = host;
  cfg.inet_path = "/generate_204";
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, 2U, &cfg), OWLINK_OK);
  m = fk.mem[0];
  ASSERT_TRUE(memcmp(m, "OWLS", 4U) == 0);
  ASSERT_EQ(m[4], 1);
  ASSERT_EQ(m[5], 0);
  ASSERT_EQ(m[6], 0x08); /* length 1800 */
  ASSERT_EQ(m[7], 0x07);
  ASSERT_EQ(get32(&m[8]), 1);
  ASSERT_EQ(get32(&m[BODY + 0U]), 40);       /* poll_period_ms */
  ASSERT_EQ(get32(&m[BODY + 60U]), 4500);    /* inet_timeout_ms */
  ASSERT_EQ(m[BODY + 64U], 0xBA);            /* roam_rssi_dbm -70 */
  ASSERT_EQ(m[BODY + 65U], 0xFF);
  ASSERT_EQ(m[BODY + 66U], 0x90);            /* inet_port 8080 */
  ASSERT_EQ(m[BODY + 67U], 0x1F);
  ASSERT_EQ(m[BODY + 73U], 1);               /* prefer_last */
  ASSERT_EQ(m[BODY + 86U], 8);               /* inet_dns_server */
  ASSERT_EQ(m[BODY + 90U], 0x07);            /* flags: configuration, host, path */
  ASSERT_EQ(m[BODY + 91U], 2);               /* count */
  ASSERT_TRUE(strcmp((const char *)&m[BODY + 92U], host) == 0);
  ASSERT_TRUE(strcmp((const char *)&m[BODY + 346U], "/generate_204") == 0);
  ASSERT_TRUE(strcmp((const char *)&m[net0], "home") == 0);
  ASSERT_TRUE(strcmp((const char *)&m[net0 + 33U], "secret-pass") == 0);
  ASSERT_EQ(m[net0 + 98U], 0x02);
  ASSERT_EQ(m[net0 + 103U], 0x55);
  ASSERT_EQ(m[net0 + 104U], 1);
  ASSERT_TRUE(strcmp((const char *)&m[net0 + 105U], "cafe") == 0);
  ASSERT_EQ(m[net0 + 105U + 104U], 0);
  ASSERT_EQ(m[BODY + 1315U], 0);
  ASSERT_EQ(m[BODY + 1316U], 0); /* values_len 0: no values */
  ASSERT_EQ(m[BODY + 1317U], 0);
  ASSERT_EQ(m[BODY + 1320U], 0);
  ASSERT_EQ(m[BODY + 1799U], 0);
  /* The same input gives the same record, CRC included (the twin checks the same constant). */
  ASSERT_EQ(get32(&m[12]), K06_CRC);
}

static void test_K07_backend_contract(void)
{
  owlink_store_backend_t b;
  owlink_network_t c = {"C", NULL};
  uint8_t before[SLOT_SIZE];
  int writes;

  /* A save writes once, after erasing its target, and leaves the other slot as it was. */
  (void)setup(false);
  (void)memcpy(before, fk.mem[0], SLOT_SIZE);
  writes = fk.write_calls;
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(fk.write_calls, writes + 1);
  ASSERT_TRUE(memcmp(before, fk.mem[0], SLOT_SIZE) == 0);

  /* Never-written bytes read as 0xFF past the record. */
  ASSERT_EQ(fk.mem[1][OWLINK_STORE_RECORD_SIZE], 0xFF);

  /* An erase() that changes only the header is enough. */
  b = setup(true);
  fk.erase_header_only = true;
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
  fk_clear_faults();
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_FALSE(fk.bad);
}

static void test_K08_core_checks(void)
{
  owlink_port_t port = full_port();
  owlink_config_t cfg;
  owlink_network_t nets[2] = {{"pinned", "p"}, {"", "q"}};
  owlink_bssid_t pins[2] = {{{0x02U, 1U, 2U, 3U, 4U, 5U}}, {{0U}}};
  owlink_bssid_t group[1] = {{{0x03U, 0U, 0U, 0U, 0U, 1U}}};
  owlink_network_t one[1] = {{"ok", "pw"}};
  char long_pass[OWLINK_PASSWORD_MAX_LEN + 2U];
  static const owlink_result_t storage[1] = {OWLINK_ERR_STORAGE};

  /* owlink_config_check(): owlink_init()'s codes. */
  ASSERT_EQ(owlink_config_check(NULL), OWLINK_ERR_NULL);
  (void)owlink_config_defaults(&cfg);
  ASSERT_EQ(owlink_config_check(&cfg), OWLINK_OK);
  cfg.poll_period_ms = 0U;
  ASSERT_EQ(owlink_config_check(&cfg), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_init(&s_mgr, &port, &cfg, "ok", "pw"), OWLINK_ERR_CONFIG);

  /* owlink_networks_check(): the count first, then each entry. */
  ASSERT_EQ(owlink_networks_check(NULL, NULL, 1U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_networks_check(one, NULL, 0U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_networks_check(one, NULL, OWLINK_NETWORKS_MAX + 1U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_networks_check(one, NULL, 1U), OWLINK_OK);
  ASSERT_EQ(owlink_networks_check(one, group, 1U), OWLINK_ERR_BSSID);
  (void)memset(long_pass, 'p', OWLINK_PASSWORD_MAX_LEN + 1U);
  long_pass[OWLINK_PASSWORD_MAX_LEN + 1U] = '\0';
  one[0].password = long_pass;
  ASSERT_EQ(owlink_networks_check(one, NULL, 1U), OWLINK_ERR_PASSWORD);
  ASSERT_EQ(owlink_init_networks(&s_mgr, &port, NULL, one, 1U), OWLINK_ERR_PASSWORD);

  /* init still checks each entry whole: entry 0's pin on a port without join_bssid comes
   * before entry 1's empty SSID. */
  port.join_bssid = NULL;
  ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &port, NULL, nets, pins, 2U),
            OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_networks_check(nets, pins, 2U), OWLINK_ERR_SSID);

  ASSERT_TRUE(strcmp(owlink_result_name(OWLINK_ERR_STORAGE), "ERR_STORAGE") == 0);
  ASSERT_EQ(storage[0], 16);
  ASSERT_TRUE(strcmp(owlink_result_name((owlink_result_t)17), "?") == 0);
}

/* K09's callback: how it behaves, and what it saw. */
static int s_default_calls;
static void *s_default_user;
static int s_default_mode; /* 0 fills; 1 fills, then fails; 2 bad data; 3 OK without filling */
static owlink_store_data_t s_data2;

/* The defaults, built in locals (so the copy must not point at them). */
static owlink_result_t app_owlink_store_load_default(void *user, owlink_store_data_t *out)
{
  char ssid0[8] = "D0";
  char pass0[8] = "pd0";
  char host[16] = "example.com";
  owlink_network_t nets[2];
  owlink_bssid_t pins[2] = {{{0x02U, 0x10U, 0x20U, 0x30U, 0x40U, 0x50U}}, {{0U}}};
  owlink_config_t cfg;
  owlink_result_t result = OWLINK_OK;

  s_default_calls++;
  s_default_user = user;
  nets[0].ssid = ssid0;
  nets[0].password = pass0;
  nets[1].ssid = "D1";
  nets[1].password = NULL;
  (void)owlink_config_defaults(&cfg);
  cfg.cooldown_ms = 60000U;
  cfg.inet_host = host;
  if (s_default_mode == 2)
  {
    nets[1].ssid = "";
  }
  if (s_default_mode != 3)
  {
    result = owlink_store_data_fill(out, nets, pins, 2U, &cfg);
  }
  if (s_default_mode == 1)
  {
    result = OWLINK_ERR_CONFIG;
  }
  (void)memset(ssid0, 'x', sizeof(ssid0) - 1U);
  (void)memset(pass0, 'x', sizeof(pass0) - 1U);
  (void)memset(host, 'x', sizeof(host) - 1U);
  return result;
}

static void test_K09_defaults(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_network_t nine[9];
  owlink_network_t one[1];
  owlink_bssid_t group[1] = {{{0x01U, 0U, 0U, 0U, 0U, 0U}}};
  owlink_config_t cfg;
  int marker = 0;
  int calls;
  size_t i;

  make_nets(nets, pins);
  for (i = 0U; i < 9U; i++)
  {
    nine[i] = nets[i % 8U];
  }

  /* Nothing stored: ERR_NO_ENTRY with a copy of the defaults (the callback's locals gone),
   * sequence 0, the store open. */
  fk_reset();
  s_default_mode = 0;
  s_default_calls = 0;
  ASSERT_EQ(owlink_store_open(&s_store, &b, app_owlink_store_load_default, &marker, &s_data),
            OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(s_default_calls, 1);
  ASSERT_TRUE(s_default_user == &marker);
  ASSERT_EQ(s_data.count, 2);
  ASSERT_EQ(s_data.sequence, 0);
  ASSERT_TRUE(s_data.networks[0].ssid == s_data.ssid[0]);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, "D0") == 0);
  ASSERT_TRUE(strcmp(s_data.networks[0].password, "pd0") == 0);
  ASSERT_TRUE(s_data.networks[1].password == NULL);
  ASSERT_EQ(s_data.bssids[0].addr[5], 0x50);
  ASSERT_TRUE(s_data.has_config);
  ASSERT_EQ(s_data.config.cooldown_ms, 60000);
  ASSERT_TRUE(s_data.config.inet_host == s_data.inet_host);
  ASSERT_TRUE(strcmp(s_data.config.inet_host, "example.com") == 0);
  ASSERT_EQ(fk.write_calls, 0); /* never saved by open */

  /* The copy equals a save and a load of the same input, but for the sequence. */
  ASSERT_EQ(owlink_store_save(&s_store, s_data.networks, s_data.bssids, s_data.count,
                              &s_data.config),
            OWLINK_OK);
  s_default_mode = 0;
  ASSERT_EQ(app_owlink_store_load_default(NULL, &s_data2), OWLINK_OK);
  calls = s_default_calls;
  ASSERT_EQ(owlink_store_open(&s_store2, &b, app_owlink_store_load_default, NULL, &s_data),
            OWLINK_OK);
  ASSERT_EQ(s_default_calls, calls); /* a valid record: not called */
  ASSERT_EQ(s_data.count, s_data2.count);
  for (i = 0U; i < s_data.count; i++)
  {
    ASSERT_TRUE(text_same(s_data.networks[i].ssid, s_data2.networks[i].ssid));
    ASSERT_TRUE(text_same(s_data.networks[i].password, s_data2.networks[i].password));
    ASSERT_TRUE(memcmp(s_data.bssids[i].addr, s_data2.bssids[i].addr, 6U) == 0);
  }
  ASSERT_TRUE(cfg_same(&s_data.config, &s_data2.config));
  ASSERT_TRUE(s_data.has_config == s_data2.has_config);
  ASSERT_EQ(s_data.sequence, 1);
  ASSERT_EQ(s_data2.sequence, 0);

  /* Only a record whose CRC fails: called. No callback: count 0. */
  (void)setup(false);
  fk.mem[0][BODY + 3U] ^= 0x40U;
  calls = s_default_calls;
  ASSERT_EQ(owlink_store_open(&s_store2, &b, app_owlink_store_load_default, NULL, &s_data),
            OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(s_default_calls, calls + 1);
  ASSERT_EQ(s_data.count, 2);
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_TRUE(data_empty(&s_data));

  /* A callback that fills and then fails, one that passes bad data, one that fills nothing:
   * ERR_NO_ENTRY, count 0, and the store still saves. */
  for (s_default_mode = 1; s_default_mode <= 3; s_default_mode++)
  {
    fk_reset();
    ASSERT_EQ(owlink_store_open(&s_store, &b, app_owlink_store_load_default, NULL, &s_data),
              OWLINK_ERR_NO_ENTRY);
    ASSERT_TRUE(data_empty(&s_data));
    ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, NULL), OWLINK_OK);
  }

  /* A read false: ERR_STORAGE, the callback not called. */
  (void)setup(true);
  fk.fail_read_call = fk.read_calls + 1;
  calls = s_default_calls;
  ASSERT_EQ(owlink_store_open(&s_store2, &b, app_owlink_store_load_default, NULL, &s_data),
            OWLINK_ERR_STORAGE);
  ASSERT_EQ(s_default_calls, calls);
  fk_clear_faults();

  /* owlink_store_data_fill(): the save's checks in order, *out empty after each error. */
  (void)owlink_config_defaults(&cfg);
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_data_fill(NULL, nets, NULL, 1U, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_store_data_fill(&s_data, NULL, NULL, 1U, NULL), OWLINK_ERR_NULL);
  ASSERT_TRUE(data_empty(&s_data));
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_data_fill(&s_data, nets, NULL, 0U, NULL), OWLINK_ERR_NETWORKS);
  ASSERT_TRUE(data_empty(&s_data));
  ASSERT_EQ(owlink_store_data_fill(&s_data, nine, NULL, NMAX + 1U, NULL), OWLINK_ERR_NETWORKS);
  one[0].ssid = "";
  one[0].password = NULL;
  ASSERT_EQ(owlink_store_data_fill(&s_data, one, NULL, 1U, NULL), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_store_data_fill(&s_data, nets, group, 1U, NULL), OWLINK_ERR_BSSID);
  cfg.poll_period_ms = 0U;
  ASSERT_EQ(owlink_store_data_fill(&s_data, nets, NULL, 1U, &cfg), OWLINK_ERR_CONFIG);
  cfg_full(&cfg);
  cfg.inet_period_ms = 0U;
  s_host[OWLINK_STORE_HOST_MAX] = 'a';
  s_host[OWLINK_STORE_HOST_MAX + 1U] = '\0';
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_data_fill(&s_data, nets, NULL, 1U, &cfg), OWLINK_ERR_CONFIG);
  ASSERT_TRUE(data_empty(&s_data));
  ASSERT_EQ(owlink_store_data_fill(&s_data, nets, pins, NMAX, NULL), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  ASSERT_FALSE(s_data.has_config);
  ASSERT_FALSE(fk.bad);
}

/* K10: reload reads the open store again, as open does, without init() or defaults; a read that
 * fails leaves the store open as it was. */
static void test_K10_reload(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_store_t closed;
  owlink_config_t cfg;
  int init_calls;
  int8_t current;
  uint32_t highest;
  size_t n3 = (NMAX < 3U) ? NMAX : 3U;

  make_nets(nets, pins);
  (void)owlink_config_defaults(&cfg);
  cfg.cooldown_ms = 45000U;

  /* NULL and not opened. */
  ASSERT_EQ(owlink_store_reload(NULL, &s_data), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_store_reload(&s_store, NULL), OWLINK_ERR_NULL);
  (void)memset(&closed, 0, sizeof(closed));
  s_data.count = 5U;
  ASSERT_EQ(owlink_store_reload(&closed, &s_data), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(s_data.count, 0);

  /* Nothing stored: ERR_NO_ENTRY, no defaults, the store open, no init() call. */
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  init_calls = fk.init_calls;
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(fk.init_calls, init_calls);
  ASSERT_EQ(s_data.count, 0);
  ASSERT_TRUE(s_store.opened);
  ASSERT_EQ(s_store.current, -1);

  /* A save, then reload: what was saved, the current slot and the sequence as open gives. */
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, n3, &cfg), OWLINK_OK);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_OK);
  ASSERT_EQ(s_data.count, n3);
  ASSERT_EQ(s_data.sequence, 1);
  ASSERT_TRUE(s_data.has_config);
  ASSERT_EQ(s_data.config.cooldown_ms, 45000);
  ASSERT_TRUE(strcmp(s_data.networks[n3 - 1U].ssid, nets[n3 - 1U].ssid) == 0);
  ASSERT_TRUE(memcmp(s_data.bssids[n3 - 1U].addr, pins[n3 - 1U].addr, 6U) == 0);
  ASSERT_EQ(s_store.current, 0);
  ASSERT_EQ(s_store.highest, 1);

  /* A second save, then a reload that fails at its first read: ERR_STORAGE, out empty, the
   * store still open with its current slot and highest sequence; the next save writes the slot
   * it would have, with the next sequence. */
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, 2U, NULL), OWLINK_OK);
  current = s_store.current;
  highest = s_store.highest;
  ASSERT_EQ(current, 1);
  ASSERT_EQ(highest, 2);
  fk.fail_read_call = fk.read_calls + 1;
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_ERR_STORAGE);
  ASSERT_EQ(s_data.count, 0);
  ASSERT_FALSE(s_data.has_config);
  ASSERT_TRUE(s_store.opened);
  ASSERT_EQ(s_store.current, current);
  ASSERT_EQ(s_store.highest, highest);
  fk_clear_faults();
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(s_store.current, 0);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_OK);
  ASSERT_EQ(s_data.count, 1);
  ASSERT_EQ(s_data.sequence, 3);
  ASSERT_FALSE(s_data.has_config);

  /* A read failing later (the second slot's): the same. */
  fk.fail_read_call = fk.read_calls + 4;
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_ERR_STORAGE);
  ASSERT_EQ(s_store.current, 0);
  ASSERT_EQ(s_store.highest, 3);
  fk_clear_faults();

  /* An erase, then reload: ERR_NO_ENTRY, nothing current, the highest sequence kept (never
   * lowered once open), so the next save writes a new one. */
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(s_store.current, -1);
  ASSERT_EQ(s_store.highest, 3);
  ASSERT_EQ(owlink_store_save(&s_store, nets, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(s_store.highest, 4);
  ASSERT_EQ(owlink_store_reload(&s_store, &s_data), OWLINK_OK);
  ASSERT_EQ(s_data.sequence, 4);
  ASSERT_FALSE(fk.bad);
}

/*=======================================================================================
 * K11: the application's values, edits, the network limit and the sequence rules
 *=======================================================================================*/

/* The values block of a slot: its length, and whether its bytes are @p want (@p n bytes). */
static uint16_t slot_values_len(uint8_t slot)
{
  const uint8_t *m = fk.mem[slot];

  return (uint16_t)(m[BODY + 1316U] | (m[BODY + 1317U] << 8));
}

static bool slot_values_are(uint8_t slot, const char *want, size_t n)
{
  return (slot_values_len(slot) == n) && (memcmp(&fk.mem[slot][BODY + 1320U], want, n) == 0) &&
         (fk.mem[slot][BODY + 1320U + n] == 0U);
}

static void edit_init(owlink_store_edit_t *e)
{
  (void)memset(e, 0, sizeof(*e));
}

/* Values: read_values(), owlink_store_value(), their bytes, a plain save keeping them. */
static void test_K11a_values(void)
{
  static const char want[] = "broker\0mqtt.local\0empty\0\0name\0kitchen\0";
  owlink_store_backend_t b = fk_backend();
  owlink_network_t a = {"A", "passA"};
  owlink_network_t c = {"C", NULL};
  owlink_store_values_t v;
  owlink_store_value_t set[3] = {{"name", "kitchen"}, {"broker", "mqtt.local"}, {"empty", ""}};
  owlink_store_edit_t e;
  int8_t slot;

  /* NULL, not open, nothing stored; out empty each time. */
  (void)memset(&v, 0x5A, sizeof(v));
  ASSERT_EQ(owlink_store_read_values(NULL, &v), OWLINK_ERR_NULL);
  ASSERT_EQ(v.len, 0);
  ASSERT_EQ(v.area[0], 0);
  (void)memset(&s_store2, 0, sizeof(s_store2));
  ASSERT_EQ(owlink_store_read_values(&s_store2, NULL), OWLINK_ERR_NOT_INIT);
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  (void)memset(&v, 0x5A, sizeof(v));
  ASSERT_EQ(owlink_store_read_values(&s_store, &v), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(v.len, 0);
  ASSERT_EQ(owlink_store_read_values(&s_store, NULL), OWLINK_ERR_NO_ENTRY);

  /* A save has none. */
  ASSERT_EQ(owlink_store_save(&s_store, &a, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(owlink_store_read_values(&s_store, &v), OWLINK_OK);
  ASSERT_EQ(v.len, 0);
  ASSERT_TRUE(owlink_store_value(&v, "name") == NULL);
  ASSERT_EQ(slot_values_len(0U), 0);

  /* An edit setting three, in any order: written sorted by key, the rest zero. */
  edit_init(&e);
  e.set = set;
  e.set_count = 3U;
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, &v), OWLINK_OK);
  ASSERT_EQ(v.len, sizeof(want) - 1U);
  ASSERT_TRUE(memcmp(v.area, want, sizeof(want) - 1U) == 0);
  ASSERT_EQ(v.area[sizeof(want) - 1U], 0);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "name"), "kitchen") == 0);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "broker"), "mqtt.local") == 0);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "empty"), "") == 0);
  ASSERT_TRUE(owlink_store_value(&v, "nope") == NULL);
  ASSERT_TRUE(owlink_store_value(&v, "nam") == NULL);
  ASSERT_TRUE(owlink_store_value(NULL, "name") == NULL);
  ASSERT_TRUE(owlink_store_value(&v, NULL) == NULL);
  ASSERT_EQ(s_data.count, 1);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, "A") == 0);
  ASSERT_EQ(s_data.sequence, 2);
  slot = s_store.current;
  ASSERT_EQ(slot, 1);
  ASSERT_TRUE(slot_values_are(1U, want, sizeof(want) - 1U));
  ASSERT_EQ(fk.mem[1][BODY + 1318U], 0);
  ASSERT_EQ(fk.mem[1][BODY + 1319U], 0);
  /* 1816 bytes written, nothing past them. */
  ASSERT_EQ(fk.mem[1][OWLINK_STORE_RECORD_SIZE], 0xFF);

  /* A plain save keeps them, with a configuration too. */
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_TRUE(slot_values_are(0U, want, sizeof(want) - 1U));
  ASSERT_EQ(owlink_store_read_values(&s_store, &v), OWLINK_OK);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "broker"), "mqtt.local") == 0);

  /* Another store on the same backend reads them. */
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_OK);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, "C") == 0);
  ASSERT_EQ(owlink_store_read_values(&s_store2, &v), OWLINK_OK);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "name"), "kitchen") == 0);

  /* NULL removes a key; replacing changes its value in place. */
  set[0].key = "empty";
  set[0].value = NULL;
  set[1].key = "name";
  set[1].value = "hall";
  e.set_count = 2U;
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, NULL, &v), OWLINK_OK);
  ASSERT_TRUE(owlink_store_value(&v, "empty") == NULL);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "name"), "hall") == 0);
  ASSERT_TRUE(slot_values_are((uint8_t)s_store2.current, "broker\0mqtt.local\0name\0hall\0", 28U));

  /* After an erase nothing is current. */
  ASSERT_EQ(owlink_store_erase(&s_store2), OWLINK_OK);
  ASSERT_EQ(owlink_store_read_values(&s_store2, &v), OWLINK_ERR_NO_ENTRY);
  ASSERT_FALSE(fk.bad);
}

/* The edit's results in their order, and out and vout untouched on each failure. */
static void test_K11b_edit_results(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t a = {"A", "passA"};
  owlink_network_t bad_ssid = {"", NULL};
  owlink_network_t n65 = {"X", NULL};
  owlink_bssid_t group = {{0x01U, 0U, 0U, 0U, 0U, 0U}};
  char long_pass[OWLINK_PASSWORD_MAX_LEN + 2U];
  char long_value[OWLINK_STORE_VALUE_MAX + 2U];
  const char *keep_bad[1] = {"Bad"};
  owlink_store_value_t set[17];
  owlink_store_edit_t e;
  owlink_store_data_t before;
  owlink_store_values_t v;
  owlink_store_values_t vbefore;
  size_t k;

  for (k = 0U; k < 17U; k++)
  {
    set[k].key = "k";
    set[k].value = "v";
  }
  (void)memset(long_pass, 'p', OWLINK_PASSWORD_MAX_LEN + 1U);
  long_pass[OWLINK_PASSWORD_MAX_LEN + 1U] = '\0';
  n65.password = long_pass;
  (void)memset(long_value, 'v', OWLINK_STORE_VALUE_MAX + 1U);
  long_value[OWLINK_STORE_VALUE_MAX + 1U] = '\0';
  (void)memset(&before, 0x5A, sizeof(before));
  (void)memset(&vbefore, 0x5A, sizeof(vbefore));

  /* NULL first, whatever else is wrong. */
  edit_init(&e);
  ASSERT_EQ(owlink_store_edit(NULL, &e, NULL, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_store_edit(&s_store, NULL, NULL, NULL), OWLINK_ERR_NULL);
  (void)memset(&s_store2, 0, sizeof(s_store2));
  e.op = OWLINK_STORE_EDIT_FIRST;
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, NULL, NULL), OWLINK_ERR_NULL);
  edit_init(&e);
  e.set_count = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, NULL, NULL), OWLINK_ERR_NULL);
  edit_init(&e);
  e.keep_count = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, NULL, NULL), OWLINK_ERR_NULL);
  /* Then not open, before a bad value. */
  edit_init(&e);
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, NULL, NULL), OWLINK_ERR_NOT_INIT);
  e.op = 4U;
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, NULL, NULL), OWLINK_ERR_NOT_INIT);

  /* CONFIG: an op, the counts, a key, a value; the network's own result. */
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, &a, NULL, 1U, NULL), OWLINK_OK);
  edit_init(&e);
  e.op = 4U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &before, &vbefore), OWLINK_ERR_CONFIG);
  edit_init(&e);
  e.set = set;
  e.set_count = 17U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  edit_init(&e);
  e.keep = keep_bad;
  e.keep_count = 17U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  e.keep_count = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  edit_init(&e);
  e.set = set;
  e.set_count = 1U;
  set[0].key = "Name";
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  set[0].key = "";
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  set[0].key = "sixteen_chars_xx";
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  set[0].key = "fifteen_chars_x";
  set[0].value = long_value;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  set[0].value = "\xC0\x80";
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  set[0].value = long_value; /* 64 bytes, with a stale sequence: CONFIG comes first */
  e.sequence = s_store.highest + 7U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  e.sequence = 0U;
  long_value[OWLINK_STORE_VALUE_MAX] = '\0';
  set[0].value = long_value; /* 63 bytes: fine */
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_OK);
  ASSERT_EQ(v.len, 15U + 1U + 63U + 1U);
  edit_init(&e);
  e.op = OWLINK_STORE_EDIT_FIRST;
  e.net = &bad_ssid;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_SSID);
  e.net = &n65;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_PASSWORD);
  e.net = &a;
  e.bssid = &group;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_BSSID);

  /* STORAGE: the current slot unreadable and the rescan's first read failing; the store as it
   * was. */
  edit_init(&e);
  fk.flip_read_slot = s_store.current;
  fk.fail_read_call = fk.read_calls + 3;
  {
    int8_t current = s_store.current;
    uint32_t highest = s_store.highest;

    (void)memset(&s_data, 0x5A, sizeof(s_data));
    (void)memset(&v, 0x5A, sizeof(v));
    ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, &v), OWLINK_ERR_STORAGE);
    ASSERT_TRUE(memcmp(&s_data, &before, sizeof(before)) == 0);
    ASSERT_TRUE(memcmp(&v, &vbefore, sizeof(v)) == 0);
    ASSERT_EQ(s_store.current, current);
    ASSERT_EQ(s_store.highest, highest);
  }
  fk_clear_faults();

  /* STALE: another sequence; then nothing stored with a sequence. */
  e.sequence = s_store.highest + 7U;
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_ERR_STALE);
  ASSERT_TRUE(memcmp(&s_data, &before, sizeof(before)) == 0);
  e.sequence = s_store.highest;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_OK);
  ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
  e.sequence = 5U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_STALE);

  /* NO_ENTRY: nothing stored and not FIRST; FIRST then makes a record of that network alone. */
  e.sequence = 0U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_NO_ENTRY);
  e.op = OWLINK_STORE_EDIT_MOVE;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_NO_ENTRY);
  edit_init(&e);
  e.op = OWLINK_STORE_EDIT_FIRST;
  e.net = &a;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, &v), OWLINK_OK);
  ASSERT_EQ(s_data.count, 1);
  ASSERT_FALSE(s_data.has_config);
  ASSERT_EQ(v.len, 0);

  /* After an erase, the erased record's sequence is stale too. */
  {
    uint32_t old = s_store.highest;

    ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
    edit_init(&e);
    e.op = OWLINK_STORE_EDIT_FIRST;
    e.net = &a;
    e.sequence = old;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_STALE);
    e.sequence = 0U;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_OK);
  }

  /* An index out of range: CONFIG; forgetting the only network: NETWORKS; both untouched. */
  edit_init(&e);
  e.op = OWLINK_STORE_EDIT_MOVE;
  e.i = 0U;
  e.j = 1U;
  (void)memset(&s_data, 0x5A, sizeof(s_data));
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_ERR_CONFIG);
  ASSERT_TRUE(memcmp(&s_data, &before, sizeof(before)) == 0);
  e.op = OWLINK_STORE_EDIT_FORGET;
  e.i = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  e.i = 0U;
  (void)memset(&v, 0x5A, sizeof(v));
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_ERR_NETWORKS);
  ASSERT_TRUE(memcmp(&v, &vbefore, sizeof(v)) == 0);

  /* A write that fails: STORAGE, the slot erased, current and highest kept, out untouched. */
  edit_init(&e);
  fk.write_false = true;
  {
    int8_t current = s_store.current;
    uint32_t highest = s_store.highest;

    (void)memset(&s_data, 0x5A, sizeof(s_data));
    ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_ERR_STORAGE);
    ASSERT_TRUE(memcmp(&s_data, &before, sizeof(before)) == 0);
    ASSERT_EQ(s_store.current, current);
    ASSERT_EQ(s_store.highest, highest);
    ASSERT_EQ(fk.mem[(current == 0) ? 1 : 0][0], 0xFF);
  }
  fk_clear_faults();
  ASSERT_FALSE(fk.bad);
}

/* The network steps, pins moving with their networks, the configuration and values kept. */
static void test_K11c_edit_networks(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_network_t fresh = {"fresh", "pw"};
  owlink_bssid_t fresh_pin = {{0x02U, 1U, 2U, 3U, 4U, 5U}};
  owlink_config_t cfg;
  owlink_store_value_t set[1] = {{"name", "x"}};
  owlink_store_edit_t e;
  owlink_store_values_t v;
  size_t i;

  make_nets(nets, pins);
  cfg_full(&cfg);
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, &cfg), OWLINK_OK);
  edit_init(&e);
  e.set = set;
  e.set_count = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_OK);

  /* MOVE the last to the front, then back: the order, the pins, the configuration, the values. */
  edit_init(&e);
  e.op = OWLINK_STORE_EDIT_MOVE;
  e.i = (uint8_t)(NMAX - 1U);
  e.j = 0U;
  e.sequence = s_store.highest;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, &v), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, nets[NMAX - 1U].ssid) == 0);
  ASSERT_TRUE(memcmp(s_data.bssids[0].addr, pins[NMAX - 1U].addr, 6U) == 0);
  for (i = 1U; i < NMAX; i++)
  {
    ASSERT_TRUE(strcmp(s_data.networks[i].ssid, nets[i - 1U].ssid) == 0);
    ASSERT_TRUE(text_same(s_data.networks[i].password, nets[i - 1U].password));
    ASSERT_TRUE(memcmp(s_data.bssids[i].addr, pins[i - 1U].addr, 6U) == 0);
  }
  ASSERT_TRUE(s_data.has_config);
  ASSERT_TRUE(cfg_same(&s_data.config, &cfg));
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "name"), "x") == 0);
  e.i = 0U;
  e.j = (uint8_t)(NMAX - 1U);
  e.sequence = s_store.highest;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_OK);
  for (i = 0U; i < NMAX; i++)
  {
    ASSERT_TRUE(strcmp(s_data.networks[i].ssid, nets[i].ssid) == 0);
  }
  /* Onto itself: a save all the same. */
  e.i = 1U;
  e.j = 1U;
  e.sequence = 0U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_OK);

  /* FORGET the first: the rest move up, the entries past the count zero. */
  edit_init(&e);
  e.op = OWLINK_STORE_EDIT_FORGET;
  e.i = 0U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX - 1U);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, nets[1].ssid) == 0);
  {
    const uint8_t *m = fk.mem[s_store.current];
    uint32_t past = BODY + 475U + (uint32_t)(105U * (NMAX - 1U));

    ASSERT_EQ(m[BODY + 91U], NMAX - 1U);
    ASSERT_EQ(m[past], 0);
    ASSERT_EQ(m[past + 104U], 0);
  }

  /* FIRST: a new one goes first; then the same SSID moves to the front, not doubled. */
  edit_init(&e);
  e.op = OWLINK_STORE_EDIT_FIRST;
  e.net = &fresh;
  e.bssid = &fresh_pin;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, "fresh") == 0);
  ASSERT_TRUE(strcmp(s_data.networks[0].password, "pw") == 0);
  ASSERT_TRUE(memcmp(s_data.bssids[0].addr, fresh_pin.addr, 6U) == 0);
  e.net = &nets[NMAX - 1U];
  e.bssid = NULL;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, NULL), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, nets[NMAX - 1U].ssid) == 0);
  ASSERT_TRUE(memcmp(s_data.bssids[0].addr, "\0\0\0\0\0\0", 6U) == 0);
  ASSERT_TRUE(strcmp(s_data.networks[1].ssid, "fresh") == 0);
  for (i = 2U; i < NMAX; i++)
  {
    ASSERT_TRUE(strcmp(s_data.networks[i].ssid, nets[i - 1U].ssid) == 0);
  }
  /* Full, a new one: the last is dropped. */
  e.net = &nets[0];
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, &v), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  ASSERT_TRUE(strcmp(s_data.networks[0].ssid, nets[0].ssid) == 0);
  ASSERT_TRUE(strcmp(s_data.networks[NMAX - 1U].ssid,
                     (NMAX >= 4U) ? nets[NMAX - 3U].ssid
                                  : ((NMAX == 3U) ? "fresh" : nets[NMAX - 1U].ssid)) == 0);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "name"), "x") == 0);
  ASSERT_TRUE(cfg_same(&s_data.config, &cfg));
  ASSERT_EQ(s_store.record.body.count, NMAX); /* dropped from the record, not only the copy */
  ASSERT_FALSE(fk.bad);
}

/* make_room and keep; values filling the area exactly. */
static void test_K11d_make_room(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t a = {"A", NULL};
  char v63[OWLINK_STORE_VALUE_MAX + 1U];
  static const char *const fill_keys[6] = {"a1", "a2", "a3", "b1", "field", "z9"};
  const char *keep[1] = {"a1"};
  owlink_store_value_t set[6];
  owlink_store_value_t one[1];
  owlink_store_edit_t e;
  owlink_store_values_t v;
  size_t k;

  (void)memset(v63, 'v', OWLINK_STORE_VALUE_MAX);
  v63[OWLINK_STORE_VALUE_MAX] = '\0';
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, &a, NULL, 1U, NULL), OWLINK_OK);

  /* Six pairs of 2 to 5 byte keys (15 in all) and 63-byte values: 15 + 6 * 65 = 405 bytes. */
  for (k = 0U; k < 6U; k++)
  {
    set[k].key = fill_keys[k];
    set[k].value = v63;
  }
  edit_init(&e);
  e.set = set;
  e.set_count = 6U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_OK);
  ASSERT_EQ(v.len, 405U);

  /* A 15-byte key with a 63-byte value (80 bytes) doesn't fit in what is left. */
  one[0].key = "fifteen_chars_x";
  one[0].value = v63;
  edit_init(&e);
  e.set = one;
  e.set_count = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
  /* make_room removes the last key in neither set nor keep: z9 ("field" kept). */
  {
    const char *keep2[2] = {"field", "a1"};

    e.make_room = true;
    e.keep = keep2;
    e.keep_count = 2U;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_OK);
    ASSERT_TRUE(owlink_store_value(&v, "z9") == NULL);
    ASSERT_TRUE(owlink_store_value(&v, "field") != NULL);
    ASSERT_TRUE(owlink_store_value(&v, "a1") != NULL);
    ASSERT_TRUE(owlink_store_value(&v, "b1") != NULL);
    ASSERT_TRUE(owlink_store_value(&v, "fifteen_chars_x") != NULL);
  }
  /* Nothing removable left beyond what keep holds: no room is CONFIG. */
  {
    const char *keep_all[6] = {"a1", "a2", "a3", "b1", "field", "fifteen_chars_x"};

    one[0].key = "zz_second_long";
    e.keep = keep_all;
    e.keep_count = 6U;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_ERR_CONFIG);
    e.keep = keep;
    e.keep_count = 1U;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_OK);
    ASSERT_TRUE(owlink_store_value(&v, "a1") != NULL); /* kept */
    ASSERT_TRUE(owlink_store_value(&v, "fifteen_chars_x") == NULL); /* the last unnamed */
    ASSERT_TRUE(owlink_store_value(&v, "zz_second_long") != NULL);
    ASSERT_TRUE(v.len <= OWLINK_STORE_VALUES_MAX);
  }
  /* Six fields of the longest key and value fill the area exactly, whatever was there. */
  {
    static const char *const keys[6] = {"k00000000000001", "k00000000000002", "k00000000000003",
                                        "k00000000000004", "k00000000000005", "k00000000000006"};

    for (k = 0U; k < 6U; k++)
    {
      set[k].key = keys[k];
      set[k].value = v63;
    }
    edit_init(&e);
    e.set = set;
    e.set_count = 6U;
    e.keep = keys;
    e.keep_count = 6U;
    e.make_room = true;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_OK);
    ASSERT_EQ(v.len, OWLINK_STORE_VALUES_MAX);
    ASSERT_EQ(slot_values_len((uint8_t)s_store.current), OWLINK_STORE_VALUES_MAX);
    /* From an empty area, without make_room: they fit exactly too. */
    ASSERT_EQ(owlink_store_erase(&s_store), OWLINK_OK);
    ASSERT_EQ(owlink_store_save(&s_store, &a, NULL, 1U, NULL), OWLINK_OK);
    e.keep = NULL;
    e.keep_count = 0U;
    e.make_room = false;
    ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, &v), OWLINK_OK);
    ASSERT_EQ(v.len, OWLINK_STORE_VALUES_MAX);
  }
  ASSERT_FALSE(fk.bad);
}

/* The sequence: never 0, never lowered by a rescan; a bad current slot rescanned. */
static void test_K11e_sequence_and_rescan(void)
{
  owlink_store_backend_t b;
  owlink_network_t c = {"C", NULL};
  owlink_store_value_t set[1] = {{"name", "old"}};
  owlink_store_edit_t e;
  owlink_store_values_t v;

  /* After 0xFFFFFFFF comes 1, and it loads as the later record. */
  b = setup(false);
  set_seq(0U, 0xFFFFFFFFU);
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_OK);
  ASSERT_EQ(s_store.highest, 0xFFFFFFFFU);
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(get32(&fk.mem[1][8]), 1);
  ASSERT_TRUE(loads(&b, "C"));

  /* A current slot gone bad: save rescans, keeps the older slot's values, and writes a
   * sequence past the highest seen (never a repeat). */
  b = setup(false); /* A in slot 0, sequence 1 */
  edit_init(&e);
  e.set = set;
  e.set_count = 1U;
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_OK); /* slot 1, sequence 2 */
  set[0].value = "new";
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_OK); /* slot 0, sequence 3 */
  ASSERT_EQ(s_store.current, 0);
  fk.mem[0][BODY + 40U] ^= 0x01U; /* its CRC no longer passes */
  ASSERT_EQ(owlink_store_save(&s_store, &c, NULL, 1U, NULL), OWLINK_OK);
  ASSERT_EQ(s_store.highest, 4);
  ASSERT_EQ(get32(&fk.mem[0][8]), 4); /* slot 1 was current after the rescan */
  ASSERT_EQ(owlink_store_read_values(&s_store, &v), OWLINK_OK);
  ASSERT_TRUE(strcmp(owlink_store_value(&v, "name"), "old") == 0);

  /* A bad values block in the current slot: the same through an edit. */
  b = setup(false);
  ASSERT_EQ(owlink_store_edit(&s_store, &e, NULL, NULL), OWLINK_OK); /* slot 1 "new" */
  fk.mem[1][BODY + 1316U] = 0xFFU; /* values_len 255: the zeros past the pair are an empty key */
  fix_crc(1U);
  edit_init(&e);
  ASSERT_EQ(owlink_store_edit(&s_store, &e, &s_data, &v), OWLINK_OK);
  ASSERT_EQ(v.len, 0); /* slot 0's record had none */
  ASSERT_EQ(s_store.highest, 3);
  ASSERT_FALSE(fk.bad);
}

/* A values block breaking a rule makes the record invalid; slot 0 loads instead. */
static void test_K11f_bad_blocks(void)
{
  static const char *const blocks[8] = {
      "Name\0x\0",          /* a capital */
      "b\0x\0a\0y\0",       /* keys not increasing */
      "a\0x\0a\0y\0",       /* a key twice */
      "\0x\0",              /* an empty key */
      "a\0\xC0\x80\0",      /* an overlong form */
      "a\0x",               /* no NUL at the end */
      "sixteen_chars_xx\0x\0",
      "a\0x\0b"};           /* a pair cut short */
  static const uint8_t lens[8] = {7U, 8U, 8U, 3U, 5U, 3U, 19U, 6U};
  owlink_store_backend_t b;
  size_t k;

  for (k = 0U; k < 8U; k++)
  {
    b = setup(true);
    fk.mem[1][BODY + 1316U] = lens[k];
    fk.mem[1][BODY + 1317U] = 0U;
    (void)memcpy(&fk.mem[1][BODY + 1320U], blocks[k], lens[k]);
    fix_crc(1U);
    ASSERT_TRUE(loads(&b, "A"));
  }
  /* 480 bytes exactly, valid: loads. A length of 481: invalid. */
  b = setup(true);
  {
    uint8_t *area = &fk.mem[1][BODY + 1320U];
    size_t at = 0U;
    int n = 0;

    while (at + 80U <= OWLINK_STORE_VALUES_MAX)
    {
      (void)snprintf((char *)&area[at], 16U, "k%014d", n);
      (void)memset(&area[at + 16U], 'v', 63U);
      area[at + 79U] = 0U;
      at += 80U;
      n++;
    }
    fk.mem[1][BODY + 1316U] = (uint8_t)(OWLINK_STORE_VALUES_MAX & 0xFFU);
    fk.mem[1][BODY + 1317U] = (uint8_t)(OWLINK_STORE_VALUES_MAX >> 8);
    fix_crc(1U);
    ASSERT_TRUE(loads(&b, "B"));
    fk.mem[1][BODY + 1316U] = (uint8_t)((OWLINK_STORE_VALUES_MAX + 1U) & 0xFFU);
    fix_crc(1U);
    ASSERT_TRUE(loads(&b, "A"));
  }
  /* Both records gone bad after open: a read finds nothing after its rescan. */
  b = setup(true);
  fk.mem[0][BODY] ^= 0x01U;
  fk.mem[1][BODY] ^= 0x01U;
  {
    owlink_store_values_t v;

    ASSERT_EQ(owlink_store_read_values(&s_store, &v), OWLINK_ERR_NO_ENTRY);
    ASSERT_EQ(v.len, 0U);
    ASSERT_EQ(s_store.current, -1);
  }
  ASSERT_FALSE(fk.bad);
}

/* The network limit: a record of 8 loads its first ones; a save and an edit write at most the
 * limit; one more is refused. */
static void test_K11g_limit(void)
{
  owlink_store_backend_t b = fk_backend();
  owlink_network_t nets[8];
  owlink_bssid_t pins[8];
  owlink_store_edit_t e;
  uint32_t net0 = BODY + 475U;
  size_t i;

  make_nets(nets, pins);
  fk_reset();
  ASSERT_EQ(owlink_store_open(&s_store, &b, NULL, NULL, &s_data), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(owlink_store_save(&s_store, nets, pins, NMAX, NULL), OWLINK_OK);
  /* Make it a record of 8, as a build with a larger limit writes. */
  for (i = NMAX; i < 8U; i++)
  {
    uint8_t *n = &fk.mem[0][net0 + (uint32_t)(105U * i)];

    (void)memset(n, 0, 105U);
    (void)snprintf((char *)n, 33U, "extra%u", (unsigned int)i);
  }
  fk.mem[0][BODY + 91U] = 8U;
  fix_crc(0U);
  ASSERT_EQ(owlink_store_open(&s_store2, &b, NULL, NULL, &s_data), OWLINK_OK);
  ASSERT_EQ(s_data.count, NMAX);
  for (i = 0U; i < NMAX; i++)
  {
    ASSERT_TRUE(strcmp(s_data.networks[i].ssid, nets[i].ssid) == 0);
  }
  /* An edit writes at most the limit. */
  edit_init(&e);
  ASSERT_EQ(owlink_store_edit(&s_store2, &e, &s_data, NULL), OWLINK_OK);
  ASSERT_EQ(fk.mem[1][BODY + 91U], NMAX);
  ASSERT_EQ(fk.mem[1][net0 + (uint32_t)(105U * (8U - 1U))], (NMAX == 8U) ? 'n' : 0);
  ASSERT_FALSE(fk.bad);
}

/* The UTF-8 and key checks the handler shares. */
static void test_K11h_utf8_and_keys(void)
{
  static const char *const good[9] = {"", "abc", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80",
                                      "\xF4\x8F\xBF\xBF", "\xED\x9F\xBF", "\xEE\x80\x80",
                                      "\xC2\x80"};
  static const char *const bad[14] = {"\xC0\x80",         "\xC1\xBF",     "\xE0\x80\x80",
                                      "\xE0\x9F\xBF",     "\xED\xA0\x80", "\xF0\x80\x80\x80",
                                      "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF",
                                      "\x80",             "\xC3",         "\xE2\x82",
                                      "\xF0\x9F\x98",     "\xC3\x28"};
  size_t k;

  for (k = 0U; k < 9U; k++)
  {
    ASSERT_TRUE(owlink_store_utf8(good[k], strlen(good[k])));
  }
  for (k = 0U; k < 14U; k++)
  {
    ASSERT_FALSE(owlink_store_utf8(bad[k], strlen(bad[k])));
  }
  /* A sequence cut by the length, even with its bytes after it. */
  ASSERT_FALSE(owlink_store_utf8("\xC3\xA9", 1U));
  ASSERT_FALSE(owlink_store_utf8("\xE2\x82\xAC", 2U));
  ASSERT_TRUE(owlink_store_key_ok("a"));
  ASSERT_TRUE(owlink_store_key_ok("abc_123"));
  ASSERT_TRUE(owlink_store_key_ok("fifteen_chars_x"));
  ASSERT_FALSE(owlink_store_key_ok(""));
  ASSERT_FALSE(owlink_store_key_ok("sixteen_chars_xx"));
  ASSERT_FALSE(owlink_store_key_ok("A"));
  ASSERT_FALSE(owlink_store_key_ok("a-b"));
  ASSERT_FALSE(owlink_store_key_ok(" a"));
  ASSERT_FALSE(owlink_store_key_ok(NULL));
}

int main(void)
{
  printf("OpenWiFiLink store tests\n");
  RUN(test_K01_round_trip);
  RUN(test_K02_slots_and_sequence);
  RUN(test_K03_power_cuts);
  RUN(test_K04_layout_and_checks);
  RUN(test_K05_results);
  RUN(test_K06_golden_bytes);
  RUN(test_K07_backend_contract);
  RUN(test_K08_core_checks);
  RUN(test_K09_defaults);
  RUN(test_K10_reload);
  RUN(test_K11a_values);
  RUN(test_K11b_edit_results);
  RUN(test_K11c_edit_networks);
  RUN(test_K11d_make_room);
  RUN(test_K11e_sequence_and_rescan);
  RUN(test_K11f_bad_blocks);
  RUN(test_K11g_limit);
  RUN(test_K11h_utf8_and_keys);
  printf("%d tests, %d asserts, %d failures\n", s_tests_run, s_asserts, s_tests_fail);
  return (s_tests_fail == 0) ? 0 : 1;
}
