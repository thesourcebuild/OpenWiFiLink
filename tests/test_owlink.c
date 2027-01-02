/**
 * @file test_owlink.c
 * @brief Host tests for OpenWiFiLink: every row of ../SCENARIOS.md, named by its ID.
 *
 * The core runs against a fake port: a scripted link, a fake clock and a scripted random
 * value. The fake port counts its calls, logs their order with the callbacks, and flags any
 * port call or callback made while the manager holds its lock (S21). The status lines are
 * collected through their callback. Build: see ../README.md.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "owlink.h"
#include "owlink_map.h"
#include "owlink_status.h"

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
    s_asserts++;                                                                           \
    if ((long long)(a) != (long long)(b))                                                  \
    {                                                                                      \
      fprintf(stderr, "  FAIL [%s] line %d: %s: expected %lld, got %lld\n", s_cur_test,    \
              (int)__LINE__, #a, (long long)(b), (long long)(a));                          \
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
 * Fake port
 *=======================================================================================*/

typedef struct
{
  owlink_event_id_t id;
  owlink_reason_t reason;
  int32_t raw;
  uint32_t retry_ms;
  uint32_t connection;
  char ssid[OWLINK_SSID_MAX_LEN + 1U]; /* a copy: the event's ssid is valid during the call */
  uint32_t at;                          /* the fake clock when it came */
  bool has_bssid;
  uint8_t bssid[6];
  uint32_t number;
} event_t;

#define MAX_EVENTS 512
#define MAX_JOINS  64

/* The credentials each join() got, in order (test credentials only). */
static char s_join_ssid[MAX_JOINS][OWLINK_SSID_MAX_LEN + 1U];
static char s_join_password[MAX_JOINS][OWLINK_PASSWORD_MAX_LEN + 1U];
static bool s_join_open[MAX_JOINS]; /* the password was NULL */
/* S44 on: whether each join went through join_bssid(), and its access point and channel. */
static bool s_join_pinned[MAX_JOINS];
static uint8_t s_join_bssid[MAX_JOINS][6];
static uint8_t s_join_channel[MAX_JOINS];
static bool s_info_bssid; /* fp_info() reports the BSSID s_info_ap (02:11:22:33:44:55) */
/* S52 on: the access point and RSSI fp_info() reports, or no RSSI. */
static uint8_t s_info_ap[6];
static int16_t s_info_rssi;
static bool s_info_no_rssi;
/* S55: leave() turns the link to LEAVING (the old association's disassociation pending). */
static bool s_leaving_after_leave;
static uint32_t s_join_at[MAX_JOINS]; /* the fake clock at each join */
/* S46 on: the link reads FAILED with s_fail_why[i] while the latest join went to s_fail_ssid[i]
 * (fail_joins_to()); otherwise it reads s_link. */
#define MAX_FAIL 4
static const char *s_fail_ssid[MAX_FAIL];
static owlink_reason_t s_fail_why[MAX_FAIL];

static owlink_t s_mgr;
static uint32_t s_clock;
static owlink_link_status_t s_link;
static bool s_join_ok;
static uint32_t s_rand;
static bool s_locked;
static int s_lock_errors;
static int s_lock_calls; /* takes of the fake lock since the latest after_init() */
/* S32: make the fake lock fail. */
static bool s_lock_fail_all;        /* every take fails */
static bool s_lock_fail_gives;      /* every give fails (the lock is released all the same) */
static int s_lock_fail_take_at;     /* the take that fails, counted from 1 by fail_take_at() */
static int s_lock_take_seq;         /* takes since fail_take_at() */
static bool s_lock_fail_after_port; /* the first take after the next join(), leave() or
                                     * radio_restart() fails: a transition's commit */
static bool s_lock_fail_next;
static int s_lock_fail_give_at;     /* the give that fails, counted from 1 by fail_give_at() */
static int s_lock_give_seq;         /* gives since fail_give_at() */
static bool s_history_in_disconnected;     /* S50: the DISCONNECTED callback checks the history */
static bool s_history_seen_in_disconnected; /* ... and found it already numbered and kept */
static uint32_t s_take_blocks_ms; /* S35: the next successful take lasts this long */
static int s_calls_join;
static int s_calls_leave;
static int s_calls_restart;
static int s_calls_link;
static int s_calls_now;
static int s_calls_other;
static char s_log[16384];
static size_t s_log_len;
static event_t s_events[MAX_EVENTS];
static int s_event_count;
static bool s_stop_in_cb;
static bool s_unset_cb_in_disconnected;
static const char *s_set_network_in_leave;        /* leave() requests this network */
static const char *s_set_network_in_join;         /* join() requests this network */
static bool s_report_ok_in_link; /* link_status() reports traffic OK (once) */
static const char *s_set_network_in_disconnected; /* the DISCONNECTED callback does */
static bool s_reuse_buffer_in_disconnected; /* the DISCONNECTED callback reuses s_reuse_buf */
static bool s_reuse_saw_copy;               /* ... and the event's SSID was still "BufNetA" */
static char s_reuse_buf[OWLINK_SSID_MAX_LEN + 1U];
static bool s_report_in_link;      /* link_status() reports no traffic (the next number) */
static bool s_report_in_connected; /* the CONNECTED callback reports no traffic */
static int s_reports_recorded;     /* how many of those injected reports were recorded */

static void log_add(const char *text)
{
  size_t n = strlen(text);

  if (s_log_len + n < sizeof(s_log))
  {
    memcpy(&s_log[s_log_len], text, n);
    s_log_len += n;
    s_log[s_log_len] = '\0';
  }
}

/* S32: after join(), leave() or radio_restart(), the next take (the commit) fails. */
static void arm_lock_failure(void)
{
  if (s_lock_fail_after_port)
  {
    s_lock_fail_after_port = false;
    s_lock_fail_next = true;
  }
}

/* A port call: the manager must not hold its lock. */
static void port_call(void)
{
  if (s_locked)
  {
    s_lock_errors++;
  }
}

static bool fp_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  port_call();
  if (s_calls_join < MAX_JOINS)
  {
    (void)snprintf(s_join_ssid[s_calls_join], sizeof(s_join_ssid[0]), "%s", ssid);
    (void)snprintf(s_join_password[s_calls_join], sizeof(s_join_password[0]), "%s",
                   (password != NULL) ? password : "");
    s_join_open[s_calls_join] = (password == NULL);
    s_join_pinned[s_calls_join] = false;
    s_join_at[s_calls_join] = s_clock;
  }
  s_calls_join++;
  log_add("join;");
  arm_lock_failure();
  if (s_set_network_in_join != NULL)
  {
    ASSERT_EQ(owlink_set_network(&s_mgr, s_set_network_in_join, NULL), OWLINK_OK);
    s_set_network_in_join = NULL;
  }
  return s_join_ok;
}

/* join_bssid(): recorded as join() is, with its access point and channel. */
static bool fp_join_bssid(void *ctx, const char *ssid, const char *password,
                          const uint8_t bssid[6], uint8_t channel)
{
  int k = s_calls_join;
  bool started = fp_join(ctx, ssid, password);

  if (k < MAX_JOINS)
  {
    s_join_pinned[k] = true;
    memcpy(s_join_bssid[k], bssid, 6U);
    s_join_channel[k] = channel;
  }
  return started;
}

/* Join @p k (from 0) got @p ssid and @p password (NULL: an open network). */
static void check_join(int k, const char *ssid, const char *password)
{
  ASSERT_TRUE((k >= 0) && (k < s_calls_join) && (k < MAX_JOINS));
  if ((k >= 0) && (k < s_calls_join) && (k < MAX_JOINS))
  {
    ASSERT_TRUE(strcmp(s_join_ssid[k], ssid) == 0);
    ASSERT_EQ(s_join_open[k], password == NULL);
    ASSERT_TRUE(strcmp(s_join_password[k], (password != NULL) ? password : "") == 0);
  }
}

static void fp_leave(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_leave++;
  log_add("leave;");
  arm_lock_failure();
  if (s_leaving_after_leave)
  {
    s_link.link = OWLINK_LINK_LEAVING;
    s_link.reason = OWLINK_REASON_NONE;
    s_link.raw = 0;
  }
  if (s_set_network_in_leave != NULL)
  {
    ASSERT_EQ(owlink_set_network(&s_mgr, s_set_network_in_leave, NULL), OWLINK_OK);
    s_set_network_in_leave = NULL;
  }
}

static void fp_link_status(void *ctx, owlink_link_status_t *out)
{
  (void)ctx;
  port_call();
  s_calls_link++;
  *out = s_link;
  if ((s_calls_join > 0) && (s_calls_join <= MAX_JOINS))
  {
    int i;

    for (i = 0; i < MAX_FAIL; i++)
    {
      if ((s_fail_ssid[i] != NULL) && (strcmp(s_join_ssid[s_calls_join - 1], s_fail_ssid[i]) == 0))
      {
        out->link = OWLINK_LINK_FAILED;
        out->reason = s_fail_why[i];
        out->raw = 201;
      }
    }
  }
  if (s_report_in_link &&
      (owlink_report_no_traffic(&s_mgr, s_mgr.connection + 1U) == OWLINK_OK))
  {
    s_reports_recorded++;
  }
  if (s_report_ok_in_link)
  {
    s_report_ok_in_link = false;
    if (owlink_report_traffic_ok(&s_mgr, s_mgr.connection) == OWLINK_OK)
    {
      s_reports_recorded++;
    }
  }
}

static void fp_radio_restart(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_restart++;
  log_add("restart;");
  arm_lock_failure();
}

static uint32_t fp_now_ms(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_now++;
  return s_clock;
}

static uint32_t fp_rand32(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_other++;
  return s_rand;
}

/* The fake scan (S36 on): the port's results, what scan_poll() answers, and whether
 * scan_start() starts one. */
#define MAX_SCAN 16
static owlink_scan_entry_t s_scan[MAX_SCAN];
static int s_scan_count;
static bool s_scan_start_ok;
static owlink_scan_poll_t s_scan_poll;
static int s_calls_scan_start;
static int s_calls_scan_poll;
static uint32_t s_scan_at; /* the fake clock at the latest scan_start() */

static bool fp_scan_start(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_scan_start++;
  s_scan_at = s_clock;
  log_add("scan;");
  arm_lock_failure();
  return s_scan_start_ok;
}

static owlink_scan_poll_t fp_scan_poll(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_scan_poll++;
  return s_scan_poll;
}

static bool fp_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool found = (int)index < s_scan_count;

  (void)ctx;
  port_call();
  if (found)
  {
    *out = s_scan[index];
  }
  return found;
}

/* A scan result: @p ssid at @p rssi dBm. */
static void scan_add(const char *ssid, int16_t rssi)
{
  if (s_scan_count < MAX_SCAN)
  {
    memset(&s_scan[s_scan_count], 0, sizeof(s_scan[0]));
    (void)snprintf(s_scan[s_scan_count].ssid, sizeof(s_scan[0].ssid), "%s", ssid);
    s_scan[s_scan_count].bssid[5] = (uint8_t)s_scan_count;
    s_scan[s_scan_count].rssi_dbm = rssi;
    s_scan[s_scan_count].channel = 6U;
    s_scan_count++;
  }
}

/* The fake health probe (S41 on): whether probe_start() sends one, what probe_read()
 * answers, and what the latest start got. */
static bool s_probe_start_ok;
static owlink_probe_read_t s_probe_read;
static int s_calls_probe_start;
static int s_calls_probe_read;
static uint8_t s_probe_target[4];
static uint32_t s_probe_timeout;
static uint32_t s_probe_at;                 /* the fake clock at the latest start */
static uint32_t s_probe_start_ms;           /* how long each probe_start() takes */
static uint32_t s_probe_failures_at_failed; /* counters.probe_failures at the latest FAILED */

static bool fp_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  (void)ctx;
  port_call();
  s_calls_probe_start++;
  memcpy(s_probe_target, target, sizeof(s_probe_target));
  s_probe_timeout = timeout_ms;
  s_probe_at = s_clock;
  s_clock += s_probe_start_ms;
  log_add("probe;");
  return s_probe_start_ok;
}

static owlink_probe_read_t fp_probe_read(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_probe_read++;
  return s_probe_read;
}

/* The fake internet probe (S58 on): whether a start succeeds, what the read answers with its
 * code, and what the latest start got. */
static bool s_inet_start_ok;
static owlink_probe_read_t s_inet_read;
static int32_t s_inet_code;
static int s_calls_inet_start;
static int s_calls_inet_read;
static bool s_inet_http;                 /* the latest start was http_start() */
static owlink_inet_probe_t s_inet_probe; /* what it got */
static uint32_t s_inet_at;               /* the fake clock at it */
static uint32_t s_inet_start_ms;         /* how long each start takes */

static bool fp_inet_start(const owlink_inet_probe_t *probe, bool http)
{
  port_call();
  s_calls_inet_start++;
  s_inet_http = http;
  s_inet_probe = *probe;
  s_inet_at = s_clock;
  s_clock += s_inet_start_ms;
  log_add(http ? "http;" : "dns;");
  return s_inet_start_ok;
}

static bool fp_dns_start(void *ctx, const owlink_inet_probe_t *probe)
{
  (void)ctx;
  return fp_inet_start(probe, false);
}

static bool fp_http_start(void *ctx, const owlink_inet_probe_t *probe)
{
  (void)ctx;
  return fp_inet_start(probe, true);
}

/* dns_read() and http_read(). */
static owlink_probe_read_t fp_inet_read(void *ctx, int32_t *code)
{
  (void)ctx;
  port_call();
  s_calls_inet_read++;
  *code = s_inet_code;
  return s_inet_read;
}

/* The manager's lock (owlink_set_lock()): taking it twice, or giving back one not held,
 * is an error. S32 makes it fail on demand (a failed take holds nothing). */
static bool fp_lock(void *arg, bool lock)
{
  bool done = true;

  (void)arg;
  if (lock)
  {
    s_lock_take_seq++;
    if (s_lock_fail_all || (s_lock_take_seq == s_lock_fail_take_at) || s_lock_fail_next)
    {
      s_lock_fail_next = false;
      done = false;
    }
    else
    {
      if (s_locked)
      {
        s_lock_errors++; /* nested */
      }
      s_locked = true;
      s_lock_calls++;
      s_clock += s_take_blocks_ms; /* a take that had to wait for the lock */
      s_take_blocks_ms = 0U;
    }
  }
  else
  {
    if (!s_locked)
    {
      s_lock_errors++;
    }
    s_locked = false;
    s_lock_give_seq++;
    done = !s_lock_fail_gives && (s_lock_give_seq != s_lock_fail_give_at);
  }

  return done;
}

/* S32: the @p k-th take from now fails (1: the next one). */
static void fail_take_at(int k)
{
  s_lock_take_seq = 0;
  s_lock_fail_take_at = k;
}

/* C08: the @p k-th give from now fails (1: the next one); 0: none. */
static void fail_give_at(int k)
{
  s_lock_give_seq = 0;
  s_lock_fail_give_at = k;
}

static void fp_info(void *ctx, owlink_info_t *out)
{
  (void)ctx;
  port_call();
  s_calls_other++;
  out->has_ip = true;
  out->ip[0] = 192U;
  out->ip[1] = 168U;
  out->ip[2] = 1U;
  out->ip[3] = 23U;
  out->has_rssi = !s_info_no_rssi;
  out->rssi_dbm = s_info_rssi; /* written either way: has_rssi decides */
  if (s_info_bssid)
  {
    out->has_bssid = true;
    memcpy(out->bssid, s_info_ap, 6U);
  }
}

/* The status from inside a callback (status() comes later in this file). */
static owlink_status_t status_now(void)
{
  owlink_status_t st;

  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_OK);
  return st;
}

static void on_event(void *user, const owlink_event_t *event)
{
  char line[64];

  (void)user;
  if (s_locked)
  {
    s_lock_errors++;
  }
  if (s_event_count < MAX_EVENTS)
  {
    s_events[s_event_count].id = event->id;
    s_events[s_event_count].reason = event->reason;
    s_events[s_event_count].raw = event->raw;
    s_events[s_event_count].retry_ms = event->retry_ms;
    s_events[s_event_count].connection = event->connection;
    ASSERT_TRUE(event->ssid != NULL);
    (void)snprintf(s_events[s_event_count].ssid, sizeof(s_events[0].ssid), "%s",
                   (event->ssid != NULL) ? event->ssid : "(null)");
    s_events[s_event_count].at = s_clock;
    s_events[s_event_count].has_bssid = event->has_bssid;
    memcpy(s_events[s_event_count].bssid, event->bssid, 6U);
    s_events[s_event_count].number = event->number;
    s_event_count++;
  }
  if (s_history_in_disconnected && (event->id == OWLINK_EVENT_DISCONNECTED))
  {
    owlink_status_t st;
    owlink_history_entry_t next;

    /* Both events of the transition are numbered and kept before the first callback. */
    s_history_in_disconnected = false;
    s_history_seen_in_disconnected =
        (owlink_get_status(&s_mgr, &st) == OWLINK_OK) &&
        (st.counters.events == event->number + 1U) &&
        (owlink_get_history(&s_mgr, event->number, &next) == OWLINK_OK) &&
        (next.id == OWLINK_EVENT_FAILED) && (next.number == event->number + 1U);
  }
  if (event->id == OWLINK_EVENT_FAILED)
  {
    s_probe_failures_at_failed = s_mgr.counters.probe_failures;
  }
  (void)snprintf(line, sizeof(line), "cb:%s;", owlink_event_name(event->id));
  log_add(line);
  if (s_stop_in_cb && (event->id == OWLINK_EVENT_CONNECTED))
  {
    ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  }
  if (s_unset_cb_in_disconnected && (event->id == OWLINK_EVENT_DISCONNECTED))
  {
    ASSERT_EQ(owlink_set_event_cb(&s_mgr, NULL, NULL), OWLINK_OK);
  }
  if (s_report_in_connected && (event->id == OWLINK_EVENT_CONNECTED) &&
      (owlink_report_no_traffic(&s_mgr, event->connection) == OWLINK_OK))
  {
    s_reports_recorded++;
  }
  if ((s_set_network_in_disconnected != NULL) && (event->id == OWLINK_EVENT_DISCONNECTED))
  {
    ASSERT_EQ(owlink_set_network(&s_mgr, s_set_network_in_disconnected, NULL), OWLINK_OK);
    s_set_network_in_disconnected = NULL;
  }
  if (s_reuse_buffer_in_disconnected && (event->id == OWLINK_EVENT_DISCONNECTED))
  {
    /* The status allows it: the manager no longer uses the old string. */
    if (!status_now().network_change_pending)
    {
      (void)memset(s_reuse_buf, 'X', OWLINK_SSID_MAX_LEN);
      s_reuse_buf[OWLINK_SSID_MAX_LEN] = '\0';
      s_reuse_saw_copy = (strcmp(event->ssid, "BufNetA") == 0);
    }
    s_reuse_buffer_in_disconnected = false;
  }
}

/* The scenario's own calls took the fake lock (after after_init()), never nested, and no
 * port call or callback ran under it (S21). */
#define ASSERT_LOCKING()                                                                   \
  do                                                                                       \
  {                                                                                        \
    ASSERT_EQ(s_lock_errors, 0);                                                           \
    ASSERT_TRUE(s_lock_calls > 0);                                                         \
  } while (0)

static owlink_port_t fake_port(void)
{
  owlink_port_t port;

  memset(&port, 0, sizeof(port));
  port.join = fp_join;
  port.leave = fp_leave;
  port.link_status = fp_link_status;
  port.radio_restart = fp_radio_restart;
  port.now_ms = fp_now_ms;
  port.rand32 = fp_rand32;
  port.info = fp_info;
  return port;
}

static void set_link(owlink_link_t link, owlink_reason_t reason, int32_t raw)
{
  s_link.link = link;
  s_link.reason = reason;
  s_link.raw = raw;
}

/* After every owlink_init() / owlink_init_networks() of s_mgr (they clear the lock): the
 * fake lock, the event log, and the lock count from 0, so a scenario's ASSERT_LOCKING()
 * shows its own calls took the lock. */
static void after_init(void)
{
  ASSERT_EQ(owlink_set_lock(&s_mgr, fp_lock, NULL), OWLINK_OK);
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, on_event, NULL), OWLINK_OK);
  s_lock_calls = 0;
}

/* A fresh manager on the fake port, the clock at @p clock. */
static void reset_at(const owlink_config_t *cfg, uint32_t clock)
{
  owlink_port_t port = fake_port();

  s_clock = clock;
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_join_ok = true;
  s_rand = 0U;
  s_locked = false;
  s_lock_errors = 0;
  s_lock_fail_all = false;
  s_lock_fail_gives = false;
  s_lock_fail_take_at = 0;
  s_lock_take_seq = 0;
  s_lock_fail_give_at = 0;
  s_lock_give_seq = 0;
  s_history_in_disconnected = false;
  s_history_seen_in_disconnected = false;
  s_lock_fail_after_port = false;
  s_lock_fail_next = false;
  s_take_blocks_ms = 0U;
  s_calls_join = 0;
  s_calls_leave = 0;
  s_calls_restart = 0;
  s_calls_link = 0;
  s_calls_now = 0;
  s_calls_other = 0;
  s_log_len = 0U;
  s_log[0] = '\0';
  s_event_count = 0;
  s_stop_in_cb = false;
  s_unset_cb_in_disconnected = false;
  s_report_in_link = false;
  s_report_in_connected = false;
  s_reports_recorded = 0;
  s_set_network_in_leave = NULL;
  s_set_network_in_join = NULL;
  s_report_ok_in_link = false;
  s_set_network_in_disconnected = NULL;
  s_reuse_buffer_in_disconnected = false;
  s_reuse_saw_copy = false;
  s_scan_count = 0;
  s_scan_start_ok = true;
  s_scan_poll = OWLINK_SCAN_DONE;
  s_calls_scan_start = 0;
  s_calls_scan_poll = 0;
  s_probe_start_ok = true;
  s_probe_read = OWLINK_PROBE_RUNNING;
  s_calls_probe_start = 0;
  s_calls_probe_read = 0;
  memset(s_probe_target, 0xFF, sizeof(s_probe_target));
  s_probe_timeout = 0U;
  s_probe_at = 0U;
  s_probe_start_ms = 0U;
  s_probe_failures_at_failed = 0U;
  s_inet_start_ok = true;
  s_inet_read = OWLINK_PROBE_RUNNING;
  s_inet_code = 0;
  s_calls_inet_start = 0;
  s_calls_inet_read = 0;
  s_inet_http = false;
  memset(&s_inet_probe, 0, sizeof(s_inet_probe));
  s_inet_at = 0U;
  s_inet_start_ms = 0U;
  s_info_bssid = false;
  {
    static const uint8_t default_ap[6] = {0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U};

    memcpy(s_info_ap, default_ap, 6U);
  }
  s_info_rssi = -54;
  s_info_no_rssi = false;
  s_leaving_after_leave = false;
  s_scan_at = 0U;
  memset((void *)s_fail_ssid, 0, sizeof(s_fail_ssid));
  ASSERT_EQ(owlink_init(&s_mgr, &port, cfg, "TestNet", "secret-pass"), OWLINK_OK);
  after_init();
}

static void reset(const owlink_config_t *cfg)
{
  reset_at(cfg, 1000U);
}

/* A fresh manager with a list of networks (the fake state as reset() leaves it). */
static void reset_networks(const owlink_config_t *cfg, const owlink_network_t *networks,
                           uint8_t count)
{
  owlink_port_t port = fake_port();

  reset(cfg);
  ASSERT_EQ(owlink_init_networks(&s_mgr, &port, cfg, networks, count), OWLINK_OK);
  after_init();
}

/* The fake port with the fake scan. */
static owlink_port_t scan_port(void)
{
  owlink_port_t port = fake_port();

  port.scan_start = fp_scan_start;
  port.scan_poll = fp_scan_poll;
  port.scan_entry = fp_scan_entry;
  return port;
}

/* A fresh manager on the scanning port with a list of networks (no scan results yet). */
static void reset_scan(const owlink_config_t *cfg, const owlink_network_t *networks,
                       uint8_t count)
{
  owlink_port_t port = scan_port();

  reset(cfg);
  ASSERT_EQ(owlink_init_networks(&s_mgr, &port, cfg, networks, count), OWLINK_OK);
  after_init();
}

/* The fake port with the fake probe. */
static owlink_port_t probe_port(void)
{
  owlink_port_t port = fake_port();

  port.probe_start = fp_probe_start;
  port.probe_read = fp_probe_read;
  return port;
}

/* Health on: a probe every second, a 300 ms timeout, 2 failures (the default). */
static owlink_config_t health_cfg(void)
{
  owlink_config_t cfg;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.health_period_ms = 1000U;
  cfg.health_timeout_ms = 300U;
  return cfg;
}

/* A fresh manager on the probing port, one network (the fake state as reset() leaves it). */
static void reset_probe(const owlink_config_t *cfg)
{
  owlink_port_t port = probe_port();

  reset(NULL);
  ASSERT_EQ(owlink_init(&s_mgr, &port, cfg, "TestNet", "secret-pass"), OWLINK_OK);
  after_init();
}

/* Run the manager for @p ms of fake time, polling whenever it is due. */
static void advance(uint32_t ms)
{
  uint32_t left = ms;
  uint32_t wait;
  uint32_t step;
  int guard = 0;

  while ((left > 0U) && (guard < 1000000))
  {
    wait = owlink_poll(&s_mgr);
    ASSERT_TRUE(wait <= s_mgr.cfg.poll_period_ms);
    step = (wait == 0U) ? 1U : wait;
    if (step > left)
    {
      step = left;
    }
    s_clock += step;
    left -= step;
    guard++;
  }
  (void)owlink_poll(&s_mgr);
}

static owlink_status_t status(void)
{
  owlink_status_t st;

  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_OK);
  return st;
}

static owlink_state_t state(void)
{
  return status().state;
}

static const event_t *last_event(void)
{
  return (s_event_count > 0) ? &s_events[s_event_count - 1] : NULL;
}

/* The first event @p id, or NULL. */
static const event_t *first_event(owlink_event_id_t id)
{
  const event_t *found = NULL;
  int i;

  for (i = 0; (i < s_event_count) && (found == NULL); i++)
  {
    if (s_events[i].id == id)
    {
      found = &s_events[i];
    }
  }
  return found;
}

/* Run until the failure counter has grown by @p n (bounded). */
static void run_failures(uint32_t n)
{
  uint32_t target = status().counters.failures + n;
  int guard = 0;

  while ((status().counters.failures < target) && (guard < 100000))
  {
    advance(50U);
    guard++;
  }
}

/* Run until @p restarts radio restarts have happened (bounded). */
static void run_restarts(int restarts)
{
  int guard = 0;

  while ((s_calls_restart < restarts) && (guard < 100000))
  {
    advance(50U);
    guard++;
  }
}

/* start(), the interface up, then the link UP: CONNECTED. */
static void connect_now(void)
{
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(100U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(100U);
}

/* start(), the interface up: JOINING. */
static void join_now(void)
{
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(100U);
}

/*=======================================================================================
 * Core scenarios
 *=======================================================================================*/

static void test_S01_start_and_connect(void)
{
  reset(NULL);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  join_now();
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(s_calls_join, 1);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(owlink_is_connected(&s_mgr));
  ASSERT_EQ(s_event_count, 3);
  ASSERT_EQ(s_events[0].id, OWLINK_EVENT_STARTED);
  ASSERT_EQ(s_events[1].id, OWLINK_EVENT_JOINING);
  ASSERT_EQ(s_events[2].id, OWLINK_EVENT_CONNECTED);
  ASSERT_EQ(status().counters.join_attempts, 1);
  ASSERT_EQ(status().counters.join_successes, 1);
  ASSERT_EQ(status().counters.failures, 0);
  ASSERT_LOCKING();
}

static void test_S02_interface_off_at_start(void)
{
  reset(NULL);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(4900U);
  ASSERT_EQ(state(), OWLINK_STATE_STARTING);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(first_event(OWLINK_EVENT_FAILED)->at -
                first_event(OWLINK_EVENT_STARTED)->at,
            5000);
  ASSERT_EQ(s_calls_join, 0);
  ASSERT_EQ(s_calls_leave, 0);
  ASSERT_LOCKING();
}

static void test_S03_join_cannot_start(void)
{
  reset(NULL);
  s_join_ok = false;
  join_now();
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_DRIVER_ERROR);
  ASSERT_TRUE(strstr(s_log, "join;cb:JOINING;leave;cb:FAILED;") != NULL);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_LOCKING();
}

static void test_S04_join_failure_with_reason(void)
{
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_AUTH_FAILED);
  ASSERT_EQ(status().last_raw, 202);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_AUTH_FAILED);
  ASSERT_EQ(last_event()->raw, 202);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_LOCKING();
}

static void test_S05_drop_before_join_finished(void)
{
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST, 2);
  advance(60U);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_CONNECT_FAILED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_CONNECT_FAILED);
  ASSERT_LOCKING();

  /* A reason out of range from the port, past the end or negative: read as no reason, and
   * counted under CONNECT_FAILED (never an index outside failures_by_reason). */
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_COUNT, 3);
  advance(60U);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_CONNECT_FAILED);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_CONNECT_FAILED], 1U);
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, (owlink_reason_t)-1, 4);
  advance(60U);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_CONNECT_FAILED);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_CONNECT_FAILED], 1U);
  ASSERT_EQ(status().counters.failures, 1U);
}

static void check_join_timeout(owlink_link_t link, owlink_reason_t shown,
                               owlink_reason_t expected)
{
  reset(NULL);
  join_now();
  set_link(link, shown, 0);
  advance(25000U);
  ASSERT_EQ(first_event(OWLINK_EVENT_FAILED)->reason, expected);
  ASSERT_EQ(first_event(OWLINK_EVENT_FAILED)->at -
                first_event(OWLINK_EVENT_JOINING)->at,
            20000);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_LOCKING();
}

static void test_S06_join_timeouts(void)
{
  check_join_timeout(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE,
                     OWLINK_REASON_DHCP_TIMEOUT);
  check_join_timeout(OWLINK_LINK_JOINING, OWLINK_REASON_NONE,
                     OWLINK_REASON_JOIN_TIMEOUT);
  check_join_timeout(OWLINK_LINK_DOWN, OWLINK_REASON_NONE,
                     OWLINK_REASON_JOIN_TIMEOUT);
  check_join_timeout(OWLINK_LINK_JOINING, OWLINK_REASON_AP_NOT_FOUND,
                     OWLINK_REASON_AP_NOT_FOUND);
}

static void test_S07_interface_off_while_joining(void)
{
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(s_calls_leave, 0);
  ASSERT_LOCKING();
}

static void test_S08_driver_rejoin(void)
{
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_LINK_INTERRUPTED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_LINK_LOST);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 3);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_EQ(status().counters.failures, 0);
  ASSERT_EQ(status().counters.join_successes, 1);
  ASSERT_LOCKING();
}

static void test_S09_address_lost(void)
{
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, 2);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_LINK_INTERRUPTED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_IP_LOST);
  ASSERT_LOCKING();
}

static void test_S10_recovery_timeout(void)
{
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(25000U);
  ASSERT_EQ(first_event(OWLINK_EVENT_FAILED)->reason,
            OWLINK_REASON_RECOVERY_TIMEOUT);
  ASSERT_EQ(first_event(OWLINK_EVENT_FAILED)->at -
                first_event(OWLINK_EVENT_LINK_INTERRUPTED)->at,
            20000);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_LOCKING();
}

static void check_drop(owlink_link_t link, owlink_reason_t reason,
                       owlink_reason_t expected, int leaves)
{
  reset(NULL);
  connect_now();
  set_link(link, reason, 7);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, expected);
  ASSERT_EQ(s_calls_leave, leaves);
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_LOCKING();
}

static void test_S11_drops_while_connected(void)
{
  check_drop(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, OWLINK_REASON_LINK_LOST,
             1);
  check_drop(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED,
             OWLINK_REASON_AUTH_FAILED, 1);
  check_drop(OWLINK_LINK_OFF, OWLINK_REASON_NONE,
             OWLINK_REASON_DRIVER_ERROR, 0);

  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, OWLINK_REASON_LINK_LOST);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_LOCKING();
}

static void test_S12_backoff_progression(void)
{
  static const uint32_t expected[7] = {500U, 1000U, 2000U, 4000U, 8000U, 15000U, 15000U};
  int failure = 0;
  int i;

  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  run_failures(7U);
  for (i = 0; i < s_event_count; i++)
  {
    if ((s_events[i].id == OWLINK_EVENT_FAILED) && (failure < 7))
    {
      ASSERT_EQ(s_events[i].retry_ms, expected[failure]);
      failure++;
    }
  }
  ASSERT_EQ(failure, 7);

  /* Connected: the backoff starts over. */
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(40000U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(last_event()->retry_ms, 500);
  ASSERT_LOCKING();
}

static void check_jitter(uint32_t rand, uint32_t expected)
{
  reset(NULL);
  s_rand = rand;
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_EQ(last_event()->retry_ms, expected);
  ASSERT_LOCKING();
}

static void test_S13_jitter_bounds(void)
{
  check_jitter(0U, 500U);
  check_jitter(1000U, 1500U);
  check_jitter(1001U, 500U);
}

static void test_S14_escalation(void)
{
  owlink_config_t cfg;
  uint32_t failures;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);

  run_failures(4U);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(status().counters.failures, 5);
  ASSERT_EQ(status().counters.radio_restarts, 1);
  ASSERT_TRUE(strstr(s_log, "restart;cb:RADIO_RESTARTED;") != NULL);
  ASSERT_EQ(state(), OWLINK_STATE_STARTING);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);

  run_restarts(2);
  ASSERT_EQ(status().counters.failures, 10);

  /* Connected: the count starts over, so the next restart comes after 5 more failures. */
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 3);
  advance(40000U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  failures = status().counters.failures;
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U); /* RECOVERING, then RECOVERY_TIMEOUT and JOIN_TIMEOUTs */
  run_failures(4U);
  ASSERT_EQ(s_calls_restart, 2);
  run_restarts(3);
  ASSERT_EQ(s_calls_restart, 3);
  ASSERT_EQ(status().counters.failures - failures, 5);

  /* Restartable failures before a connection don't count after it: 3, connected, then the
   * restart only after the 5th since. */
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(3U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 3);
  advance(40000U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0); /* LINK_LOST: not counted */
  advance(60U);
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(5U);
  ASSERT_EQ(s_calls_restart, 0);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(status().counters.failures, 9);
  ASSERT_LOCKING();
}

static void test_S15_no_escalation(void)
{
  owlink_config_t cfg;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(3U);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  run_failures(4U);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  run_failures(3U);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_CONNECT_FAILED, 4);
  run_failures(3U);
  ASSERT_EQ(s_calls_restart, 0);
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(2U);
  ASSERT_EQ(s_calls_restart, 0);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(status().counters.failures, 15);

  /* restart_after_failures 0: never, however many restartable failures. */
  cfg.restart_after_failures = 0U;
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(12U);
  ASSERT_EQ(status().counters.failures, 12);
  ASSERT_EQ(s_calls_restart, 0);
  ASSERT_LOCKING();
}

static void test_S16_backoff_ends_with_interface_off(void)
{
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(600U);
  ASSERT_EQ(state(), OWLINK_STATE_STARTING);
  ASSERT_TRUE(strstr(s_log, "cb:FAILED;cb:INTERFACE_OFF;") != NULL);
  ASSERT_EQ(s_calls_join, 1);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(s_calls_join, 2);
  ASSERT_LOCKING();
}

static void test_S17_requests(void)
{
  int events;

  /* Connected: stop(). */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(s_calls_leave, 1);

  /* Running: start() changes nothing. */
  reset(NULL);
  connect_now();
  events = s_event_count;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_event_count, events);

  /* Idle: start(); stop() before a poll stays idle. */
  reset(NULL);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(s_event_count, 0);

  /* Connected: stop(); start() before a poll stays connected. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_calls_leave, 0);

  /* stop() from the callback: carried out at the next due poll. */
  reset(NULL);
  s_stop_in_cb = true;
  connect_now();
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:STOPPED;") != NULL);
  ASSERT_LOCKING();
}

static void test_S18_poll_rate(void)
{
  uint32_t wait;
  int link_calls;
  int now_calls;

  reset(NULL);
  connect_now();
  wait = owlink_poll(&s_mgr); /* the last poll ran at this clock: not due */
  ASSERT_EQ(wait, 50);
  link_calls = s_calls_link;
  now_calls = s_calls_now;
  s_clock += 10U;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_calls);
  ASSERT_EQ(s_calls_now, now_calls + 2); /* before the take (the clock) and after it */
  ASSERT_EQ(wait, 40); /* the remaining time */

  /* owlink_wake(): the next poll runs at once (the link read), and only that one; the link
   * DOWN is seen 5 ms after the last poll instead of at its due time. */
  s_clock += 5U;
  ASSERT_EQ(owlink_wake(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_calls + 1);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(wait, 50);
  link_calls = s_calls_link;
  s_clock += 1U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_calls); /* the wake was taken */
  ASSERT_EQ(owlink_wake(NULL), OWLINK_ERR_NULL); /* ignored */
  reset(NULL);
  connect_now();

  /* In BACKOFF with 30 ms left, the wait is 30. */
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(last_event()->retry_ms, 500);
  s_clock = last_event()->at + 470U;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(wait, 30);
  ASSERT_LOCKING();
}

static void test_S19_clock_wrap(void)
{
  reset_at(NULL, UINT32_MAX - 5000U);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(25000U);
  ASSERT_EQ(first_event(OWLINK_EVENT_FAILED)->reason,
            OWLINK_REASON_JOIN_TIMEOUT);
  ASSERT_EQ((uint32_t)(first_event(OWLINK_EVENT_FAILED)->at -
                       first_event(OWLINK_EVENT_JOINING)->at),
            20000);
  ASSERT_TRUE(first_event(OWLINK_EVENT_FAILED)->at < 30000U); /* after the wrap */
  ASSERT_LOCKING();
}

/* Polled once a day for @p days. */
static void run_days(int days)
{
  int i;

  for (i = 0; i < days; i++)
  {
    s_clock += 86400000U;
    (void)owlink_poll(&s_mgr);
  }
}

static void test_S23_long_states(void)
{
  const uint64_t days60 = 60ULL * 86400000ULL;
  uint64_t before;
  uint64_t age;

  /* The first poll, 30 ms after owlink_init(), and the next one 70 ms later. */
  reset(NULL);
  s_clock += 30U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(status().time_in_state_ms, 30U);
  s_clock += 70U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(status().time_in_state_ms, 100U);

  /* Polls on days 0 and 20, the poll's take fails on day 40: on day 50 the status still
   * reads 50 days in IDLE (the clock was stored at day 20's poll, 30 days before). */
  reset(NULL);
  (void)owlink_poll(&s_mgr);
  before = status().time_in_state_ms;
  s_clock += 20U * 86400000U;
  (void)owlink_poll(&s_mgr);
  s_clock += 20U * 86400000U;
  fail_take_at(1);
  (void)owlink_poll(&s_mgr);
  s_clock += 10U * 86400000U;
  ASSERT_EQ(status().time_in_state_ms, before + 50ULL * 86400000ULL);
  ASSERT_LOCKING();

  reset_at(NULL, UINT32_MAX - 5000U);
  connect_now();
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  before = status().time_in_state_ms;
  run_days(60);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().time_in_state_ms, before + days60);

  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(50U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(50U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  before = status().time_in_state_ms;
  age = status().failure_age_ms;
  run_days(60);
  ASSERT_EQ(status().time_in_state_ms, before + days60);
  ASSERT_EQ(status().failure_age_ms, age + days60);
  ASSERT_LOCKING();
}

static void check_event(const event_t *ev, owlink_event_id_t id,
                        owlink_reason_t reason, int32_t raw, uint32_t retry_ms)
{
  ASSERT_TRUE(ev != NULL);
  if (ev != NULL)
  {
    ASSERT_EQ(ev->id, id);
    ASSERT_EQ(ev->reason, reason);
    ASSERT_EQ(ev->raw, raw);
    ASSERT_EQ(ev->retry_ms, retry_ms);
  }
}

static void test_S24_events(void)
{
  static const char *const names[OWLINK_EVENT_COUNT] = {
      "STARTED", "JOINING",         "CONNECTED",     "LINK_INTERRUPTED",
      "FAILED",  "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED",
      "NETWORK_CHANGED", "SCANNING", "INTERNET_UP", "INTERNET_DOWN"};
  static const owlink_network_t two[2] = {{"TestNet", "secret-pass"}, {"NetB", NULL}};
  owlink_config_t cfg;
  int id;

  /* Two networks with STRONGEST on the scanning port, so the first join comes after a scan
   * (TestNet is seen, NetB isn't). */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  cfg.restart_after_failures = 1U;
  cfg.select = (uint8_t)OWLINK_SELECT_STRONGEST;
  reset_scan(&cfg, two, 2U);
  scan_add("TestNet", -40);
  connect_now();
  ASSERT_EQ(s_event_count, 4);
  check_event(&s_events[0], OWLINK_EVENT_STARTED, OWLINK_REASON_NONE, 0, 0U);
  check_event(&s_events[1], OWLINK_EVENT_SCANNING, OWLINK_REASON_NONE, 0, 0U);
  check_event(&s_events[2], OWLINK_EVENT_JOINING, OWLINK_REASON_NONE, 0, 0U);
  check_event(&s_events[3], OWLINK_EVENT_CONNECTED, OWLINK_REASON_NONE, 0, 0U);

  set_link(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, 2);
  advance(60U);
  check_event(&s_events[4], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_IP_LOST, 0,
              0U);
  check_event(last_event(), OWLINK_EVENT_LINK_INTERRUPTED, OWLINK_REASON_IP_LOST,
              0, 0U);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_AUTH_FAILED, 202,
              500U);

  /* AUTH_FAILED doesn't escalate; the JOIN_TIMEOUT after it does (restart after 1). */
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  check_event(first_event(OWLINK_EVENT_RADIO_RESTARTED),
              OWLINK_EVENT_RADIO_RESTARTED, OWLINK_REASON_NONE, 0, 0U);
  ASSERT_TRUE(strstr(s_log, "restart;cb:RADIO_RESTARTED;") != NULL);

  /* A failure that doesn't escalate, then the interface off when the backoff ends (after the
   * restart the round starts over: SCANNING, then JOINING). */
  advance(110U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(5000U);
  check_event(first_event(OWLINK_EVENT_INTERFACE_OFF), OWLINK_EVENT_INTERFACE_OFF,
              OWLINK_REASON_NONE, 0, 0U);

  /* A change of networks while running. */
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_OK);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_NETWORK_CHANGED, OWLINK_REASON_NONE, 0, 0U);

  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_STOPPED, OWLINK_REASON_NONE, 0, 0U);

  /* Every transition's event came (the internet probe's notices: S58); every name. */
  for (id = 0; id < (int)OWLINK_EVENT_COUNT; id++)
  {
    ASSERT_TRUE((id >= (int)OWLINK_EVENT_INTERNET_UP) ||
                (first_event((owlink_event_id_t)id) != NULL));
    ASSERT_TRUE(strcmp(owlink_event_name((owlink_event_id_t)id), names[id]) == 0);
  }
  ASSERT_TRUE(strcmp(owlink_event_name(OWLINK_EVENT_COUNT), "?") == 0);
  ASSERT_TRUE(strcmp(owlink_event_name((owlink_event_id_t)-1), "?") == 0);
  ASSERT_TRUE(strcmp(owlink_state_name(OWLINK_STATE_COUNT), "?") == 0);
  ASSERT_TRUE(strcmp(owlink_state_name((owlink_state_t)-1), "?") == 0);
  ASSERT_LOCKING();
}

static void test_S25_disconnected(void)
{
  int disconnects;
  int i;

  /* Each exit from CONNECTED: one DISCONNECTED just before the transition's own event, with
   * its reason and raw; leaving RECOVERING raises none (the link was already down). */
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;cb:DISCONNECTED;cb:LINK_INTERRUPTED;") != NULL);
  check_event(&s_events[3], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_LINK_LOST, 0,
              0U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:LINK_INTERRUPTED;leave;cb:FAILED;") != NULL);

  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:FAILED;") != NULL);
  check_event(&s_events[3], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_AUTH_FAILED,
              202, 0U);
  check_event(&s_events[4], OWLINK_EVENT_FAILED, OWLINK_REASON_AUTH_FAILED, 202,
              500U);

  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:STOPPED;") != NULL);
  check_event(&s_events[3], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_NONE, 0, 0U);

  /* One DISCONNECTED per disconnect, also over many reconnects. */
  reset(NULL);
  connect_now();
  for (i = 0; i < 5; i++)
  {
    set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
    advance(60U);
    set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
    advance(40000U);
  }
  disconnects = 0;
  for (i = 0; i < s_event_count; i++)
  {
    if (s_events[i].id == OWLINK_EVENT_DISCONNECTED)
    {
      disconnects++;
    }
  }
  ASSERT_EQ(disconnects, 5);
  ASSERT_EQ(status().counters.disconnects, 5);
  ASSERT_LOCKING();

  /* A callback that unsets itself during DISCONNECTED still gets the rest of that
   * transition's events (FAILED), and nothing after. */
  reset(NULL);
  connect_now();
  s_unset_cb_in_disconnected = true;
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(s_event_count, 5);
  check_event(&s_events[3], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_LINK_LOST, 0, 0U);
  check_event(&s_events[4], OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 0, 500U);
  advance(2000U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(s_event_count, 5);
  ASSERT_LOCKING();
}

static void test_S26_stop_starts_over(void)
{
  owlink_config_t cfg;

  /* 5 JOIN_TIMEOUTs (a restart due, the backoff grown), stop() during the 5th backoff, then
   * start() and an AUTH_FAILED: the first backoff again, and no restart after it. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(5U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);

  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_AUTH_FAILED, 202,
              500U);
  advance(1000U);
  ASSERT_EQ(s_calls_restart, 0);
  ASSERT_LOCKING();
}

/* Report no traffic on the current connection, see FAILED NO_TRAFFIC with the first backoff,
 * then run until CONNECTED again (the link stays UP: a join, or a radio restart and a join). */
static void no_traffic_cycle(void)
{
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);
  advance(700U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
}

static void test_S27_no_traffic_report(void)
{
  uint32_t conn;

  /* A report for the current connection: leave(), DISCONNECTED then FAILED NO_TRAFFIC. */
  reset(NULL);
  connect_now();
  conn = status().connection;
  ASSERT_EQ(conn, 1);
  ASSERT_EQ(first_event(OWLINK_EVENT_CONNECTED)->connection, conn);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn), OWLINK_OK);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:FAILED;") != NULL);
  check_event(&s_events[3], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_NO_TRAFFIC, 0, 0U);
  check_event(&s_events[4], OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_EQ(status().counters.failures, 1);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_NO_TRAFFIC], 1);
  ASSERT_TRUE(strcmp(owlink_reason_name(OWLINK_REASON_NO_TRAFFIC), "NO_TRAFFIC") == 0);
  ASSERT_TRUE(strcmp(owlink_reason_name(OWLINK_REASON_COUNT), "?") == 0);
  ASSERT_TRUE(strcmp(owlink_reason_name((owlink_reason_t)-1), "?") == 0);

  /* The status shows 0 outside CONNECTED; the numbers keep counting across stop() and a
   * change of networks, so an old number never comes back. */
  reset(NULL);
  join_now();
  ASSERT_EQ(status().connection, 0);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(status().connection, 1);
  set_link(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, 2);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_EQ(status().connection, 0);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 1U), OWLINK_ERR_NOT_CONNECTED);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().connection, 0);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  connect_now(); /* only entries to CONNECTED take a number: the 2nd */
  ASSERT_EQ(status().connection, 2);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_OK);
  advance(60U);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().connection, 3);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 2U), OWLINK_ERR_STALE);

  /* Not connected: OWLINK_ERR_NOT_CONNECTED, whatever the number. */
  reset(NULL);
  join_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 0U), OWLINK_ERR_NOT_CONNECTED);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 1U), OWLINK_ERR_NOT_CONNECTED);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, 1U), OWLINK_ERR_NOT_CONNECTED);
  ASSERT_EQ(owlink_report_no_traffic(NULL, 1U), OWLINK_ERR_NULL);

  /* The JOINING -> CONNECTED race: a report made during the link read that ends JOINING
   * comes before the commit (OWLINK_ERR_NOT_CONNECTED); one from the CONNECTED callback, with
   * the new number, is recorded and carried out at the next due poll. */
  reset(NULL);
  join_now();
  s_report_in_link = true;
  s_report_in_connected = true;
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U); /* one due poll: JOINING reads UP, CONNECTED */
  s_report_in_link = false;
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_reports_recorded, 1);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);
  ASSERT_EQ(status().counters.failures, 1);

  /* An old number after RECOVERING -> CONNECTED (the driver's own rejoin): OWLINK_ERR_STALE. */
  reset(NULL);
  connect_now();
  conn = status().connection;
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().connection, conn + 1U);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn), OWLINK_ERR_STALE);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn + 1U), OWLINK_OK);

  /* A report, and the link DOWN at the same poll: the driver's row wins (LINK_LOST). */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 0, 500U);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_NO_TRAFFIC], 0);

  /* A report then OK before the poll: the last one wins, no failure. */
  reset(NULL);
  connect_now();
  conn = status().connection;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn), OWLINK_OK);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, conn), OWLINK_OK);
  advance(1000U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().counters.failures, 0);

  /* The number wraps from 0xFFFFFFFF to 1, skipping 0. */
  reset(NULL);
  connect_now();
  s_mgr.connection = UINT32_MAX;
  set_link(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, 2);
  advance(60U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().connection, 1);
  ASSERT_EQ(last_event()->connection, 1);
  ASSERT_LOCKING();
}

static void test_S28_escalation_by_no_traffic(void)
{
  int i;

  /* Each rejoin connects at once: every backoff is the first one, and the 5th NO_TRAFFIC's
   * backoff ends in a radio restart (the reconnects in between don't reset the count). */
  reset(NULL);
  connect_now();
  for (i = 0; i < 4; i++)
  {
    no_traffic_cycle();
  }
  ASSERT_EQ(s_calls_restart, 0);
  ASSERT_EQ(s_mgr.restartable_failures, 4);
  no_traffic_cycle();
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_TRUE(strstr(s_log, "restart;cb:RADIO_RESTARTED;") != NULL);

  /* An OK after the 2nd reconnect resets the count: 5 more are needed. */
  reset(NULL);
  connect_now();
  no_traffic_cycle();
  no_traffic_cycle();
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(s_mgr.restartable_failures, 0);
  ASSERT_FALSE(s_mgr.traffic_unproven);
  for (i = 0; i < 4; i++)
  {
    no_traffic_cycle();
  }
  ASSERT_EQ(s_calls_restart, 0);
  no_traffic_cycle();
  ASSERT_EQ(s_calls_restart, 1);

  /* An OK with nothing unproven changes nothing. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  advance(1000U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_event_count, 3);
  ASSERT_EQ(s_mgr.restartable_failures, 0);

  /* An OK, then IP_LOST at the same poll: the OK is applied before the link is read. */
  reset(NULL);
  connect_now();
  no_traffic_cycle();
  ASSERT_EQ(s_mgr.restartable_failures, 1);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  set_link(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, 2);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_EQ(s_mgr.restartable_failures, 0);
  ASSERT_FALSE(s_mgr.traffic_unproven);

  /* An OK made during the very read that reports NO_IP: recorded, and applied at that poll. */
  reset(NULL);
  connect_now();
  no_traffic_cycle();
  s_report_ok_in_link = true;
  set_link(OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, 2);
  advance(60U);
  ASSERT_EQ(s_reports_recorded, 1);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_EQ(s_mgr.restartable_failures, 0);
  ASSERT_FALSE(s_mgr.traffic_unproven);

  /* RECOVERING -> CONNECTED keeps traffic_unproven and the count. */
  reset(NULL);
  connect_now();
  no_traffic_cycle();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_mgr.restartable_failures, 1);
  ASSERT_TRUE(s_mgr.traffic_unproven);
  ASSERT_LOCKING();
}

/* Three networks (test credentials only); NetC is open. */
static const owlink_network_t s_three[3] = {
    {"NetA", "pass-a"}, {"NetB", "pass-b"}, {"NetC", NULL}};

static bool ssid_is(const char *ssid, const char *want)
{
  return strcmp(ssid, want) == 0;
}

/* Three networks: NetA's join fails, NetB connects (the link UP). */
static void connect_to_netb(void)
{
  reset_networks(NULL, s_three, 3U);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(700U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
}

static void test_S29_several_networks(void)
{
  static const char *const order[4] = {"NetA", "NetB", "NetC", "NetA"};
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  owlink_config_t cfg;
  int i;
  int joins;

  /* Join failures move round robin, A, B, C, A, each join with its own pair; FAILED names
   * the network that failed, and the status the one tried next. */
  reset_networks(NULL, s_three, 3U);
  ASSERT_TRUE(ssid_is(status().ssid, "NetA"));
  ASSERT_EQ(status().network, 0);
  ASSERT_EQ(status().network_count, 3);
  ASSERT_TRUE(ssid_is(status().failure_ssid, ""));
  join_now();
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_STARTED)->ssid, "NetA"));
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_JOINING)->ssid, "NetA"));
  for (i = 0; i < 3; i++)
  {
    set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
    advance(60U);
    ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
    ASSERT_TRUE(ssid_is(last_event()->ssid, order[i]));
    ASSERT_TRUE(ssid_is(status().failure_ssid, order[i]));
    ASSERT_TRUE(ssid_is(status().ssid, order[i + 1]));
    ASSERT_EQ(status().network, (i + 1) % 3);
    set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
    advance(2100U);
    ASSERT_TRUE(ssid_is(last_event()->ssid, order[i + 1]));
  }
  ASSERT_EQ(s_calls_join, 4);
  check_join(0, "NetA", "pass-a");
  check_join(1, "NetB", "pass-b");
  check_join(2, "NetC", NULL);
  check_join(3, "NetA", "pass-a");

  /* Connected to NetB: a drop retries NetB first. */
  connect_to_netb();
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 0, 500U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
  ASSERT_TRUE(ssid_is(s_events[s_event_count - 2].ssid, "NetB")); /* the DISCONNECTED */
  advance(600U);
  check_join(s_calls_join - 1, "NetB", "pass-b");

  /* Connected to NetB: a RECOVERY_TIMEOUT retries NetB first. */
  connect_to_netb();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(20100U);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_RECOVERY_TIMEOUT], 1);
  advance(600U);
  check_join(s_calls_join - 1, "NetB", "pass-b");

  /* Connected to NetB: NO_TRAFFIC moves on to NetC. */
  connect_to_netb();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
  advance(600U);
  check_join(s_calls_join - 1, "NetC", NULL);

  /* stop() names the network it left; start() begins again with NetA. */
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_STOPPED);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetC"));
  ASSERT_TRUE(ssid_is(status().ssid, "NetA"));
  joins = s_calls_join;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  advance(100U);
  ASSERT_EQ(s_calls_join, joins + 1);
  check_join(joins, "NetA", "pass-a");

  /* The escalation counts across networks: 5 JOIN_TIMEOUTs on A, B, C, A, B, then the
   * restart. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  reset_networks(&cfg, s_three, 3U);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(5U);
  ASSERT_EQ(s_calls_restart, 0);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  check_join(0, "NetA", "pass-a");
  check_join(1, "NetB", "pass-b");
  check_join(2, "NetC", NULL);
  check_join(3, "NetA", "pass-a");
  check_join(4, "NetB", "pass-b");

  /* A network that always connects but never carries traffic doesn't hold the manager:
   * NetA connects at once, NO_TRAFFIC, and the next join is NetB. */
  reset_networks(NULL, two, 2U);
  connect_now();
  ASSERT_TRUE(ssid_is(status().ssid, "NetA"));
  no_traffic_cycle();
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  check_join(s_calls_join - 1, "NetB", "pass-b");
  ASSERT_LOCKING();
}

/* How many events @p id came. */
static int count_events(owlink_event_id_t id)
{
  int n = 0;
  int i;

  for (i = 0; i < s_event_count; i++)
  {
    if (s_events[i].id == id)
    {
      n++;
    }
  }
  return n;
}

static void test_S30_network_change(void)
{
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  owlink_port_t port = fake_port();
  int joins;
  int n;

  /* Connected to TestNet, then set_network(NetB): DISCONNECTED (NONE, TestNet),
   * NETWORK_CHANGED (NetB), one leave(), a join with NetB's pair; the counters kept. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  ASSERT_TRUE(status().network_change_pending);
  ASSERT_TRUE(ssid_is(status().ssid, "TestNet")); /* not yet carried out */
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:NETWORK_CHANGED;") != NULL);
  check_event(&s_events[3], OWLINK_EVENT_DISCONNECTED, OWLINK_REASON_NONE, 0, 0U);
  ASSERT_TRUE(ssid_is(s_events[3].ssid, "TestNet"));
  check_event(&s_events[4], OWLINK_EVENT_NETWORK_CHANGED, OWLINK_REASON_NONE, 0, 0U);
  ASSERT_TRUE(ssid_is(s_events[4].ssid, "NetB"));
  ASSERT_EQ(state(), OWLINK_STATE_STARTING);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_FALSE(status().network_change_pending);
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  check_join(s_calls_join - 1, "NetB", "pass-b");
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_EQ(status().counters.join_attempts, 2);
  ASSERT_EQ(status().counters.join_successes, 2);

  /* In IDLE without a start: changed at the next due poll, with no event. */
  reset(NULL);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(s_event_count, 0);
  ASSERT_FALSE(status().network_change_pending);
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  join_now();
  check_join(0, "NetB", "pass-b");

  /* start() and a change, both in IDLE: STARTED and JOINING name NetB. */
  reset(NULL);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  join_now();
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_STARTED)->ssid, "NetB"));
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_JOINING)->ssid, "NetB"));
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 0);
  check_join(0, "NetB", "pass-b");

  /* stop() and a change: STOPPED names TestNet, and the next start joins NetB. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_STOPPED);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "TestNet"));
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 0);
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  joins = s_calls_join;
  join_now();
  check_join(joins, "NetB", "pass-b");

  /* NetB then NetC before the poll: the last request wins. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetC", NULL), OWLINK_OK);
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetC"));
  advance(100U);
  check_join(s_calls_join - 1, "NetC", NULL);

  /* NetC requested from inside this poll's leave(): carried out now. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  s_set_network_in_leave = "NetC";
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetC"));
  ASSERT_FALSE(status().network_change_pending);
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 1);

  /* NetB requested from inside join() (an ordinary port call, in the STARTING step): it
   * doesn't touch that transition, and waits for the next due poll. */
  reset(NULL);
  s_set_network_in_join = "NetB";
  join_now();
  ASSERT_TRUE(strstr(s_log, "join;cb:JOINING;leave;cb:NETWORK_CHANGED;") != NULL);
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_JOINING)->ssid, "TestNet"));
  check_join(0, "TestNet", "secret-pass");
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 1); /* at the next due poll */
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));

  /* The same SSID with a new password: a change like any other; the join gets the new pair. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "TestNet", "new-pass"), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_NETWORK_CHANGED);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  check_join(s_calls_join - 1, "TestNet", "new-pass");

  /* NetD requested from the DISCONNECTED callback: after the commit, so a second
   * NETWORK_CHANGED at the next due poll. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  s_set_network_in_disconnected = "NetD";
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
  ASSERT_TRUE(status().network_change_pending);
  advance(60U);
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 2);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetD"));
  ASSERT_EQ(status().counters.disconnects, 1);

  /* Invalid requests after a valid one: their codes, and the valid one is carried out. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  ASSERT_EQ(owlink_set_network(&s_mgr, "", NULL), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_set_network(&s_mgr, "0123456789abcdef0123456789abcdefX", NULL), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_set_networks(&s_mgr, NULL, 1U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 0U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 258U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_set_network(NULL, "NetB", NULL), OWLINK_ERR_NULL);
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));

  /* One network to a list, and a list to one network. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_networks(&s_mgr, s_three, 3U), OWLINK_OK);
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetA"));
  ASSERT_EQ(status().network_count, 3);
  ASSERT_EQ(owlink_set_network(&s_mgr, "Solo", NULL), OWLINK_OK);
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "Solo"));
  ASSERT_EQ(status().network_count, 1);
  advance(100U);
  check_join(s_calls_join - 1, "Solo", NULL);

  /* A change in BACKOFF with a radio restart due: no restart (the escalation starts over). */
  {
    owlink_config_t cfg;

    ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
    cfg.join_timeout_ms = 1000U;
    reset(&cfg);
    join_now();
    set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
    run_failures(5U);
    ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
    ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
    advance(60U);
    ASSERT_EQ(last_event()->id, OWLINK_EVENT_NETWORK_CHANGED);
    ASSERT_EQ(s_mgr.restartable_failures, 0);
    /* The count starts over: no restart through 5 new failures, one after the 5th
     * backoff. */
    run_failures(5U);
    ASSERT_EQ(s_calls_restart, 0);
    run_restarts(1);
    ASSERT_EQ(s_calls_restart, 1);
  }

  /* The old string reused as soon as the status allows it (in the DISCONNECTED callback):
   * the event still names it, from the manager's copy. */
  reset(NULL);
  (void)snprintf(s_reuse_buf, sizeof(s_reuse_buf), "%s", "BufNetA");
  ASSERT_EQ(owlink_init(&s_mgr, &port, NULL, s_reuse_buf, NULL), OWLINK_OK);
  after_init();
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  s_reuse_buffer_in_disconnected = true;
  advance(60U);
  ASSERT_TRUE(s_reuse_saw_copy);
  n = s_event_count;
  ASSERT_TRUE(ssid_is(s_events[n - 2].ssid, "BufNetA"));
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  ASSERT_LOCKING();
}

/* Poll whenever due for @p ms of fake time while the port reads LEAVING: no join, and every
 * poll returns a wait above 0 (no spin). */
static void hold_while_leaving(uint32_t ms)
{
  uint32_t left = ms;
  uint32_t wait;
  int joins = s_calls_join;

  while (left > 0U)
  {
    wait = owlink_poll(&s_mgr);
    ASSERT_TRUE(wait > 0U);
    ASSERT_TRUE(wait <= s_mgr.cfg.poll_period_ms);
    if (wait == 0U)
    {
      wait = 1U; /* a failed check: go on all the same */
    }
    if (wait > left)
    {
      wait = left;
    }
    s_clock += wait;
    left -= wait;
  }
  ASSERT_EQ(s_calls_join, joins);
}

static void test_S31_join_waits_for_leaving(void)
{
  owlink_config_t cfg;
  int joins;

  /* A change of networks while connected: leave(), NETWORK_CHANGED, STARTING. The port
   * reads LEAVING (its disassociation not handled yet): no join for 250 ms, then DOWN, and
   * the join comes at the next due poll. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_OK);
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_NETWORK_CHANGED);
  joins = s_calls_join;
  hold_while_leaving(250U);
  ASSERT_EQ(state(), OWLINK_STATE_STARTING);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(50U);
  ASSERT_EQ(s_calls_join, joins + 1);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);

  /* LEAVING that never ends: the join comes once leave_timeout_ms (300) has passed in
   * STARTING, not before. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_OK);
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  advance(60U);
  joins = s_calls_join;
  hold_while_leaving(290U);
  advance(60U);
  ASSERT_EQ(s_calls_join, joins + 1);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);

  /* The interface start timeout isn't the deadline when a join is waiting for a leave. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.start_timeout_ms = 10U;
  cfg.leave_timeout_ms = 85U;
  reset(&cfg);
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  ASSERT_EQ(owlink_poll(&s_mgr), 10U);
  s_clock += 10U;
  ASSERT_EQ(owlink_poll(&s_mgr), 50U);
  s_clock += 50U;
  ASSERT_EQ(owlink_poll(&s_mgr), 25U);
  ASSERT_EQ(s_calls_join, 0);
  s_clock += 25U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);

  /* BACKOFF with no delay (jitter 100 %, rand32() 0) after a failure that left the
   * association: retry is due at once; if the first retry sees LEAVING, defer the join. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.jitter_pct = 100U;
  reset(&cfg);
  connect_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  s_clock += cfg.poll_period_ms;
  ASSERT_EQ(owlink_poll(&s_mgr), 0U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_AUTH_FAILED, 202, 0U);
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  hold_while_leaving(200U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(50U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);

  /* With no leave to wait for, a zero backoff retries at the same tick. */
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  s_clock += cfg.poll_period_ms;
  ASSERT_EQ(owlink_poll(&s_mgr), 0U);
  ASSERT_EQ(status().next_retry_ms, 0U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(s_calls_join, 2);

  /* leave_timeout_ms 0: no wait at all. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.leave_timeout_ms = 0U;
  reset(&cfg);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_OK);
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  advance(60U);
  joins = s_calls_join;
  advance(60U);
  ASSERT_EQ(s_calls_join, joins + 1);

  /* LEAVING where no join is due is DOWN: JOINING keeps joining, CONNECTED and RECOVERING
   * lose the link. */
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  advance(1000U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(status().counters.failures, 0);
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 3, 500U);
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  set_link(OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 3);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 3, 500U);
  ASSERT_LOCKING();
}

static owlink_result_t init_with(const owlink_config_t *cfg)
{
  owlink_port_t port = fake_port();
  owlink_t m;

  return owlink_init(&m, &port, cfg, "TestNet", NULL);
}

static void test_S20_init_and_config(void)
{
  owlink_config_t cfg;
  owlink_config_t bad;
  owlink_port_t port = fake_port();
  owlink_t m;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  ASSERT_EQ(cfg.poll_period_ms, 50);
  ASSERT_EQ(cfg.start_timeout_ms, 5000);
  ASSERT_EQ(cfg.join_timeout_ms, 20000);
  ASSERT_EQ(cfg.recovery_timeout_ms, 20000);
  ASSERT_EQ(cfg.backoff_base_ms, 1000);
  ASSERT_EQ(cfg.backoff_max_ms, 30000);
  ASSERT_EQ(cfg.jitter_pct, 50);
  ASSERT_EQ(cfg.restart_after_failures, 5);
  ASSERT_EQ(cfg.leave_timeout_ms, 300);
  ASSERT_EQ(cfg.select, OWLINK_SELECT_ORDER);
  ASSERT_FALSE(cfg.prefer_last);
  ASSERT_EQ(cfg.scan_timeout_ms, 10000);
  ASSERT_EQ(cfg.health_period_ms, 0);
  ASSERT_EQ(cfg.health_timeout_ms, 5000);
  ASSERT_EQ(cfg.health_failures, 2);
  ASSERT_EQ(cfg.health_target[0] | cfg.health_target[1] | cfg.health_target[2] |
                cfg.health_target[3],
            0);
  ASSERT_FALSE(cfg.scan_bssid);
  ASSERT_EQ(cfg.cooldown_ms, 0);
  ASSERT_EQ(cfg.cooldown_failures, 3);
  ASSERT_EQ(cfg.roam_rssi_dbm, 0);
  ASSERT_EQ(cfg.roam_check_ms, 5000);
  ASSERT_EQ(cfg.roam_scan_ms, 0);
  ASSERT_EQ(cfg.roam_scan_min_ms, 60000);
  ASSERT_EQ(cfg.roam_margin_db, 8);
  ASSERT_EQ(cfg.roam_scope, OWLINK_ROAM_SAME_SSID);
  ASSERT_EQ(cfg.inet_period_ms, 0); /* the internet probe off (S61 checks the rest) */

  ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet", NULL), OWLINK_OK);
  ASSERT_EQ(m.cfg.cooldown_ms, 0);
  ASSERT_EQ(m.cfg.cooldown_failures, 3);
  {
    owlink_status_t st20;

    ASSERT_EQ(owlink_get_status(&m, &st20), OWLINK_OK);
    ASSERT_EQ(st20.history_capacity, 0); /* no history */
    ASSERT_EQ(st20.history_count, 0);
    ASSERT_EQ(st20.counters.events, 0);
    ASSERT_FALSE(st20.roam_on); /* roaming off */
    ASSERT_EQ(st20.counters.roams, 0);
    ASSERT_EQ(st20.counters.roam_scans, 0);
    ASSERT_FALSE(st20.inet_on); /* the internet probe off */
    ASSERT_EQ(st20.inet_state, OWLINK_INTERNET_UNKNOWN);
    ASSERT_EQ(st20.inet_code, 0);
    ASSERT_EQ(st20.counters.inet_probes, 0);
  }
  ASSERT_EQ(m.cfg.poll_period_ms, cfg.poll_period_ms);
  ASSERT_EQ(m.cfg.start_timeout_ms, cfg.start_timeout_ms);
  ASSERT_EQ(m.cfg.join_timeout_ms, cfg.join_timeout_ms);
  ASSERT_EQ(m.cfg.recovery_timeout_ms, cfg.recovery_timeout_ms);
  ASSERT_EQ(m.cfg.backoff_base_ms, cfg.backoff_base_ms);
  ASSERT_EQ(m.cfg.backoff_max_ms, cfg.backoff_max_ms);
  ASSERT_EQ(m.cfg.jitter_pct, cfg.jitter_pct);
  ASSERT_EQ(m.cfg.restart_after_failures, cfg.restart_after_failures);
  ASSERT_EQ(m.cfg.leave_timeout_ms, cfg.leave_timeout_ms);
  ASSERT_EQ(m.cfg.health_period_ms, 0);
  ASSERT_EQ(m.cfg.health_timeout_ms, cfg.health_timeout_ms);
  ASSERT_EQ(m.cfg.health_failures, cfg.health_failures);
  ASSERT_EQ(init_with(&cfg), OWLINK_OK);

  bad = cfg;
  bad.poll_period_ms = 0U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.start_timeout_ms = 0U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.join_timeout_ms = 0U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.recovery_timeout_ms = 0U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.backoff_base_ms = 0U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.backoff_base_ms = 40000U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.jitter_pct = 101U;
  ASSERT_EQ(init_with(&bad), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.restart_after_failures = 0U;
  ASSERT_EQ(init_with(&bad), OWLINK_OK);
  bad = cfg;
  bad.leave_timeout_ms = 0U; /* no wait */
  ASSERT_EQ(init_with(&bad), OWLINK_OK);

  ASSERT_EQ(owlink_init(&m, NULL, NULL, "TestNet", NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init(&m, &port, NULL, NULL, NULL), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_init(NULL, &port, NULL, "TestNet", NULL), OWLINK_ERR_NULL);
  port = fake_port();
  port.rand32 = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet", NULL), OWLINK_ERR_PORT);
  port = fake_port();
  port.info = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet", NULL), OWLINK_ERR_PORT);

  /* Credentials: an SSID of 1 to 32 bytes, a password of at most 64 (or none). */
  port = fake_port();
  ASSERT_EQ(owlink_init(&m, &port, NULL, "", NULL), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "S", NULL), OWLINK_OK);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "0123456789abcdef0123456789abcdef", NULL),
            OWLINK_OK);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "0123456789abcdef0123456789abcdefX", NULL),
            OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet",
                        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"),
            OWLINK_OK);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet",
                        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefX"),
            OWLINK_ERR_PASSWORD);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet", ""), OWLINK_OK);

  /* The lock hook: not on a NULL or an uninitialised manager; NULL is no lock; init clears
   * it. */
  {
    static owlink_t blank; /* zero-filled: not initialised */

    ASSERT_EQ(owlink_set_lock(NULL, fp_lock, NULL), OWLINK_ERR_NULL);
    ASSERT_EQ(owlink_set_lock(&blank, fp_lock, NULL), OWLINK_ERR_NOT_INIT);
    ASSERT_TRUE(blank.lock_fn == NULL);
    port = fake_port();
    ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet", NULL), OWLINK_OK);
    ASSERT_TRUE(m.lock_fn == NULL);
    ASSERT_EQ(owlink_set_lock(&m, fp_lock, &m), OWLINK_OK);
    ASSERT_TRUE((m.lock_fn == fp_lock) && (m.lock_arg == &m));
    ASSERT_EQ(owlink_set_lock(&m, NULL, &m), OWLINK_OK);
    ASSERT_TRUE((m.lock_fn == NULL) && (m.lock_arg == NULL));
    ASSERT_EQ(owlink_set_lock(&m, fp_lock, NULL), OWLINK_OK);
    ASSERT_EQ(owlink_init(&m, &port, NULL, "TestNet", NULL), OWLINK_OK);
    ASSERT_TRUE(m.lock_fn == NULL);

    /* With no lock set, the requests take none. */
    reset(NULL);
    ASSERT_EQ(owlink_set_lock(&s_mgr, NULL, NULL), OWLINK_OK);
    s_lock_calls = 0;
    ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
    advance(100U);
    ASSERT_EQ(s_lock_calls, 0);
    ASSERT_EQ(s_lock_errors, 0);
  }

  /* owlink_init_networks(): a list of 1 to 255 valid networks. */
  {
    static const owlink_network_t null_ssid[2] = {{"NetA", NULL}, {NULL, NULL}};
    static const owlink_network_t long_ssid[1] = {{"0123456789abcdef0123456789abcdefX", NULL}};
    static const owlink_network_t long_password[1] = {
        {"NetA", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefX"}};

    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, s_three, 3U), OWLINK_OK);
    ASSERT_EQ(m.network_count, 3);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, s_three, 1U), OWLINK_OK);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, NULL, 1U), OWLINK_ERR_NULL);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, s_three, 0U), OWLINK_ERR_NETWORKS);
    /* Checked before narrowing: not 256 % 256, nor 257 % 256. */
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, s_three, 256U), OWLINK_ERR_NETWORKS);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, s_three, 257U), OWLINK_ERR_NETWORKS);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, null_ssid, 2U), OWLINK_ERR_SSID);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, long_ssid, 1U), OWLINK_ERR_SSID);
    ASSERT_EQ(owlink_init_networks(&m, &port, NULL, long_password, 1U), OWLINK_ERR_PASSWORD);
    ASSERT_EQ(owlink_init_networks(NULL, &port, NULL, s_three, 3U), OWLINK_ERR_NULL);
    ASSERT_EQ(owlink_init_networks(&m, NULL, NULL, s_three, 3U), OWLINK_ERR_NULL);
    bad = cfg;
    bad.poll_period_ms = 0U;
    ASSERT_EQ(owlink_init_networks(&m, &port, &bad, s_three, 3U), OWLINK_ERR_CONFIG);
  }
}

static void test_S21_lock_and_callback_order(void)
{
  /* Every scenario asserts no lock error; the order checks here and in S03, S14, S17. */
  reset(NULL);
  join_now();
  ASSERT_TRUE(strstr(s_log, "join;cb:JOINING;") != NULL);
  ASSERT_LOCKING();
}

static void test_S22_own_leave_not_a_failure(void)
{
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(400U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().counters.failures, 1);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(status().counters.failures, 1);
  ASSERT_LOCKING();
}

/*=======================================================================================
 * Port rules
 *=======================================================================================*/

static void check_esp(uint32_t reason, owlink_link_t link, owlink_reason_t mapped)
{
  owlink_link_status_t out;

  owlink_map_esp_reason(reason, &out);
  ASSERT_EQ(out.link, link);
  ASSERT_EQ(out.reason, mapped);
  ASSERT_EQ(out.raw, (int32_t)reason);
}

static void test_M01_esp_reasons(void)
{
  check_esp(8U, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_esp(202U, OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED);
  check_esp(205U, OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED);
  check_esp(15U, OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED);
  check_esp(204U, OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED);
  check_esp(201U, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND);
  check_esp(210U, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND);
  check_esp(211U, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND);
  check_esp(212U, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND);
  check_esp(203U, OWLINK_LINK_FAILED, OWLINK_REASON_ASSOC_FAILED);
  check_esp(200U, OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST);
  check_esp(2U, OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST);
  check_esp(4U, OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST);
}

static owlink_link_status_t esp_read(const owlink_esp_record_t *rec, bool address)
{
  owlink_link_status_t out;

  owlink_esp_link(rec, address, &out);
  return out;
}

/* An ESP-IDF event's SSID: the bytes and the length, as wifi_event_sta_*_t carries them. */
#define ESP_SSID(s) ((const uint8_t *)(s)), (sizeof(s) - 1U)

static void test_M02_esp_record(void)
{
  owlink_esp_record_t rec;

  owlink_esp_record_init(&rec);
  ASSERT_EQ(esp_read(&rec, false).link, OWLINK_LINK_OFF);
  owlink_esp_on_start(&rec);
  ASSERT_EQ(esp_read(&rec, false).link, OWLINK_LINK_DOWN);
  owlink_esp_on_join(&rec, "NetA");
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  ASSERT_EQ(esp_read(&rec, false).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_UP);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 200U);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(esp_read(&rec, true).reason, OWLINK_REASON_LINK_LOST);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 8U);
  ASSERT_EQ(esp_read(&rec, true).reason, OWLINK_REASON_LINK_LOST);
  owlink_esp_on_leave(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_UP);
  owlink_esp_mark_off(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_OFF);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 202U);
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_OFF);
  owlink_esp_on_start(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_stop(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_OFF);
}

static void test_M03_arduino_esp32_one_time_retry(void)
{
  owlink_esp_record_t rec;

  /* The core's own retry after the first failure: its 8 never replaces the kept failure;
   * our leave() forgets the retry's association and our join() waits for its own
   * CONNECTED. */
  owlink_esp_record_init(&rec);
  owlink_esp_on_start(&rec);
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 202U);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 8U); /* the core's own disconnect() */
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));       /* and its own connect() */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(esp_read(&rec, true).reason, OWLINK_REASON_AUTH_FAILED);
  owlink_esp_on_leave(&rec); /* our leave() of the retry's association */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_LEAVING);
  owlink_esp_on_join(&rec, "NetA"); /* our join() */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_UP);
}

static void test_M07_esp_events_of_another_network(void)
{
  owlink_esp_record_t rec;

  /* Joined NetB after NetA: NetA's late events change nothing; an event without an SSID is
   * taken; NetB's CONNECTED counts. */
  owlink_esp_record_init(&rec);
  owlink_esp_on_start(&rec);
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_UP);
  owlink_esp_on_leave(&rec);
  owlink_esp_on_connected(&rec, ESP_SSID("NetA")); /* after leave(): no join, ignored */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_LEAVING);
  owlink_esp_on_join(&rec, "NetB"); /* ends the pending leave */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 202U);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetBB"), 201U); /* a longer SSID */
  owlink_esp_on_disconnected(&rec, ESP_SSID("Net"), 201U);   /* a shorter one */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_disconnected(&rec, NULL, 0U, 201U);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(esp_read(&rec, true).reason, OWLINK_REASON_AP_NOT_FOUND);
  /* No usable SSID: NULL with a length, or longer than an SSID can be: taken too. */
  owlink_esp_on_join(&rec, "NetB");
  owlink_esp_on_disconnected(&rec, NULL, 4U, 202U);
  ASSERT_EQ(esp_read(&rec, true).reason, OWLINK_REASON_AUTH_FAILED);
  owlink_esp_on_join(&rec, "NetB");
  owlink_esp_on_disconnected(&rec, ESP_SSID("0123456789abcdef0123456789abcdefX"), 203U);
  ASSERT_EQ(esp_read(&rec, true).reason, OWLINK_REASON_ASSOC_FAILED);
  owlink_esp_on_join(&rec, "NetB");
  owlink_esp_on_connected(&rec, ESP_SSID("NetB"));
  ASSERT_EQ(esp_read(&rec, false).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_UP);
  /* A 32-byte SSID is kept whole. */
  owlink_esp_on_join(&rec, "0123456789abcdef0123456789abcdef");
  owlink_esp_on_connected(&rec, ESP_SSID("0123456789abcdef0123456789abcdef"));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_UP);
}

static void test_M09_esp_leave_pending(void)
{
  owlink_esp_record_t rec;

  /* A leave() of an association is pending, and the link reads LEAVING, until any
   * DISCONNECTED comes (also one naming another SSID, or none) or the next join supersedes
   * it; one that wasn't associated, OFF or STOP leaves nothing pending. */
  owlink_esp_record_init(&rec);
  owlink_esp_on_start(&rec);
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_leave(&rec); /* joining, not associated: no DISCONNECTED owed */
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  owlink_esp_on_leave(&rec);
  ASSERT_TRUE(owlink_esp_leave_pending(&rec));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_LEAVING);
  owlink_esp_on_leave(&rec); /* another request before the first leave finished */
  ASSERT_TRUE(owlink_esp_leave_pending(&rec));
  ASSERT_EQ(esp_read(&rec, false).link, OWLINK_LINK_LEAVING);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 8U); /* its DISCONNECTED: done */
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  owlink_esp_on_leave(&rec);
  owlink_esp_on_disconnected(&rec, NULL, 0U, 8U); /* any DISCONNECTED ends it */
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
  owlink_esp_on_join(&rec, "NetA");
  owlink_esp_on_connected(&rec, ESP_SSID("NetA"));
  owlink_esp_on_leave(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_LEAVING);
  owlink_esp_on_join(&rec, "NetB"); /* the manager's wait ran out: the join supersedes it */
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_disconnected(&rec, ESP_SSID("NetA"), 8U); /* NetA's late one: ignored */
  ASSERT_EQ(esp_read(&rec, true).link, OWLINK_LINK_DOWN);
  owlink_esp_on_connected(&rec, ESP_SSID("NetB"));
  owlink_esp_on_leave(&rec);
  owlink_esp_mark_off(&rec);
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
  owlink_esp_on_start(&rec);
  owlink_esp_on_join(&rec, "NetB");
  owlink_esp_on_connected(&rec, ESP_SSID("NetB"));
  owlink_esp_on_leave(&rec);
  owlink_esp_on_stop(&rec);
  ASSERT_FALSE(owlink_esp_leave_pending(&rec));
}

static owlink_link_status_t cyw43_read(owlink_cyw43_join_t *join, int32_t code)
{
  owlink_link_status_t out;

  owlink_cyw43_link(join, code, false, false, &out);
  return out;
}

static owlink_link_status_t cyw43_read_dhcp(owlink_cyw43_join_t *join, int32_t code,
                                            bool dhcp_running, bool dhcp_bound)
{
  owlink_link_status_t out;

  owlink_cyw43_link(join, code, dhcp_running, dhcp_bound, &out);
  return out;
}

static void test_M08_cyw43_address_until_dhcp_confirms(void)
{
  owlink_cyw43_join_t join = {false};

  /* A join: no address (2), then the address lwIP holds (3, DHCP running, not bound) is NO_IP
   * and leaves the tracker armed, so a drop before the bind is FAILED CONNECT_FAILED. */
  owlink_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read_dhcp(&join, 2, true, false).link, OWLINK_LINK_NO_IP);
  ASSERT_FALSE(owlink_cyw43_counts_up(&join, 3, true, false));
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, false).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, false).raw, 3);
  ASSERT_EQ(cyw43_read_dhcp(&join, 0, true, false).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(cyw43_read_dhcp(&join, 0, true, false).reason, OWLINK_REASON_CONNECT_FAILED);

  /* The join again: UP once DHCP has bound the address, which disarms (DOWN is then DOWN). */
  owlink_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, false).link, OWLINK_LINK_NO_IP);
  ASSERT_TRUE(owlink_cyw43_counts_up(&join, 3, true, true));
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).link, OWLINK_LINK_UP);
  ASSERT_EQ(cyw43_read_dhcp(&join, 0, true, true).link, OWLINK_LINK_DOWN);

  /* The driver's own rejoin: lwIP asks DHCP for the held address again, so 3 is NO_IP until
   * DHCP confirms it. */
  ASSERT_EQ(cyw43_read_dhcp(&join, 1, true, true).link, OWLINK_LINK_JOINING);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, false).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).link, OWLINK_LINK_UP);

  /* The port's rejoin of the same network: the same. */
  owlink_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, false).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).link, OWLINK_LINK_UP);

  /* The router refuses the held address: lwIP removes it (2) until a new lease binds. */
  ASSERT_EQ(cyw43_read_dhcp(&join, 2, true, false).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).link, OWLINK_LINK_UP);

  /* leave() of an association: LEAVING (any code but DOWN, 3 doesn't count) until the
   * code falls to DOWN, which ends it; a leave() that wasn't associated, or the next arm(),
   * or a restart's disarm(), leave nothing pending. */
  owlink_cyw43_leave(&join, true);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).link, OWLINK_LINK_LEAVING);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).raw, 3);
  ASSERT_FALSE(owlink_cyw43_counts_up(&join, 3, false, false));
  owlink_cyw43_leave(&join, false); /* the link flag fell, but the leave hasn't finished */
  ASSERT_EQ(cyw43_read_dhcp(&join, 1, true, true).link, OWLINK_LINK_LEAVING);
  ASSERT_EQ(cyw43_read_dhcp(&join, 0, true, true).link, OWLINK_LINK_DOWN);
  ASSERT_EQ(cyw43_read_dhcp(&join, 0, true, true).link, OWLINK_LINK_DOWN); /* not armed */
  owlink_cyw43_leave(&join, false);
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, true, true).link, OWLINK_LINK_UP);
  owlink_cyw43_leave(&join, true);
  owlink_cyw43_arm(&join); /* the join supersedes it */
  ASSERT_EQ(cyw43_read_dhcp(&join, 1, true, false).link, OWLINK_LINK_JOINING);
  owlink_cyw43_leave(&join, true);
  owlink_cyw43_disarm(&join);
  ASSERT_EQ(cyw43_read_dhcp(&join, 0, true, false).link, OWLINK_LINK_DOWN);

  /* DHCP off (a static address): code 3 counts at once. */
  owlink_cyw43_arm(&join);
  ASSERT_TRUE(owlink_cyw43_counts_up(&join, 3, false, false));
  ASSERT_EQ(cyw43_read_dhcp(&join, 3, false, false).link, OWLINK_LINK_UP);
  ASSERT_FALSE(owlink_cyw43_counts_up(&join, 2, false, false));
}

static void test_M04_cyw43_codes(void)
{
  owlink_cyw43_join_t join = {false};

  ASSERT_EQ(cyw43_read(&join, 3).link, OWLINK_LINK_UP);
  ASSERT_EQ(cyw43_read(&join, 2).link, OWLINK_LINK_NO_IP);
  ASSERT_EQ(cyw43_read(&join, 1).link, OWLINK_LINK_JOINING);
  ASSERT_EQ(cyw43_read(&join, -1).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, -1).reason, OWLINK_REASON_ASSOC_FAILED);
  ASSERT_EQ(cyw43_read(&join, -2).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, -2).reason, OWLINK_REASON_AP_NOT_FOUND);
  ASSERT_EQ(cyw43_read(&join, -3).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, -3).reason, OWLINK_REASON_AUTH_FAILED);
  ASSERT_EQ(cyw43_read(&join, -3).raw, -3);
  ASSERT_EQ(cyw43_read(&join, 0).link, OWLINK_LINK_DOWN);
  ASSERT_EQ(cyw43_read(&join, 7).link, OWLINK_LINK_DOWN);
  ASSERT_EQ(cyw43_read(&join, -9).link, OWLINK_LINK_DOWN);
}

static void test_M05_cyw43_join_tracker(void)
{
  owlink_cyw43_join_t join = {false};

  owlink_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read(&join, 1).link, OWLINK_LINK_JOINING);
  ASSERT_EQ(cyw43_read(&join, 0).link, OWLINK_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, 0).reason, OWLINK_REASON_CONNECT_FAILED);
  ASSERT_EQ(cyw43_read(&join, 0).raw, 0);
  owlink_cyw43_disarm(&join);
  ASSERT_EQ(cyw43_read(&join, 0).link, OWLINK_LINK_DOWN);
  owlink_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read(&join, 3).link, OWLINK_LINK_UP);
  ASSERT_EQ(cyw43_read(&join, 0).link, OWLINK_LINK_DOWN);
}

static void check_wl(int32_t status, bool address, owlink_link_t link,
                     owlink_reason_t reason)
{
  owlink_link_status_t out;

  owlink_wl_link(status, address, &out);
  ASSERT_EQ(out.link, link);
  ASSERT_EQ(out.reason, reason);
  ASSERT_EQ(out.raw, status);
}

static void test_M06_uno_r4_status(void)
{
  check_wl(0, true, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_wl(3, true, OWLINK_LINK_UP, OWLINK_REASON_NONE);
  check_wl(3, false, OWLINK_LINK_NO_IP, OWLINK_REASON_NONE);
  check_wl(1, false, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND);
  check_wl(4, false, OWLINK_LINK_FAILED, OWLINK_REASON_CONNECT_FAILED);
  check_wl(5, false, OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST);
  check_wl(6, false, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_wl(2, false, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_wl(7, false, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_wl(8, false, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_wl(9, false, OWLINK_LINK_DOWN, OWLINK_REASON_NONE);
  check_wl(255, false, OWLINK_LINK_FAILED, OWLINK_REASON_DRIVER_ERROR);
}

/*=======================================================================================
 * The status lines, collected through their callback
 *=======================================================================================*/

static char s_out[2048];
static size_t s_out_len;
static int s_lines;

/* Collects each line followed by '\n'. A line arrives without a line ending, with the
 * context it was asked for. */
static void collect_line(void *ctx, const char *line)
{
  size_t n = strlen(line);

  ASSERT_TRUE(ctx == &s_lines);
  ASSERT_TRUE((strchr(line, '\n') == NULL) && (strchr(line, '\r') == NULL));
  if ((s_out_len + n + 1U) < sizeof(s_out))
  {
    memcpy(&s_out[s_out_len], line, n);
    s_out_len += n;
    s_out[s_out_len] = '\n';
    s_out_len++;
    s_out[s_out_len] = '\0';
  }
  s_lines++;
}

static owlink_result_t status_lines(const owlink_t *m, owlink_line_fn emit)
{
  s_out_len = 0U;
  s_out[0] = '\0';
  s_lines = 0;
  return owlink_status_lines(m, emit, &s_lines);
}

static void assert_out(const char *needle, bool want, int line)
{
  bool has = (strstr(s_out, needle) != NULL);

  s_asserts++;
  if (has != want)
  {
    fprintf(stderr, "  FAIL [%s] line %d: output %s \"%s\"\n    output was:\n%s\n", s_cur_test,
            line, want ? "lacks" : "unexpectedly has", needle, s_out);
    s_tests_fail++;
  }
}

#define ASSERT_OUT(needle)     assert_out((needle), true, (int)__LINE__)
#define ASSERT_NOT_OUT(needle) assert_out((needle), false, (int)__LINE__)

/* S32: a lock that fails. Every call changes nothing it couldn't do under the lock; a failed
 * commit is kept and retried alone, with no port call repeated. */
static void test_S32_failing_lock(void)
{
  static const owlink_network_t nets[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  owlink_port_t port = fake_port();
  owlink_config_t cfg;
  owlink_status_t st;
  uint32_t wait;
  int link_reads;
  int now_reads;
  int takes;
  int joining_at;
  int failed_at;
  int i;

  /* owlink_set_lock(): a hook that fails its trial take, or its give, isn't kept. */
  reset(NULL);
  ASSERT_EQ(owlink_init(&s_mgr, &port, NULL, "TestNet", NULL), OWLINK_OK);
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_set_lock(&s_mgr, fp_lock, NULL), OWLINK_ERR_LOCK);
  ASSERT_TRUE(s_mgr.lock_fn == NULL);
  s_lock_fail_all = false;
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_set_lock(&s_mgr, fp_lock, NULL), OWLINK_ERR_LOCK);
  ASSERT_TRUE(s_mgr.lock_fn == NULL);
  s_lock_fail_gives = false;
  ASSERT_EQ(owlink_set_lock(&s_mgr, fp_lock, NULL), OWLINK_OK);
  ASSERT_TRUE(s_mgr.lock_fn == fp_lock);

  /* Every public call with the lock failing: nothing recorded, nothing read. */
  reset(NULL);
  connect_now();
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_set_networks(&s_mgr, nets, 2U), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, s_mgr.connection), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, s_mgr.connection), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, NULL, NULL), OWLINK_ERR_LOCK);
  ASSERT_FALSE(owlink_is_connected(&s_mgr));
  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_ERR_LOCK);
  ASSERT_EQ(st.network_count, 0);
  ASSERT_EQ(st.state, OWLINK_STATE_IDLE);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_ERR_LOCK);
  ASSERT_EQ(s_lines, 1);
  ASSERT_OUT("Status      : unavailable (lock)\n");
  s_lock_fail_all = false;
  st = status();
  ASSERT_EQ(st.state, OWLINK_STATE_CONNECTED);
  ASSERT_FALSE(st.network_change_pending);
  ASSERT_TRUE(s_mgr.event_cb != NULL);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED); /* the stop wasn't recorded */
  ASSERT_LOCKING();

  /* A lock that fails every take: each due poll returns the poll period, reads no link and
   * makes no other port call; an early call reads the clock, then makes one take (the
   * poll's). Counted once the lock works again. */
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_lock_fail_all = true;
  for (i = 0; i < 3; i++)
  {
    link_reads = s_calls_link;
    s_clock += 50U;
    wait = owlink_poll(&s_mgr);
    ASSERT_EQ(wait, 50U);
    ASSERT_EQ(s_calls_link, link_reads);
    s_clock += 10U;
    takes = s_lock_take_seq;
    now_reads = s_calls_now;
    wait = owlink_poll(&s_mgr);
    ASSERT_EQ(wait, 40U);
    ASSERT_EQ(s_lock_take_seq - takes, 1);
    ASSERT_EQ(s_calls_now - now_reads, 2); /* before the take and after it */
    ASSERT_EQ(s_calls_link, link_reads);
  }
  ASSERT_EQ(s_calls_leave, 0);
  s_lock_fail_all = false;
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF); /* the drop, once the lock works */
  ASSERT_TRUE(status().counters.lock_failures >= 6U); /* one per poll, due or early */
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Lock        : ");

  /* The poll's take fails on an early poll: read as not woken; the flag stays for the next
   * poll, which runs. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_wake(&s_mgr), OWLINK_OK);
  fail_take_at(1);
  link_reads = s_calls_link;
  wait = owlink_poll(&s_mgr);
  ASSERT_TRUE(wait > 0U);
  ASSERT_EQ(s_calls_link, link_reads);
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_reads + 1);

  /* The poll's take fails on a due poll: no step, a poll period's wait; the next poll steps. */
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_clock += 50U;
  fail_take_at(1);
  link_reads = s_calls_link;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(wait, 50U);
  ASSERT_EQ(s_calls_link, link_reads);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 0, 500U);

  /* The traffic report's take fails: the report stays queued for the next poll. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  s_clock += 50U;
  fail_take_at(2); /* the poll's take, the report's */
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);

  /* The takes per poll: one for the wake flag, the clock and the requests; one more in
   * CONNECTED, for the traffic report; one per transition, for its commit. Counted right
   * after the poll (state() takes the lock too). */
  reset(NULL);
  connect_now();
  s_clock += 50U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  takes = s_lock_take_seq - takes;
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(takes, 2); /* CONNECTED, link UP, no report */
  s_clock += 10U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_lock_take_seq - takes, 1); /* an early poll */
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_clock += 40U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  takes = s_lock_take_seq - takes;
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(takes, 3); /* the poll's, the report's, FAILED's commit */
  s_clock += 50U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  takes = s_lock_take_seq - takes;
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(takes, 1); /* BACKOFF before its delay ends */
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  s_clock += 50U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  takes = s_lock_take_seq - takes;
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(takes, 1); /* JOINING, no transition */

  /* IDLE: a due poll makes one take, and one more with a change of networks pending (the
   * swap, no event); an early poll doesn't swap. */
  reset(NULL);
  (void)owlink_poll(&s_mgr);
  s_clock += 50U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_lock_take_seq - takes, 1);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  s_clock += 10U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  takes = s_lock_take_seq - takes;
  ASSERT_EQ(takes, 1);
  ASSERT_TRUE(status().network_change_pending);
  s_clock += 40U;
  takes = s_lock_take_seq;
  (void)owlink_poll(&s_mgr);
  takes = s_lock_take_seq - takes;
  ASSERT_EQ(takes, 2);
  ASSERT_FALSE(status().network_change_pending);
  ASSERT_TRUE(strcmp(status().ssid, "NetB") == 0);
  ASSERT_EQ(s_event_count, 0);

  /* IDLE, the swap's take fails: the change stays pending, the poll waits a poll period, and
   * the next due poll stores the failure and makes the change. */
  reset(NULL);
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  s_clock += 50U;
  fail_take_at(2);
  ASSERT_EQ(owlink_poll(&s_mgr), 50U);
  ASSERT_TRUE(status().network_change_pending);
  s_clock += 50U;
  (void)owlink_poll(&s_mgr);
  ASSERT_FALSE(status().network_change_pending);
  ASSERT_EQ(status().counters.lock_failures, 1U);
  ASSERT_EQ(s_event_count, 0);
  ASSERT_LOCKING();

  /* A failed commit is kept and retried alone: at the restart threshold, one radio_restart()
   * and one RADIO_RESTARTED. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(5U);
  s_lock_fail_after_port = true;
  run_restarts(1);
  advance(5000U);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_RADIO_RESTARTED), 1);
  ASSERT_EQ(status().counters.radio_restarts, 1);
  ASSERT_TRUE(status().counters.lock_failures >= 1U);
  ASSERT_LOCKING();

  /* JOINING with AUTH_FAILED: the reason kept (not a later JOIN_TIMEOUT), one leave(). */
  reset(NULL);
  join_now();
  s_lock_fail_after_port = true;
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(150U); /* the failed commit, then its retry a poll period later */
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  check_event(first_event(OWLINK_EVENT_FAILED), OWLINK_EVENT_FAILED, OWLINK_REASON_AUTH_FAILED,
              202, 500U);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(status().counters.lock_failures, 1); /* the commit did fail once */

  /* NO_TRAFFIC with two networks: not lost; traffic unproven and the next network chosen. */
  reset_networks(NULL, nets, 2U);
  connect_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  s_lock_fail_after_port = true;
  advance(150U);
  check_event(first_event(OWLINK_EVENT_FAILED), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0,
              500U);
  ASSERT_TRUE(s_mgr.traffic_unproven);
  ASSERT_EQ(status().network, 1);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(status().counters.lock_failures, 1);

  /* RECOVERY_TIMEOUT kept (not LINK_LOST). */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.recovery_timeout_ms = 1000U;
  reset(&cfg);
  connect_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  s_lock_fail_after_port = true;
  advance(1100U);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  check_event(first_event(OWLINK_EVENT_FAILED), OWLINK_EVENT_FAILED,
              OWLINK_REASON_RECOVERY_TIMEOUT, 0, 500U);
  ASSERT_EQ(status().counters.lock_failures, 1);

  /* A join that couldn't start, its JOINING commit failing: JOINING, then leave() and FAILED
   * DRIVER_ERROR at the retry; never a FAILED alone, never a second join(). */
  reset(NULL);
  s_join_ok = false;
  s_lock_fail_after_port = true; /* join() is the first port call: JOINING's commit fails */
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(200U);
  joining_at = -1;
  failed_at = -1;
  for (i = 0; i < s_event_count; i++)
  {
    if ((s_events[i].id == OWLINK_EVENT_JOINING) && (joining_at < 0))
    {
      joining_at = i;
    }
    if ((s_events[i].id == OWLINK_EVENT_FAILED) && (failed_at < 0))
    {
      failed_at = i;
    }
  }
  ASSERT_TRUE((joining_at >= 0) && (failed_at > joining_at));
  ASSERT_EQ(s_calls_join, 1);
  ASSERT_EQ(s_calls_leave, 1);
  check_event(&s_events[failed_at], OWLINK_EVENT_FAILED, OWLINK_REASON_DRIVER_ERROR, 0, 500U);
  ASSERT_EQ(status().counters.join_attempts, 1);
  ASSERT_EQ(status().counters.lock_failures, 1);

  /* STOPPED and NETWORK_CHANGED: one leave() each, one event each. */
  reset(NULL);
  connect_now();
  s_lock_fail_after_port = true;
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(150U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_STOPPED), 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_DISCONNECTED), 1);
  ASSERT_EQ(status().counters.lock_failures, 1);

  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  s_lock_fail_after_port = true;
  advance(150U);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 1);
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
  ASSERT_EQ(status().counters.lock_failures, 1);

  /* A failed give: the change stands, counted. */
  reset(NULL);
  connect_now();
  s_lock_fail_gives = true;
  s_clock += 50U;
  (void)owlink_poll(&s_mgr);
  s_lock_fail_gives = false;
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(status().counters.lock_failures >= 1U);
}

/* S33: an SSID and a password one byte too long. */
#define S33_LONG_SSID     "0123456789abcdef0123456789abcdefX"
#define S33_LONG_PASSWORD "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefX"

static int s_trial_calls;    /* S33: calls of trial_lock() */
static int s_other_cb_calls; /* S33: calls of other_cb() */
static unsigned char s_pattern[sizeof(owlink_t)];

/* S33: a second lock hook for owlink_set_lock()'s trial. *arg is its mode: 1 fails every
 * take, 2 every give, 0 neither. */
static bool trial_lock(void *arg, bool lock)
{
  int mode = *(const int *)arg;

  s_trial_calls++;
  return lock ? (mode != 1) : (mode != 2);
}

/* S33: a callback other than on_event(), counting its calls. */
static void other_cb(void *user, const owlink_event_t *event)
{
  (void)user;
  (void)event;
  s_other_cb_calls++;
}

/* S33: @p n bytes at @p p are all 0. */
static bool all_zero(const void *p, size_t n)
{
  const unsigned char *bytes = (const unsigned char *)p;
  bool zero = true;
  size_t i;

  for (i = 0U; i < n; i++)
  {
    if (bytes[i] != 0U)
    {
      zero = false;
    }
  }
  return zero;
}

/* S33: fill @p m with a pattern no init leaves; is_pattern() tells whether it is still there. */
static void fill_pattern(owlink_t *m)
{
  (void)memset(s_pattern, 0xA5, sizeof(s_pattern));
  (void)memcpy(m, s_pattern, sizeof(*m));
}

static bool is_pattern(const owlink_t *m)
{
  return memcmp(m, s_pattern, sizeof(*m)) == 0;
}

/* S33: every function's result codes, in the order it checks (docs/api.md); C only. */
static void test_S33_result_codes(void)
{
  static const char *const names[17] = {
      "OK",         "ERR_NULL", "ERR_NOT_INIT", "ERR_SSID",         "ERR_PASSWORD",
      "ERR_NETWORKS", "ERR_CONFIG", "ERR_PORT",  "ERR_LOCK",         "ERR_UNLOCK",
      "ERR_NOT_CONNECTED", "ERR_STALE", "ERR_UNSUPPORTED", "ERR_PLATFORM", "ERR_NO_ENTRY",
      "ERR_BSSID", "ERR_STORAGE"};
  static const owlink_result_t codes[17] = {
      OWLINK_OK,          OWLINK_ERR_NULL,     OWLINK_ERR_NOT_INIT, OWLINK_ERR_SSID,
      OWLINK_ERR_PASSWORD, OWLINK_ERR_NETWORKS, OWLINK_ERR_CONFIG,   OWLINK_ERR_PORT,
      OWLINK_ERR_LOCK,    OWLINK_ERR_UNLOCK,   OWLINK_ERR_NOT_CONNECTED, OWLINK_ERR_STALE,
      OWLINK_ERR_UNSUPPORTED, OWLINK_ERR_PLATFORM, OWLINK_ERR_NO_ENTRY, OWLINK_ERR_BSSID,
      OWLINK_ERR_STORAGE};
  static const owlink_bssid_t group_pins[3] = {
      {{0U, 0U, 0U, 0U, 0U, 0U}}, {{0x01U, 0U, 0U, 0U, 0U, 1U}}, {{0U, 0U, 0U, 0U, 0U, 0U}}};
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  /* A good entry, then a bad password, then a bad SSID: the first bad one counts. */
  static const owlink_network_t bad_entries[3] = {
      {"NetA", NULL}, {"NetB", S33_LONG_PASSWORD}, {"", NULL}};
  static owlink_t blank;    /* zero-filled: not initialised */
  static owlink_t zero_mgr; /* to compare with */
  owlink_port_t port = fake_port();
  owlink_port_t no_info = fake_port();
  owlink_config_t cfg;
  owlink_config_t bad;
  owlink_config_t health;
  owlink_status_t st;
  owlink_info_t info;
  owlink_t m;
  uint32_t conn;
  int link_reads;
  int mode;
  int i;

  /* owlink_result_name(): the numbers are fixed (OWLINK_OK 0, then 1 to 16 as listed); each
   * name is the constant's without OWLINK_; "?" out of range, a negative value too. */
  for (i = 0; i < 17; i++)
  {
    ASSERT_EQ(codes[i], i);
    ASSERT_TRUE(strcmp(owlink_result_name(codes[i]), names[i]) == 0);
  }
  ASSERT_TRUE(strcmp(owlink_result_name((owlink_result_t)17), "?") == 0);
  ASSERT_TRUE(strcmp(owlink_result_name((owlink_result_t)-1), "?") == 0);

  /* The reasons: OWLINK_REASON_ROAMING appended (the count grows by one), its name. Read from
   * an array: MSVC's /W4 flags a constant comparison. */
  {
    static const int reasons[2] = {(int)OWLINK_REASON_ROAMING, (int)OWLINK_REASON_COUNT};

    ASSERT_EQ(reasons[0], 12);
    ASSERT_EQ(reasons[1], 13);
  }
  ASSERT_TRUE(strcmp(owlink_reason_name(OWLINK_REASON_ROAMING), "ROAMING") == 0);
  ASSERT_TRUE(strcmp(owlink_reason_name(OWLINK_REASON_COUNT), "?") == 0);
  ASSERT_TRUE(owlink_reason_hint(OWLINK_REASON_ROAMING) == NULL);

  /* owlink_config_defaults(). */
  ASSERT_EQ(owlink_config_defaults(NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  ASSERT_EQ(cfg.poll_period_ms, OWLINK_DEFAULT_POLL_PERIOD_MS);
  bad = cfg;
  bad.jitter_pct = 101U;
  no_info.info = NULL;

  /* owlink_init(): the manager, the port (NULL, then incomplete), the configuration, health on
   * a port without a probe, the SSID, then the password; the first that fails gives the
   * result, and *m is left as it was. */
  fill_pattern(&m);
  ASSERT_EQ(owlink_init(NULL, NULL, &bad, "", S33_LONG_PASSWORD), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init(&m, NULL, &bad, "", S33_LONG_PASSWORD), OWLINK_ERR_NULL);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &no_info, &bad, "", S33_LONG_PASSWORD), OWLINK_ERR_PORT);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, &bad, "", S33_LONG_PASSWORD), OWLINK_ERR_CONFIG);
  ASSERT_TRUE(is_pattern(&m));
  /* Health on with no probe: after the configuration, before the SSID. */
  health = cfg;
  health.health_period_ms = 30000U;
  health.health_failures = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &health, "", S33_LONG_PASSWORD), OWLINK_ERR_CONFIG);
  health.health_failures = 2U;
  ASSERT_EQ(owlink_init(&m, &port, &health, "", S33_LONG_PASSWORD), OWLINK_ERR_UNSUPPORTED);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, NULL, NULL, S33_LONG_PASSWORD), OWLINK_ERR_SSID);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "", S33_LONG_PASSWORD), OWLINK_ERR_SSID);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, &cfg, S33_LONG_SSID, NULL), OWLINK_ERR_SSID);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "TestNet", S33_LONG_PASSWORD), OWLINK_ERR_PASSWORD);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "TestNet", NULL), OWLINK_OK);
  ASSERT_FALSE(is_pattern(&m));

  /* owlink_init_networks(): as owlink_init() for the manager, the port and the configuration;
   * then the list (NULL), its count, and the first bad entry. */
  fill_pattern(&m);
  ASSERT_EQ(owlink_init_networks(NULL, NULL, &bad, NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init_networks(&m, NULL, &bad, NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init_networks(&m, &no_info, &bad, NULL, 0U), OWLINK_ERR_PORT);
  ASSERT_EQ(owlink_init_networks(&m, &port, &bad, NULL, 0U), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_init_networks(&m, &port, &health, NULL, 0U), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, bad_entries, 0U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, bad_entries, 256U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, bad_entries, 3U), OWLINK_ERR_PASSWORD);
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, &bad_entries[2], 1U), OWLINK_ERR_SSID);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, bad_entries, 1U), OWLINK_OK);
  ASSERT_FALSE(is_pattern(&m));

  /* owlink_init_networks_bssid(): as owlink_init_networks(), the pins checked with each entry
   * after its SSID and password (a group pin: OWLINK_ERR_BSSID; a pin on a port without
   * join_bssid: OWLINK_ERR_UNSUPPORTED). scan_bssid without join_bssid: with the health step. */
  fill_pattern(&m);
  ASSERT_EQ(owlink_init_networks_bssid(NULL, NULL, &bad, NULL, group_pins, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &no_info, &bad, NULL, group_pins, 0U), OWLINK_ERR_PORT);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, &bad, NULL, group_pins, 0U),
            OWLINK_ERR_CONFIG);
  health = cfg;
  health.scan_bssid = true;
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, &health, NULL, group_pins, 0U),
            OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, NULL, group_pins, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, two, group_pins, 0U),
            OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, bad_entries, group_pins, 3U),
            OWLINK_ERR_PASSWORD); /* entry 1: its password before its pin */
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, two, group_pins, 2U), OWLINK_ERR_BSSID);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, two, NULL, 2U), OWLINK_OK);
  ASSERT_FALSE(is_pattern(&m));

  /* A NULL manager, then a zero-filled one: NULL, then NOT_INIT, before any other check; the
   * zero-filled manager stays as it is, and owlink_poll() returns the default period. */
  ASSERT_EQ(owlink_set_network(NULL, "", NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_network(&blank, "", NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_set_networks(NULL, NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_networks(&blank, NULL, 0U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_set_networks_bssid(NULL, NULL, group_pins, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_networks_bssid(&blank, NULL, group_pins, 0U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_set_event_cb(NULL, on_event, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_event_cb(&blank, on_event, NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_set_lock(NULL, NULL, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_lock(&blank, NULL, NULL), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_start(NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_start(&blank), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_stop(NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_stop(&blank), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_wake(NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_wake(&blank), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_report_no_traffic(NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_report_no_traffic(&blank, 0U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_report_traffic_ok(NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_report_traffic_ok(&blank, 0U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_poll(NULL), 50);
  ASSERT_EQ(owlink_poll(&blank), 50);
  ASSERT_EQ(owlink_poll(&blank), OWLINK_DEFAULT_POLL_PERIOD_MS);
  ASSERT_FALSE(owlink_is_connected(NULL));
  ASSERT_FALSE(owlink_is_connected(&blank));
  ASSERT_TRUE(memcmp(&blank, &zero_mgr, sizeof(blank)) == 0);

  /* owlink_get_status() and owlink_get_info(): out first (NULL: nothing written), then *out is
   * zeroed, then the manager. */
  ASSERT_EQ(owlink_get_status(NULL, NULL), OWLINK_ERR_NULL);
  (void)memset(&st, 0xA5, sizeof(st));
  ASSERT_EQ(owlink_get_status(NULL, &st), OWLINK_ERR_NULL);
  ASSERT_TRUE(all_zero(&st, sizeof(st)));
  (void)memset(&st, 0xA5, sizeof(st));
  ASSERT_EQ(owlink_get_status(&blank, &st), OWLINK_ERR_NOT_INIT);
  ASSERT_TRUE(all_zero(&st, sizeof(st)));
  ASSERT_EQ(owlink_get_info(NULL, NULL), OWLINK_ERR_NULL);
  (void)memset(&info, 0xA5, sizeof(info));
  ASSERT_EQ(owlink_get_info(NULL, &info), OWLINK_ERR_NULL);
  ASSERT_TRUE(all_zero(&info, sizeof(info)));
  (void)memset(&info, 0xA5, sizeof(info));
  ASSERT_EQ(owlink_get_info(&blank, &info), OWLINK_ERR_NOT_INIT);
  ASSERT_TRUE(all_zero(&info, sizeof(info)));

  /* owlink_set_network(s)(): the arguments before the lock; LOCK records nothing. */
  reset(NULL);
  connect_now();
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_set_network(&s_mgr, NULL, S33_LONG_PASSWORD), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", S33_LONG_PASSWORD), OWLINK_ERR_PASSWORD);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", NULL), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_set_networks(&s_mgr, NULL, 0U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 0U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 256U), OWLINK_ERR_NETWORKS);
  ASSERT_EQ(owlink_set_networks(&s_mgr, bad_entries, 3U), OWLINK_ERR_PASSWORD);
  ASSERT_EQ(owlink_set_networks(&s_mgr, &bad_entries[2], 1U), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 2U), OWLINK_ERR_LOCK);
  s_lock_fail_all = false;
  ASSERT_FALSE(status().network_change_pending);

  /* UNLOCK (a failed give): the request stands and is carried out at the next due poll. */
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  ASSERT_TRUE(status().network_change_pending);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_NETWORK_CHANGED);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 2U), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  advance(60U);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetA"));
  ASSERT_EQ(status().network_count, 2);
  ASSERT_LOCKING();

  /* owlink_set_event_cb(): LOCK keeps the callback; UNLOCK sets it (it is called). */
  reset(NULL);
  s_other_cb_calls = 0;
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, other_cb, NULL), OWLINK_ERR_LOCK);
  s_lock_fail_all = false;
  connect_now();
  ASSERT_EQ(s_event_count, 3);
  ASSERT_EQ(s_other_cb_calls, 0);
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, other_cb, NULL), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_EQ(s_other_cb_calls, 2); /* DISCONNECTED, STOPPED */
  ASSERT_EQ(s_event_count, 3);
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, NULL, NULL), OWLINK_OK);
  ASSERT_LOCKING();

  /* owlink_set_lock() on a manager with a hook: NULL fn is no lock (OK); a hook failing its
   * trial take, or its trial give, is LOCK and the old hook stays (the next call takes it). */
  reset(NULL);
  s_trial_calls = 0;
  mode = 1;
  ASSERT_EQ(owlink_set_lock(&s_mgr, trial_lock, &mode), OWLINK_ERR_LOCK);
  ASSERT_EQ(s_trial_calls, 1); /* the take only */
  mode = 2;
  ASSERT_EQ(owlink_set_lock(&s_mgr, trial_lock, &mode), OWLINK_ERR_LOCK);
  ASSERT_EQ(s_trial_calls, 3); /* a take, then the give */
  ASSERT_TRUE(s_mgr.lock_fn == fp_lock);
  s_lock_calls = 0;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  ASSERT_EQ(s_lock_calls, 1);
  ASSERT_EQ(s_trial_calls, 3);
  mode = 0;
  ASSERT_EQ(owlink_set_lock(&s_mgr, trial_lock, &mode), OWLINK_OK);
  ASSERT_TRUE(s_mgr.lock_fn == trial_lock);
  ASSERT_EQ(owlink_set_lock(&s_mgr, NULL, NULL), OWLINK_OK);
  ASSERT_TRUE(s_mgr.lock_fn == NULL);
  ASSERT_EQ(owlink_set_lock(&s_mgr, fp_lock, NULL), OWLINK_OK);
  ASSERT_LOCKING();

  /* owlink_start(), owlink_stop(), owlink_wake(): LOCK records nothing; UNLOCK records, and
   * the next due poll carries it out. */
  reset(NULL);
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_ERR_LOCK);
  s_lock_fail_all = false;
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_wake(&s_mgr), OWLINK_ERR_LOCK);
  s_lock_fail_all = false;
  ASSERT_FALSE(s_mgr.wake_requested);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  s_clock += 5U; /* not due */
  link_reads = s_calls_link;
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_wake(&s_mgr), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_reads + 1); /* the wake was recorded: the poll ran */
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_LOCKING();

  /* owlink_get_status(): LOCK leaves *out zeroed (network_count 0); UNLOCK fills it.
   * owlink_get_info() takes no lock. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_get_status(&s_mgr, NULL), OWLINK_ERR_NULL);
  (void)memset(&st, 0xA5, sizeof(st));
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_get_info(&s_mgr, &info), OWLINK_OK);
  s_lock_fail_all = false;
  ASSERT_TRUE(all_zero(&st, sizeof(st)));
  ASSERT_TRUE(info.has_ip && (info.ip[3] == 23U));
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  ASSERT_EQ(st.state, OWLINK_STATE_CONNECTED);
  ASSERT_EQ(st.network_count, 1);
  ASSERT_EQ(st.connection, 1);
  ASSERT_TRUE(ssid_is(st.ssid, "TestNet"));
  ASSERT_LOCKING();

  /* The traffic reports: LOCK before NOT_CONNECTED; NOT_CONNECTED, STALE, OK. With a failed
   * give: UNLOCK, and recorded only if it would have been OK. */
  reset(NULL);
  join_now();
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 0U), OWLINK_ERR_LOCK);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, 0U), OWLINK_ERR_LOCK);
  s_lock_fail_all = false;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 1U), OWLINK_ERR_NOT_CONNECTED);
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, 1U), OWLINK_ERR_UNLOCK); /* NOT_CONNECTED */
  s_lock_fail_gives = false;
  ASSERT_EQ(s_mgr.traffic_report, 0); /* nothing recorded */
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  conn = status().connection;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn + 1U), OWLINK_ERR_STALE);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, conn + 1U), OWLINK_ERR_STALE);
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn + 1U), OWLINK_ERR_UNLOCK); /* STALE */
  s_lock_fail_gives = false;
  ASSERT_EQ(s_mgr.traffic_report, 0);
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, conn), OWLINK_ERR_UNLOCK); /* recorded */
  s_lock_fail_gives = false;
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);
  ASSERT_LOCKING();

  /* owlink_status_lines(): NULL emits nothing; NOT_INIT and LOCK one line each; UNLOCK and OK
   * every line. */
  ASSERT_EQ(status_lines(NULL, collect_line), OWLINK_ERR_NULL);
  ASSERT_EQ(s_lines, 0);
  ASSERT_EQ(status_lines(&blank, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(s_lines, 0);
  ASSERT_EQ(status_lines(&blank, collect_line), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(s_lines, 1);
  ASSERT_OUT("Status      : not initialised\n");
  reset(NULL);
  connect_now();
  s_lock_fail_all = true;
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_ERR_LOCK);
  s_lock_fail_all = false;
  ASSERT_EQ(s_lines, 1);
  ASSERT_OUT("Status      : unavailable (lock)\n");
  s_lock_fail_gives = true;
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  ASSERT_EQ(s_lines, 8);
  ASSERT_OUT("State       : CONNECTED for 0 s\n");
  ASSERT_OUT("Restarts    : 0 radio restarts\n");
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_EQ(s_lines, 8);
  ASSERT_OUT("SSID        : TestNet\n");
  ASSERT_LOCKING();
}

static void test_C01_status_connected(void)
{
  reset(NULL);
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("State       : CONNECTED for 0 s\n");
  ASSERT_OUT("SSID        : TestNet\n");
  ASSERT_OUT("IP          : 192.168.1.23\n");
  ASSERT_OUT("RSSI        : -54 dBm\n");
  ASSERT_OUT("Last failure: none\n");
  ASSERT_OUT("Joins       : 1 attempts, 1 connected, 0 failures\n");
  ASSERT_OUT("Disconnects : 0\n");
  ASSERT_OUT("Restarts    : 0 radio restarts\n");
  ASSERT_NOT_OUT("Hint");
  ASSERT_NOT_OUT("secret-pass");
  ASSERT_NOT_OUT("Next retry");
  ASSERT_LOCKING();
}

static void test_C02_status_backoff(void)
{
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("State       : BACKOFF");
  ASSERT_OUT("Last failure: AUTH_FAILED (code 202), 0 s ago\n");
  ASSERT_OUT("Hint        : check the password (a weak signal can cause this too)\n");
  ASSERT_OUT("Next retry  : in 0.");
  ASSERT_NOT_OUT("secret-pass");
  ASSERT_LOCKING();
}

static void test_C03_status_failure_without_hint(void)
{
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Last failure: LINK_LOST");
  ASSERT_OUT("Disconnects : 1\n");
  ASSERT_OUT("Next retry  : in ");
  ASSERT_NOT_OUT("Hint");
  ASSERT_TRUE(owlink_reason_hint(OWLINK_REASON_LINK_LOST) == NULL);
  ASSERT_TRUE(owlink_reason_hint(OWLINK_REASON_JOIN_TIMEOUT) != NULL);
}

static void test_C04_status_null_arguments(void)
{
  reset(NULL);
  connect_now();
  ASSERT_EQ(status_lines(NULL, collect_line), OWLINK_ERR_NULL);
  ASSERT_EQ(s_lines, 0);
  ASSERT_EQ(status_lines(&s_mgr, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(s_lines, 0);
}

static void test_C05_status_several_networks(void)
{
  static const owlink_network_t nets[2] = {
      {"0123456789abcdef0123456789abcdef", NULL}, {"NetB", NULL}};

  /* Several networks: the one tried next with its place (from 1), and the network of the
   * failure, on a line long enough for a 32-byte SSID and the longest reason and code. */
  reset_networks(NULL, nets, 2U);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_RECOVERY_TIMEOUT, INT32_MIN);
  advance(60U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("SSID        : NetB (2 of 2)\n");
  ASSERT_OUT("Last failure: RECOVERY_TIMEOUT (code -2147483648) on "
             "0123456789abcdef0123456789abcdef, 0 s ago\n");

  /* One network: the lines as before; NO_TRAFFIC has a hint. */
  reset(NULL);
  connect_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("SSID        : TestNet\n");
  ASSERT_OUT("Last failure: NO_TRAFFIC (code 0), 0 s ago\n");
  ASSERT_OUT("Hint        : check the router, or the address the application checks\n");
  ASSERT_NOT_OUT(" of ");
  ASSERT_NOT_OUT(" on ");

  /* After a change of networks the failure's network is unknown: no " on ". */
  {
    static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};

    reset_networks(NULL, s_three, 3U);
    join_now();
    set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
    advance(60U);
    ASSERT_TRUE(ssid_is(status().failure_ssid, "NetA"));
    ASSERT_EQ(owlink_set_networks(&s_mgr, two, 2U), OWLINK_OK);
    advance(60U);
    ASSERT_TRUE(ssid_is(status().failure_ssid, ""));
    ASSERT_TRUE(status().has_failure);
    ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
    ASSERT_OUT("Last failure: AUTH_FAILED (code 202), 0 s ago\n");
    ASSERT_NOT_OUT(" on ");
  }
  ASSERT_LOCKING();
}

/*=======================================================================================
 * Main
 *=======================================================================================*/

/* S34: a port that can't join an open network (owlink_port_t.no_open_networks). */
static void test_S34_port_without_open_networks(void)
{
  owlink_port_t port = fake_port();
  owlink_port_t plain = fake_port();
  owlink_t m;
  static const owlink_network_t mixed[2] = {{"NetA", "pass-a"}, {"Open", NULL}};
  static const owlink_network_t secured[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  owlink_status_t st;

  reset(NULL);
  port.no_open_networks = true;

  /* init(): a NULL password is refused, after the SSID check; *m stays as it was. An empty
   * password is a password, passed to the driver as it is. */
  fill_pattern(&m);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "Open", NULL), OWLINK_ERR_UNSUPPORTED);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init(&m, &port, NULL, "", NULL), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "Open", ""), OWLINK_OK);
  ASSERT_EQ(owlink_init(&m, &port, NULL, "NetA", "pass-a"), OWLINK_OK);

  /* init_networks(): one open entry refuses the list */
  fill_pattern(&m);
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, mixed, 2U), OWLINK_ERR_UNSUPPORTED);
  ASSERT_TRUE(is_pattern(&m));
  ASSERT_EQ(owlink_init_networks(&m, &port, NULL, secured, 2U), OWLINK_OK);

  /* A port without the field set, as every other port: open networks are joined */
  ASSERT_EQ(owlink_init(&m, &plain, NULL, "Open", NULL), OWLINK_OK);
  ASSERT_EQ(owlink_init_networks(&m, &plain, NULL, mixed, 2U), OWLINK_OK);

  /* set_network(s) on a manager of that port: refused before the lock is taken (the
   * arguments come first), nothing pending, no join */
  ASSERT_EQ(owlink_init(&s_mgr, &port, NULL, "TestNet", "secret-pass"), OWLINK_OK);
  after_init();
  ASSERT_EQ(owlink_set_network(&s_mgr, "Open", NULL), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_set_networks(&s_mgr, mixed, 2U), OWLINK_ERR_UNSUPPORTED);
  s_lock_fail_all = true;
  ASSERT_EQ(owlink_set_network(&s_mgr, "Open", NULL), OWLINK_ERR_UNSUPPORTED);
  s_lock_fail_all = false;
  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_OK);
  ASSERT_FALSE(st.network_change_pending);
  ASSERT_EQ(owlink_set_network(&s_mgr, "NetB", "pass-b"), OWLINK_OK);
  ASSERT_EQ(owlink_get_status(&s_mgr, &st), OWLINK_OK);
  ASSERT_TRUE(st.network_change_pending);
  ASSERT_EQ(s_calls_join, 0);
}

/* S35: a take of the lock that blocks while the clock moves on: the poll decides on the time
 * read after it. */
static void test_S35_blocking_take(void)
{
  owlink_config_t cfg;
  uint32_t wait;
  uint64_t in_state;
  int link_reads;

  /* 10 ms before the poll is due, the take lasts 15 ms: the poll is due, and runs. */
  reset(NULL);
  connect_now();
  s_clock += 40U;
  link_reads = s_calls_link;
  s_take_blocks_ms = 15U;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_reads + 1);
  ASSERT_EQ(wait, 50U); /* a full period from after the step, not the 10 ms left before */
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_LOCKING();

  /* 10 ms before the join timeout, the take lasts 15 ms: the timeout is reached at this poll. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  in_state = status().time_in_state_ms;
  ASSERT_TRUE(in_state < 990U);
  s_clock += 990U - (uint32_t)in_state; /* 990 ms in JOINING */
  s_take_blocks_ms = 15U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_JOIN_TIMEOUT);
  ASSERT_LOCKING();
}

/*=======================================================================================
 * Choosing the network (S36 to S40)
 *=======================================================================================*/

/* The defaults with @p select and @p prefer_last. */
static owlink_config_t policy(owlink_select_t select, bool prefer_last)
{
  owlink_config_t cfg;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.select = (uint8_t)select;
  cfg.prefer_last = prefer_last;
  return cfg;
}

/* Run until the next join starts (bounded). */
static void run_until_join(void)
{
  int joins = s_calls_join;
  int guard = 0;

  while ((s_calls_join == joins) && (guard < 2000))
  {
    advance(50U);
    guard++;
  }
  ASSERT_TRUE(s_calls_join > joins);
}

/* The join in progress fails (AP_NOT_FOUND, which never escalates), then the next join. */
static void fail_and_rejoin(void)
{
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  run_until_join();
}

/* Join @p k (from 0) went to @p ssid. */
static bool joined(int k, const char *ssid)
{
  return (k >= 0) && (k < s_calls_join) && (k < MAX_JOINS) && ssid_is(s_join_ssid[k], ssid);
}

/* STRONGEST (and @p prefer_last) over a scan of NetB -70 and NetC -50 (NetA unseen): NetC's
 * join fails, then NetB connects. */
static void connect_b_after_c(bool prefer_last)
{
  owlink_config_t cfg = policy(OWLINK_SELECT_STRONGEST, prefer_last);

  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  scan_add("NetC", -50);
  join_now();
  ASSERT_TRUE(joined(0, "NetC"));
  fail_and_rejoin();
  ASSERT_TRUE(joined(1, "NetB"));
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
}

static void test_S36_choose_by_scan(void)
{
  owlink_config_t cfg;
  int scans;

  /* STRONGEST: a scan first, then NetC (-50), NetB (-70), NetA (unseen); every network tried,
   * a new round scans again. STARTED and SCANNING name the list's first, JOINING the chosen. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  scan_add("NetC", -50);
  join_now();
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  check_join(0, "NetC", NULL);
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_STARTED)->ssid, "NetA"));
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_SCANNING)->ssid, "NetA"));
  ASSERT_TRUE(ssid_is(first_event(OWLINK_EVENT_JOINING)->ssid, "NetC"));
  ASSERT_TRUE(ssid_is(status().ssid, "NetC"));
  ASSERT_EQ(status().network, 2);
  fail_and_rejoin();
  fail_and_rejoin();
  ASSERT_EQ(s_calls_scan_start, 1);
  check_join(1, "NetB", "pass-b");
  check_join(2, "NetA", "pass-a");
  fail_and_rejoin();
  ASSERT_EQ(s_calls_scan_start, 2);
  check_join(3, "NetC", NULL);
  ASSERT_EQ(count_events(OWLINK_EVENT_SCANNING), 2);
  ASSERT_EQ(status().counters.failures, 3);
  ASSERT_TRUE(ssid_is(status().failure_ssid, "NetA"));

  /* SEEN: the same scan, the seen networks in list order (NetB, NetC), then NetA. */
  cfg = policy(OWLINK_SELECT_SEEN, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  scan_add("NetC", -50);
  join_now();
  fail_and_rejoin();
  fail_and_rejoin();
  ASSERT_TRUE(joined(0, "NetB"));
  ASSERT_TRUE(joined(1, "NetC"));
  ASSERT_TRUE(joined(2, "NetA"));
  ASSERT_EQ(s_calls_scan_start, 1);

  /* prefer_last: NetB connected last, so after stop() and start() it goes first, with no
   * scan; when its join fails, a scan and the strongest untried, NetC. */
  connect_b_after_c(true);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  scans = s_calls_scan_start;
  join_now();
  ASSERT_EQ(s_calls_scan_start, scans);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetB"));
  fail_and_rejoin();
  ASSERT_EQ(s_calls_scan_start, scans + 1);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetC"));

  /* A change of networks forgets the last connected: the same list again, and the first join
   * comes from a scan (NetC), not NetB. */
  connect_b_after_c(true);
  scans = s_calls_scan_start;
  ASSERT_EQ(owlink_set_networks(&s_mgr, s_three, 3U), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  run_until_join();
  ASSERT_EQ(first_event(OWLINK_EVENT_NETWORK_CHANGED) != NULL, true);
  ASSERT_EQ(s_calls_scan_start, scans + 1);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetC"));
  ASSERT_LOCKING();
}

static void test_S37_rounds(void)
{
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  static const char *const s29_order[6] = {"NetA", "NetB", "NetC", "NetA", "NetB", "NetC"};
  owlink_config_t cfg;
  int scans;
  int i;
  int k;

  /* Connected to NetB: a drop retries NetB with no scan; when that join fails, a scan and the
   * strongest untried (NetC: NetB is tried in this round). */
  connect_b_after_c(false);
  scans = s_calls_scan_start;
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_LINK_LOST, 0, 500U);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, scans);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetB"));
  fail_and_rejoin();
  ASSERT_EQ(s_calls_scan_start, scans + 1);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetC"));

  /* NO_TRAFFIC on NetB: the next choice excludes NetB, with prefer_last too. */
  for (i = 0; i < 2; i++)
  {
    connect_b_after_c(i == 1);
    ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
    advance(60U);
    check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_NO_TRAFFIC, 0, 500U);
    set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
    run_until_join();
    ASSERT_TRUE(joined(s_calls_join - 1, "NetC"));
  }

  /* Connected, then the interface off past the backoff: INTERFACE_OFF starts a new round, so
   * the next join comes from a scan (NetC), not the plain retry of NetB. */
  connect_b_after_c(false);
  scans = s_calls_scan_start;
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(1000U);
  ASSERT_TRUE(first_event(OWLINK_EVENT_INTERFACE_OFF) != NULL);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, scans + 1);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetC"));

  /* A STARTING timeout, then BACKOFF: the round is fresh (a scan, NetC). */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  scan_add("NetC", -50);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(5100U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_DRIVER_ERROR], 1);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_TRUE(joined(0, "NetC"));

  /* ORDER with prefer_last, before anything connected: S29's order exactly (A, B, C, A, B,
   * then C after the radio restart), the same as ORDER alone. */
  for (i = 0; i < 2; i++)
  {
    cfg = policy(OWLINK_SELECT_ORDER, i == 1);
    cfg.join_timeout_ms = 1000U;
    reset_networks(&cfg, s_three, 3U);
    join_now();
    set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
    run_failures(5U);
    run_restarts(1);
    run_until_join();
    ASSERT_EQ(s_calls_join, 6);
    for (k = 0; k < 6; k++)
    {
      ASSERT_TRUE(joined(k, s29_order[k]));
    }
  }

  /* RADIO_RESTARTED starts a new round: a scan again. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  cfg.join_timeout_ms = 1000U;
  cfg.restart_after_failures = 1U;
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  scan_add("NetC", -50);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_restarts(1);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_TRUE(joined(s_calls_join - 1, "NetC"));

  /* No scan when only one untried network is left: NetA connected, then dropped, its plain
   * retry fails: NetB, with no scan. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, two, 2U);
  scan_add("NetA", -50);
  join_now();
  ASSERT_TRUE(joined(0, "NetA"));
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  run_until_join();
  ASSERT_TRUE(joined(1, "NetA"));
  fail_and_rejoin();
  ASSERT_TRUE(joined(2, "NetB"));
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_LOCKING();
}

static void test_S38_no_scan(void)
{
  static const owlink_network_t one[1] = {{"NetA", "pass-a"}};
  owlink_config_t cfg;
  uint64_t in_state;
  int leaves;

  /* One network: no scan, even with STRONGEST. ORDER on a scanning port: no scan. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, one, 1U);
  join_now();
  ASSERT_EQ(s_calls_scan_start, 0);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  cfg = policy(OWLINK_SELECT_ORDER, false);
  reset_scan(&cfg, s_three, 3U);
  join_now();
  ASSERT_EQ(s_calls_scan_start, 0);
  ASSERT_TRUE(joined(0, "NetA"));

  /* STRONGEST on a port that can't scan: list order, no SCANNING. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_networks(&cfg, s_three, 3U);
  join_now();
  fail_and_rejoin();
  ASSERT_TRUE(joined(0, "NetA"));
  ASSERT_TRUE(joined(1, "NetB"));
  ASSERT_EQ(count_events(OWLINK_EVENT_SCANNING), 0);

  /* A scan that can't start: list order for the round (no second try), no failure. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetC", -50);
  s_scan_start_ok = false;
  join_now();
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_SCANNING), 0);
  ASSERT_TRUE(joined(0, "NetA"));
  ASSERT_EQ(status().counters.failures, 0);
  fail_and_rejoin();
  ASSERT_TRUE(joined(1, "NetB"));
  ASSERT_EQ(s_calls_scan_start, 1);

  /* A scan that fails: SCANNING, then list order, no failure. */
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetC", -50);
  s_scan_poll = OWLINK_SCAN_FAILED;
  join_now();
  ASSERT_EQ(count_events(OWLINK_EVENT_SCANNING), 1);
  ASSERT_TRUE(joined(0, "NetA"));
  ASSERT_EQ(status().counters.failures, 0);

  /* A scan that never ends: at scan_timeout_ms, list order; the wait never passes it. */
  cfg.scan_timeout_ms = 1000U;
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetC", -50);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_SCANNING);
  in_state = status().time_in_state_ms;
  s_clock += 990U - (uint32_t)in_state;
  ASSERT_TRUE(owlink_poll(&s_mgr) <= 10U);
  advance(20U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_TRUE(joined(0, "NetA"));
  ASSERT_EQ(status().counters.failures, 0);

  /* During SCANNING: the status shows the latest network; the interface off is FAILED
   * DRIVER_ERROR with no leave(), and the next choice scans again. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetC", -50);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_SCANNING);
  ASSERT_TRUE(ssid_is(status().ssid, "NetA"));
  leaves = s_calls_leave;
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(60U);
  check_event(last_event(), OWLINK_EVENT_FAILED, OWLINK_REASON_DRIVER_ERROR, 0, 500U);
  ASSERT_EQ(s_calls_leave, leaves);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_scan_poll = OWLINK_SCAN_DONE;
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_TRUE(joined(0, "NetC"));

  /* stop() and a change of networks during SCANNING: leave(), and no FAILED. */
  reset_scan(&cfg, s_three, 3U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_STOPPED);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  advance(110U);
  ASSERT_EQ(state(), OWLINK_STATE_SCANNING);
  ASSERT_EQ(owlink_set_networks(&s_mgr, s_three, 3U), OWLINK_OK);
  advance(60U);
  ASSERT_TRUE(first_event(OWLINK_EVENT_NETWORK_CHANGED) != NULL);
  ASSERT_EQ(s_calls_leave, 2);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 0);
  ASSERT_LOCKING();
}

static void test_S39_scan_config_and_view(void)
{
  owlink_config_t cfg;
  owlink_port_t port;
  owlink_t m;
  owlink_scan_entry_t entry;

  /* A policy out of range, or a policy that scans without a scan timeout: OWLINK_ERR_CONFIG.
   * ORDER (prefer_last too) needs no scan timeout. */
  port = scan_port();
  cfg = policy(OWLINK_SELECT_ORDER, false);
  cfg.select = (uint8_t)OWLINK_SELECT_COUNT;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  cfg.scan_timeout_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = policy(OWLINK_SELECT_SEEN, false);
  cfg.scan_timeout_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = policy(OWLINK_SELECT_ORDER, true);
  cfg.scan_timeout_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);

  /* The scan functions all or none: OWLINK_ERR_PORT. */
  port = scan_port();
  port.scan_start = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);
  port = scan_port();
  port.scan_poll = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);
  port = scan_port();
  port.scan_entry = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);

  /* The application's view: the port's results; OWLINK_ERR_NO_ENTRY past the last (zeroed);
   * OWLINK_ERR_UNSUPPORTED without a scanning port; OWLINK_ERR_NULL and OWLINK_ERR_NOT_INIT. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  ASSERT_EQ(owlink_get_scan_entry(&s_mgr, 0U, &entry), OWLINK_OK);
  ASSERT_TRUE(ssid_is(entry.ssid, "NetB"));
  ASSERT_EQ(entry.rssi_dbm, -70);
  ASSERT_EQ(entry.channel, 6);
  memset(&entry, 0xA5, sizeof(entry));
  ASSERT_EQ(owlink_get_scan_entry(&s_mgr, 1U, &entry), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(entry.rssi_dbm, 0);
  ASSERT_TRUE(ssid_is(entry.ssid, ""));
  ASSERT_EQ(owlink_get_scan_entry(&s_mgr, 0U, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_get_scan_entry(NULL, 0U, &entry), OWLINK_ERR_NULL);
  memset(&m, 0, sizeof(m));
  ASSERT_EQ(owlink_get_scan_entry(&m, 0U, &entry), OWLINK_ERR_NOT_INIT);
  reset(NULL);
  ASSERT_EQ(owlink_get_scan_entry(&s_mgr, 0U, &entry), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S40_scan_commits_retried(void)
{
  owlink_config_t cfg = policy(OWLINK_SELECT_STRONGEST, false);

  /* SCANNING's commit fails (the take after scan_start()): retried alone, one scan_start(). */
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -70);
  scan_add("NetC", -50);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(10U);
  s_lock_fail_after_port = true;
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_SCANNING);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_SCANNING), 1);
  ASSERT_TRUE(status().counters.lock_failures >= 1U);

  /* JOINING's commit fails after the choice: the retry keeps the chosen network. */
  s_lock_fail_after_port = true;
  s_scan_poll = OWLINK_SCAN_DONE;
  advance(200U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_EQ(s_calls_join, 1);
  check_join(0, "NetC", NULL);
  ASSERT_TRUE(ssid_is(status().ssid, "NetC"));
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetC"));
  ASSERT_EQ(count_events(OWLINK_EVENT_JOINING), 1);

  /* FAILED's commit from SCANNING (the interface off) fails: retried alone. */
  reset_scan(&cfg, s_three, 3U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_SCANNING);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  fail_take_at(2);
  advance(60U);
  advance(100U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_DRIVER_ERROR], 1);
  ASSERT_TRUE(status().counters.lock_failures >= 1U);
  ASSERT_LOCKING();
}

/* A scan result for the buffer tests: BSSID ending in @p id, at @p rssi dBm. */
static owlink_scan_entry_t scan_result(uint8_t id, int16_t rssi)
{
  owlink_scan_entry_t entry;

  memset(&entry, 0, sizeof(entry));
  entry.bssid[5] = id;
  entry.rssi_dbm = rssi;
  return entry;
}

static void test_M10_scan_buffer(void)
{
  static const char text33[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456"; /* 33 bytes, then NUL */
  const uint8_t *raw33 = (const uint8_t *)text33;
  owlink_scan_entry_t buf[3];
  owlink_scan_entry_t entry;
  uint16_t count = 0U;

  /* One entry per BSSID: a weaker repeat is dropped, a stronger one replaces it. */
  entry = scan_result(1U, -60);
  owlink_scan_keep(buf, 3U, &count, &entry);
  entry = scan_result(1U, -70);
  owlink_scan_keep(buf, 3U, &count, &entry);
  ASSERT_EQ(count, 1);
  ASSERT_EQ(buf[0].rssi_dbm, -60);
  entry = scan_result(1U, -50);
  owlink_scan_keep(buf, 3U, &count, &entry);
  ASSERT_EQ(count, 1);
  ASSERT_EQ(buf[0].rssi_dbm, -50);

  /* Full: a stronger result replaces the weakest; a weaker one is dropped. */
  entry = scan_result(2U, -80);
  owlink_scan_keep(buf, 3U, &count, &entry);
  entry = scan_result(3U, -65);
  owlink_scan_keep(buf, 3U, &count, &entry);
  ASSERT_EQ(count, 3);
  entry = scan_result(4U, -90);
  owlink_scan_keep(buf, 3U, &count, &entry);
  ASSERT_EQ(buf[1].bssid[5], 2);
  entry = scan_result(5U, -55);
  owlink_scan_keep(buf, 3U, &count, &entry);
  ASSERT_EQ(count, 3);
  ASSERT_EQ(buf[1].bssid[5], 5);
  ASSERT_EQ(buf[1].rssi_dbm, -55);
  ASSERT_EQ(buf[0].bssid[5], 1);
  ASSERT_EQ(buf[2].bssid[5], 3);

  /* The SSID: copied with its length, at most 32 bytes, always terminated. */
  owlink_scan_set_ssid(&entry, (const uint8_t *)"NetA-and-more", 4U);
  ASSERT_TRUE(ssid_is(entry.ssid, "NetA"));
  owlink_scan_set_ssid(&entry, raw33, 33U);
  ASSERT_EQ(strlen(entry.ssid), 32);
  ASSERT_EQ(entry.ssid[31], '5');
  owlink_scan_set_ssid(&entry, raw33, 0U);
  ASSERT_TRUE(ssid_is(entry.ssid, ""));
}

static void test_M11_cyw43_scan_stale(void)
{
  /* No scan active: it may start. One still active (an abandoned scan): not before stale_ms
   * after it started, then yes, also across the 2^32 wrap. */
  ASSERT_TRUE(owlink_cyw43_scan_may_start(false, 0U, 0U, 10000U));
  ASSERT_FALSE(owlink_cyw43_scan_may_start(true, 1000U, 10999U, 10000U));
  ASSERT_TRUE(owlink_cyw43_scan_may_start(true, 1000U, 11000U, 10000U));
  ASSERT_FALSE(owlink_cyw43_scan_may_start(true, UINT32_MAX - 100U, 9898U, 10000U));
  ASSERT_TRUE(owlink_cyw43_scan_may_start(true, UINT32_MAX - 100U, 9899U, 10000U));
}

static void test_M16_cyw43_scan_channel(void)
{
  uint8_t rec[128];

  /* The control channel taken when equal or 2 away (a 40 MHz access point's centre), else the
   * chanspec channel; 0 and 15 out of range on either side. */
  ASSERT_EQ(owlink_cyw43_scan_channel(6U, 6U), 6U);
  ASSERT_EQ(owlink_cyw43_scan_channel(6U, 4U), 4U);
  ASSERT_EQ(owlink_cyw43_scan_channel(6U, 8U), 8U);
  ASSERT_EQ(owlink_cyw43_scan_channel(6U, 5U), 6U);
  ASSERT_EQ(owlink_cyw43_scan_channel(6U, 0U), 6U);
  ASSERT_EQ(owlink_cyw43_scan_channel(13U, 15U), 13U);
  ASSERT_EQ(owlink_cyw43_scan_channel(0U, 2U), 0U);
  ASSERT_EQ(owlink_cyw43_scan_channel(15U, 13U), 15U);
  ASSERT_EQ(owlink_cyw43_scan_channel(3U, 1U), 1U);
  /* The record: ctl_ch at byte 100 when the BSS record's version (at 12) is 109 and its length
   * (at 16) at least 89; otherwise 0. */
  (void)memset(rec, 0, sizeof(rec));
  rec[12] = 109U;
  rec[16] = 89U;
  rec[100] = 4U;
  ASSERT_EQ(owlink_cyw43_record_ctl_ch(rec), 4U);
  rec[16] = 88U;
  ASSERT_EQ(owlink_cyw43_record_ctl_ch(rec), 0U);
  rec[16] = 0U;
  rec[17] = 1U; /* 256, little-endian */
  ASSERT_EQ(owlink_cyw43_record_ctl_ch(rec), 4U);
  rec[12] = 108U;
  ASSERT_EQ(owlink_cyw43_record_ctl_ch(rec), 0U);
  rec[12] = 109U;
  rec[15] = 1U; /* version 0x0100006D */
  ASSERT_EQ(owlink_cyw43_record_ctl_ch(rec), 0U);
  ASSERT_EQ(owlink_cyw43_record_ctl_ch(NULL), 0U);
}

/*=======================================================================================
 * Health probes
 *=======================================================================================*/

/* Run until @p n probes have been started (bounded). */
static void run_until_probe(int n)
{
  int guard = 0;

  while ((s_calls_probe_start < n) && (guard < 100000))
  {
    advance(10U);
    guard++;
  }
}

/* Run to @p at on the fake clock (the last poll there). */
static void advance_to(uint32_t at)
{
  ASSERT_TRUE(at > s_clock);
  advance(at - s_clock);
}

/* An event that must be there: @p e, or (a failed assertion) a blank one. */
static const event_t *must(const event_t *e)
{
  static event_t blank; /* zero-filled */

  ASSERT_TRUE(e != NULL);
  return (e != NULL) ? e : &blank;
}

/* The first event @p id, which must be there. */
static const event_t *must_first(owlink_event_id_t id)
{
  return must(first_event(id));
}

/* The latest event @p id, which must be there. */
static const event_t *latest_event(owlink_event_id_t id)
{
  const event_t *found = NULL;
  int i;

  for (i = 0; i < s_event_count; i++)
  {
    if (s_events[i].id == id)
    {
      found = &s_events[i];
    }
  }
  return must(found);
}

/* Run until the probes have made one more NO_TRAFFIC rejoin, then until CONNECTED again. */
static void health_cycle(void)
{
  uint32_t target = status().counters.failures_by_reason[OWLINK_REASON_NO_TRAFFIC] + 1U;
  int guard = 0;

  while ((status().counters.failures_by_reason[OWLINK_REASON_NO_TRAFFIC] < target) &&
         (guard < 10000))
  {
    advance(50U);
    guard++;
  }
  guard = 0;
  while ((state() != OWLINK_STATE_CONNECTED) && (guard < 10000))
  {
    advance(50U);
    guard++;
  }
}

static void test_S41_health_probes(void)
{
  owlink_config_t cfg = health_cfg();
  uint32_t t0;

  /* Off by default: no probe, and the status says so. */
  reset_probe(NULL);
  connect_now();
  advance(5000U);
  ASSERT_EQ(s_calls_probe_start, 0);
  ASSERT_EQ(s_calls_probe_read, 0);
  ASSERT_FALSE(status().health_on);

  /* Every probe answered: the first a period after CONNECTED, to the gateway (0.0.0.0) with
   * the timeout; the next a period after the previous one ended; no rejoin. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_OK;
  connect_now();
  ASSERT_TRUE(status().health_on);
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  run_until_probe(1);
  ASSERT_EQ(s_probe_at - t0, 1000U);
  ASSERT_EQ(s_probe_target[0], 0);
  ASSERT_EQ(s_probe_target[1], 0);
  ASSERT_EQ(s_probe_target[2], 0);
  ASSERT_EQ(s_probe_target[3], 0);
  ASSERT_EQ(s_probe_timeout, 300U);
  run_until_probe(2);
  ASSERT_EQ(s_probe_at - t0, 2050U); /* read at 1050, the next a period later */
  advance(10000U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 0);
  ASSERT_EQ(s_calls_leave, 0);
  ASSERT_TRUE(s_calls_probe_start >= 10);
  ASSERT_EQ(status().counters.probes, (uint32_t)s_calls_probe_start);
  ASSERT_EQ(status().counters.probe_failures, 0U);
  ASSERT_EQ(status().counters.probes_skipped, 0U);

  /* A set target goes to the port as it is. */
  cfg.health_target[0] = 10U;
  cfg.health_target[3] = 7U;
  reset_probe(&cfg);
  connect_now();
  run_until_probe(1);
  ASSERT_EQ(s_probe_target[0], 10);
  ASSERT_EQ(s_probe_target[3], 7);
  cfg = health_cfg();

  /* A probe that can't be sent: skipped, tried again a period later, never read. */
  reset_probe(&cfg);
  s_probe_start_ok = false;
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  advance_to(t0 + 3020U);
  ASSERT_EQ(s_calls_probe_start, 3);
  ASSERT_EQ(s_calls_probe_read, 0);
  ASSERT_EQ(status().counters.probes_skipped, 3U);
  ASSERT_EQ(status().counters.probes, 0U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);

  /* No answer: the port is read first (RUNNING), then the timeout counts as a failure; the
   * second in a row rejoins with NO_TRAFFIC, the counters current at the FAILED event. */
  reset_probe(&cfg);
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  advance_to(t0 + 1250U);
  ASSERT_EQ(s_calls_probe_start, 1);
  ASSERT_EQ(status().counters.probe_failures, 0U);
  advance_to(t0 + 1350U);
  ASSERT_EQ(status().counters.probe_failures, 1U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  advance_to(t0 + 2650U); /* the second at 2300, its timeout at 2600 */
  ASSERT_EQ(s_calls_probe_start, 2);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(must_first(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_NO_TRAFFIC);
  ASSERT_EQ(must_first(OWLINK_EVENT_FAILED)->at, t0 + 2600U);
  ASSERT_EQ(s_probe_failures_at_failed, 2U);
  ASSERT_EQ(status().counters.probes, 2U);
  ASSERT_EQ(s_mgr.restartable_failures, 1);
  ASSERT_TRUE(s_mgr.traffic_unproven);

  /* A probe_start() that takes 100 ms: the timeout counts from its return. */
  reset_probe(&cfg);
  s_probe_start_ms = 100U;
  connect_now();
  run_until_probe(1);
  t0 = s_probe_at + 100U; /* the return */
  advance_to(t0 + 250U);
  ASSERT_EQ(s_mgr.probe_failures_unsaved + status().counters.probe_failures, 0U);
  advance_to(t0 + 350U);
  ASSERT_EQ(status().counters.probe_failures, 1U);
  ASSERT_EQ(s_calls_probe_start, 1);

  /* An answer read after the timeout (the poll came late): it counts as an answer. */
  reset_probe(&cfg);
  connect_now();
  run_until_probe(1);
  s_clock += 1000U;
  s_probe_read = OWLINK_PROBE_OK;
  (void)owlink_poll(&s_mgr);
  ASSERT_FALSE(s_mgr.probing);
  ASSERT_EQ(s_mgr.probe_failures_unsaved, 0U);
  ASSERT_EQ(status().counters.probe_failures, 0U);

  /* A send error (start true, then FAILED): a failure; two in a row rejoin, and after the
   * rejoin the count starts over. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_FAILED;
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  advance_to(t0 + 2100U); /* failed at 1050 and 2100 */
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  ASSERT_EQ(must_first(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_NO_TRAFFIC);
  ASSERT_EQ(s_probe_failures_at_failed, 2U);
  ASSERT_EQ(s_calls_leave, 1);
  while ((state() != OWLINK_STATE_CONNECTED) && (s_clock < (t0 + 10000U)))
  {
    advance(10U);
  }
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_mgr.probe_fail_count, 0);
  ASSERT_FALSE(s_mgr.probing);
  ASSERT_LOCKING();
}

static void test_S42_health_rejoins(void)
{
  owlink_config_t cfg = health_cfg();
  uint32_t t0;
  int i;

  /* Five NO_TRAFFIC rejoins by the probes: a radio restart. Each reconnect starts the failed
   * probes from 0, but not the escalation (a hung driver "connects"). */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_FAILED;
  connect_now();
  for (i = 0; i < 4; i++)
  {
    health_cycle();
  }
  ASSERT_EQ(s_calls_restart, 0);
  ASSERT_EQ(s_mgr.restartable_failures, 4);
  ASSERT_EQ(status().counters.probe_failures, 8U);
  health_cycle();
  ASSERT_EQ(s_calls_restart, 1);

  /* An answered probe after the 2nd reconnect proves it: 5 more are needed. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_FAILED;
  connect_now();
  health_cycle();
  health_cycle();
  ASSERT_TRUE(s_mgr.traffic_unproven);
  s_probe_read = OWLINK_PROBE_OK;
  run_until_probe(s_calls_probe_start + 1);
  advance(60U);
  ASSERT_EQ(s_mgr.restartable_failures, 0);
  ASSERT_FALSE(s_mgr.traffic_unproven);
  s_probe_read = OWLINK_PROBE_FAILED;
  for (i = 0; i < 4; i++)
  {
    health_cycle();
  }
  ASSERT_EQ(s_calls_restart, 0);
  health_cycle();
  ASSERT_EQ(s_calls_restart, 1);

  /* RECOVERING abandons the probe and resets the count; back in CONNECTED, the first probe a
   * period later, and one failure doesn't rejoin. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_FAILED;
  connect_now();
  run_until_probe(1);
  advance(60U);
  ASSERT_EQ(s_mgr.probe_fail_count, 1);
  s_probe_read = OWLINK_PROBE_RUNNING;
  run_until_probe(2);
  ASSERT_TRUE(s_mgr.probing);
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_FALSE(s_mgr.probing);
  ASSERT_EQ(s_mgr.probe_fail_count, 0);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  t0 = latest_event(OWLINK_EVENT_CONNECTED)->at;
  s_probe_read = OWLINK_PROBE_FAILED;
  run_until_probe(3);
  ASSERT_EQ(s_probe_at - t0, 1000U);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_mgr.probe_fail_count, 1);
  ASSERT_EQ(status().counters.probes, 3U);
  ASSERT_EQ(status().counters.probe_failures, 2U);

  /* The application's OK and a failed probe in one poll: the OK first, so the failure counts
   * 1 and there's no rejoin. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_FAILED;
  connect_now();
  run_until_probe(1);
  advance(60U);
  ASSERT_EQ(s_mgr.probe_fail_count, 1);
  s_probe_read = OWLINK_PROBE_RUNNING;
  run_until_probe(2);
  s_probe_read = OWLINK_PROBE_FAILED;
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(s_mgr.probe_fail_count, 1);
  ASSERT_EQ(status().counters.probe_failures, 2U);

  /* The application's NO_TRAFFIC and an answered probe in one poll: the report rejoins. */
  s_probe_read = OWLINK_PROBE_RUNNING;
  run_until_probe(3);
  s_probe_read = OWLINK_PROBE_OK;
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_NO_TRAFFIC);
  ASSERT_EQ(s_mgr.probe_fail_count, 0);

  /* The link reads DOWN in the poll that reaches the limit: the driver's row wins
   * (LINK_LOST), and the failure is still counted. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_FAILED;
  connect_now();
  run_until_probe(1);
  advance(60U);
  s_probe_read = OWLINK_PROBE_RUNNING;
  run_until_probe(2);
  s_probe_read = OWLINK_PROBE_FAILED;
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(must_first(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_LINK_LOST);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_NO_TRAFFIC], 0U);
  ASSERT_EQ(s_probe_failures_at_failed, 2U);
  ASSERT_FALSE(s_mgr.traffic_unproven);
  ASSERT_LOCKING();
}

/* start(), then polls as they fall due until CONNECTED (any poll period); the wait the
 * poll that connected returned. */
static uint32_t connect_by_polls(void)
{
  uint32_t wait = 0U;
  int guard = 0;

  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  while ((state() != OWLINK_STATE_JOINING) && (guard < 1000))
  {
    wait = owlink_poll(&s_mgr);
    s_clock += (wait == 0U) ? 1U : wait;
    guard++;
  }
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  while ((state() != OWLINK_STATE_CONNECTED) && (guard < 2000))
  {
    s_clock += (wait == 0U) ? 1U : wait;
    wait = owlink_poll(&s_mgr);
    guard++;
  }
  return wait;
}

static void test_S43_health_config_and_wait(void)
{
  owlink_config_t cfg;
  owlink_port_t port;
  owlink_t m;
  uint32_t wait;

  /* Checked only with health on: a timeout of 0 or not below the period, or no failures, is
   * OWLINK_ERR_CONFIG. Zero-filled health fields are valid (off), with or without a probe. */
  port = probe_port();
  cfg = health_cfg();
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.health_timeout_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = health_cfg();
  cfg.health_timeout_ms = cfg.health_period_ms;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.health_timeout_ms = cfg.health_period_ms - 1U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg = health_cfg();
  cfg.health_failures = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.health_timeout_ms = 0U;
  cfg.health_failures = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  port = fake_port();
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);

  /* Health on with a port that has no probe: OWLINK_ERR_UNSUPPORTED, from both inits. */
  cfg = health_cfg();
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init_networks(&m, &port, &cfg, s_three, 3U), OWLINK_ERR_UNSUPPORTED);

  /* The probe functions both or none: OWLINK_ERR_PORT, health on or off. */
  port = probe_port();
  port.probe_start = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);
  port = probe_port();
  port.probe_read = NULL;
  ASSERT_EQ(owlink_init(&m, &port, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);

  /* The next wait includes the next probe and the probe's deadline: a poll period of 1000 ms,
   * a probe every 1500, a timeout of 300. */
  cfg = health_cfg();
  cfg.poll_period_ms = 1000U;
  cfg.health_period_ms = 1500U;
  reset_probe(&cfg);
  wait = connect_by_polls();
  ASSERT_EQ(wait, 1000U); /* the poll period comes first */
  s_clock += wait;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(wait, 500U); /* then the probe */
  s_clock += wait;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_probe_start, 1);
  ASSERT_EQ(wait, 300U); /* then its deadline */
  s_clock += wait;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(s_mgr.probe_failures_unsaved, 1U);
  ASSERT_EQ(wait, 1000U);
  s_clock += wait;
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(wait, 500U);
  ASSERT_EQ(status().counters.probe_failures, 1U);

  /* The counters' deltas wait for the poller's next good take: a failed take keeps them. */
  cfg = health_cfg();
  reset_probe(&cfg);
  s_probe_start_ok = false;
  connect_now();
  advance_to(must_first(OWLINK_EVENT_CONNECTED)->at + 1000U);
  ASSERT_EQ(s_mgr.probes_skipped_unsaved, 1U);
  ASSERT_EQ(s_mgr.counters.probes_skipped, 0U);
  s_lock_fail_all = true;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_mgr.probes_skipped_unsaved, 1U);
  ASSERT_EQ(s_mgr.counters.probes_skipped, 0U);
  s_lock_fail_all = false;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_mgr.probes_skipped_unsaved, 0U);
  ASSERT_EQ(status().counters.probes_skipped, 1U);
  ASSERT_LOCKING();
}

static void test_M12_icmp_echo(void)
{
  /* The same vectors as test_owlink.py: id 0x1234, sequence 1; then 0xFFFF, 0xFFFF. */
  static const uint8_t want1[OWLINK_ICMP_ECHO_SIZE] = {
      0x08U, 0x00U, 0x75U, 0x2EU, 0x12U, 0x34U, 0x00U, 0x01U,
      0x4FU, 0x57U, 0x4CU, 0x70U, 0x72U, 0x6FU, 0x62U, 0x65U};
  static const uint8_t want2[OWLINK_ICMP_ECHO_SIZE] = {
      0x08U, 0x00U, 0x87U, 0x63U, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
      0x4FU, 0x57U, 0x4CU, 0x70U, 0x72U, 0x6FU, 0x62U, 0x65U};
  uint8_t echo[OWLINK_ICMP_ECHO_SIZE];
  uint8_t packet[OWLINK_ICMP_COPY_MAX];
  size_t len;

  owlink_icmp_echo_build(echo, 0x1234U, 1U);
  ASSERT_TRUE(memcmp(echo, want1, sizeof(echo)) == 0);
  owlink_icmp_echo_build(echo, 0xFFFFU, 0xFFFFU);
  ASSERT_TRUE(memcmp(echo, want2, sizeof(echo)) == 0);

  /* The reply: an IPv4 header (IHL 5), protocol 1, then the echo as type 0. */
  memset(packet, 0, sizeof(packet));
  packet[0] = 0x45U;
  packet[9] = 1U;
  owlink_icmp_echo_build(&packet[20], 0x1234U, 7U);
  packet[20] = 0U;
  len = 20U + OWLINK_ICMP_ECHO_SIZE;
  ASSERT_TRUE(owlink_icmp_echo_match(packet, len, 0x1234U, 7U));
  ASSERT_TRUE(owlink_icmp_echo_match(packet, 28U, 0x1234U, 7U)); /* the payload cut off */
  ASSERT_FALSE(owlink_icmp_echo_match(packet, 27U, 0x1234U, 7U));
  ASSERT_FALSE(owlink_icmp_echo_match(packet, len, 0x1234U, 6U)); /* a late reply */
  ASSERT_FALSE(owlink_icmp_echo_match(packet, len, 0x1235U, 7U)); /* someone else's */
  packet[20] = 8U; /* a request (someone pinging the board) */
  ASSERT_FALSE(owlink_icmp_echo_match(packet, len, 0x1234U, 7U));
  packet[20] = 0U;
  packet[9] = 17U; /* UDP */
  ASSERT_FALSE(owlink_icmp_echo_match(packet, len, 0x1234U, 7U));
  packet[9] = 1U;
  packet[0] = 0x65U; /* not IPv4 */
  ASSERT_FALSE(owlink_icmp_echo_match(packet, len, 0x1234U, 7U));
  packet[0] = 0x44U; /* IHL below 5 */
  ASSERT_FALSE(owlink_icmp_echo_match(packet, len, 0x1234U, 7U));
  ASSERT_FALSE(owlink_icmp_echo_match(packet, 19U, 0x1234U, 7U));

  /* A header with options (IHL 6): the echo starts at byte 24. */
  memset(packet, 0, sizeof(packet));
  packet[0] = 0x46U;
  packet[9] = 1U;
  owlink_icmp_echo_build(&packet[24], 0xBEEFU, 0x0102U);
  packet[24] = 0U;
  ASSERT_TRUE(owlink_icmp_echo_match(packet, 24U + OWLINK_ICMP_ECHO_SIZE, 0xBEEFU, 0x0102U));
  ASSERT_FALSE(owlink_icmp_echo_match(packet, 31U, 0xBEEFU, 0x0102U));
}

static void test_M13_uno_r4_probe(void)
{
  /* +PING came with bridge firmware 0.5.0; anything not a version is unknown. */
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.4.1"), OWLINK_UNOR4_FW_NO_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.4.99"), OWLINK_UNOR4_FW_NO_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.5.0"), OWLINK_UNOR4_FW_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.10.2"), OWLINK_UNOR4_FW_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping("1.0.0"), OWLINK_UNOR4_FW_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.5"), OWLINK_UNOR4_FW_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.5.0\r\n"), OWLINK_UNOR4_FW_PING);
  ASSERT_EQ(owlink_unor4_fw_has_ping(""), OWLINK_UNOR4_FW_UNKNOWN);
  ASSERT_EQ(owlink_unor4_fw_has_ping("garbage"), OWLINK_UNOR4_FW_UNKNOWN);
  ASSERT_EQ(owlink_unor4_fw_has_ping("1."), OWLINK_UNOR4_FW_UNKNOWN);
  ASSERT_EQ(owlink_unor4_fw_has_ping("0.5.x"), OWLINK_UNOR4_FW_UNKNOWN);
  ASSERT_EQ(owlink_unor4_fw_has_ping("123456.0.0"), OWLINK_UNOR4_FW_UNKNOWN);
  ASSERT_EQ(owlink_unor4_fw_has_ping(NULL), OWLINK_UNOR4_FW_UNKNOWN);

  /* A reply is 0 or more (the round trip); WL_PING_* (-1 to -4) are not. */
  ASSERT_TRUE(owlink_unor4_ping_ok(0));
  ASSERT_TRUE(owlink_unor4_ping_ok(25));
  ASSERT_FALSE(owlink_unor4_ping_ok(-1));
  ASSERT_FALSE(owlink_unor4_ping_ok(-2));
  ASSERT_FALSE(owlink_unor4_ping_ok(-3));
  ASSERT_FALSE(owlink_unor4_ping_ok(-4));
}

static void test_C06_status_health(void)
{
  owlink_config_t cfg = health_cfg();

  /* The Health line only with health on: probes sent, failed and skipped. */
  reset_probe(&cfg);
  s_probe_read = OWLINK_PROBE_OK;
  connect_now();
  advance_to(must_first(OWLINK_EVENT_CONNECTED)->at + 1100U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Health      : 1 probes, 0 failed, 0 skipped\n");
  reset_probe(NULL);
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_NOT_OUT("Health");
  ASSERT_LOCKING();
}

/*=======================================================================================
 * BSSID joins
 *=======================================================================================*/

/* The access point {02:00:00:00:00:id}, as a pin. */
static owlink_bssid_t ap(uint8_t id)
{
  owlink_bssid_t pin;

  memset(&pin, 0, sizeof(pin));
  pin.addr[0] = 0x02U;
  pin.addr[5] = id;
  return pin;
}

/* A scan result with its own BSSID, security and channel. */
static void scan_add_raw(const char *ssid, int16_t rssi, const uint8_t bssid[6], bool open,
                         uint8_t channel)
{
  if (s_scan_count < MAX_SCAN)
  {
    memset(&s_scan[s_scan_count], 0, sizeof(s_scan[0]));
    (void)snprintf(s_scan[s_scan_count].ssid, sizeof(s_scan[0].ssid), "%s", ssid);
    memcpy(s_scan[s_scan_count].bssid, bssid, 6U);
    s_scan[s_scan_count].rssi_dbm = rssi;
    s_scan[s_scan_count].channel = channel;
    s_scan[s_scan_count].open = open;
    s_scan_count++;
  }
}

/* The access point ap(@p id) of @p ssid in the scan. */
static void scan_add_ap(const char *ssid, int16_t rssi, uint8_t id, bool open, uint8_t channel)
{
  owlink_bssid_t pin = ap(id);

  scan_add_raw(ssid, rssi, pin.addr, open, channel);
}

/* Join @p k went to @p ssid through join_bssid(), to ap(@p id) with @p channel. */
static void check_join_ap(int k, const char *ssid, uint8_t id, uint8_t channel)
{
  owlink_bssid_t pin = ap(id);

  ASSERT_TRUE(joined(k, ssid));
  if ((k >= 0) && (k < s_calls_join) && (k < MAX_JOINS))
  {
    ASSERT_TRUE(s_join_pinned[k]);
    ASSERT_TRUE(memcmp(s_join_bssid[k], pin.addr, 6U) == 0);
    ASSERT_EQ(s_join_channel[k], channel);
  }
}

/* Join @p k went to @p ssid through join(), by its SSID. */
static void check_join_ssid(int k, const char *ssid)
{
  ASSERT_TRUE(joined(k, ssid));
  if ((k >= 0) && (k < s_calls_join) && (k < MAX_JOINS))
  {
    ASSERT_FALSE(s_join_pinned[k]);
  }
}

static owlink_port_t pin_port(void)
{
  owlink_port_t port = fake_port();

  port.join_bssid = fp_join_bssid;
  return port;
}

static owlink_port_t pin_scan_port(void)
{
  owlink_port_t port = scan_port();

  port.join_bssid = fp_join_bssid;
  return port;
}

/* A fresh manager on @p port with a list and its pins (the fake state as reset() leaves it). */
static void reset_pins(const owlink_config_t *cfg, owlink_port_t port,
                       const owlink_network_t *networks, const owlink_bssid_t *pins, uint8_t count)
{
  reset(NULL);
  ASSERT_EQ(owlink_init_networks_bssid(&s_mgr, &port, cfg, networks, pins, count), OWLINK_OK);
  after_init();
}

/* STRONGEST with scan_bssid. */
static owlink_config_t scan_bssid_cfg(owlink_select_t select, bool prefer_last)
{
  owlink_config_t cfg = policy(select, prefer_last);

  cfg.scan_bssid = true;
  return cfg;
}

static void test_S44_bssid_pin(void)
{
  owlink_bssid_t pins[3];
  owlink_bssid_t group[3];
  owlink_port_t port;
  owlink_t m;
  const event_t *ev;
  static const owlink_network_t bad_ssid[1] = {{"", "pass-a"}};
  static const owlink_network_t bad_password[1] = {{"NetA", S33_LONG_PASSWORD}};

  pins[0] = ap(0xA1U);
  memset(&pins[1], 0, sizeof(pins[1])); /* all zero: no pin */
  pins[2] = ap(0xC3U);

  /* List order: a pinned network joins through join_bssid() with channel 0, its JOINING event
   * names the access point and the FAILED after it none; the unpinned one through join(). */
  reset_pins(NULL, pin_port(), s_three, pins, 3U);
  join_now();
  check_join_ap(0, "NetA", 0xA1U, 0U);
  check_join(0, "NetA", "pass-a");
  ev = latest_event(OWLINK_EVENT_JOINING);
  ASSERT_TRUE(ev->has_bssid);
  ASSERT_TRUE(memcmp(ev->bssid, pins[0].addr, 6U) == 0);
  fail_and_rejoin();
  ASSERT_FALSE(must_first(OWLINK_EVENT_FAILED)->has_bssid);
  check_join_ssid(1, "NetB");
  ASSERT_FALSE(latest_event(OWLINK_EVENT_JOINING)->has_bssid);
  fail_and_rejoin();
  check_join_ap(2, "NetC", 0xC3U, 0U);
  check_join(2, "NetC", NULL);

  /* After a connection, a drop: the plain retry goes through join_bssid() again; the
   * DISCONNECTED and FAILED events carry no BSSID. */
  reset_pins(NULL, pin_port(), s_three, pins, 3U);
  connect_now();
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_FALSE(latest_event(OWLINK_EVENT_DISCONNECTED)->has_bssid);
  ASSERT_FALSE(latest_event(OWLINK_EVENT_FAILED)->has_bssid);
  run_until_join();
  check_join_ap(1, "NetA", 0xA1U, 0U);

  /* owlink_init_networks() (no pins) on the same port: join(). */
  reset_networks(NULL, s_three, 3U);
  port = pin_port();
  ASSERT_EQ(owlink_init_networks(&s_mgr, &port, NULL, s_three, 3U), OWLINK_OK);
  after_init();
  join_now();
  check_join_ssid(0, "NetA");

  /* A pending change swaps its pins with its list: pins on, then off again. */
  reset_pins(NULL, pin_port(), s_three, NULL, 3U);
  connect_now();
  ASSERT_EQ(owlink_set_networks_bssid(&s_mgr, s_three, pins, 3U), OWLINK_OK);
  run_until_join();
  check_join_ap(1, "NetA", 0xA1U, 0U);
  ASSERT_EQ(owlink_set_networks(&s_mgr, s_three, 3U), OWLINK_OK);
  run_until_join();
  check_join_ssid(2, "NetA");

  /* The checks: a group address (broadcast, multicast) → OWLINK_ERR_BSSID; a pin on a port
   * without join_bssid → OWLINK_ERR_UNSUPPORTED (an all-zero one is no pin: accepted); both
   * after the SSID and the password's length. */
  memset(group, 0, sizeof(group));
  group[1].addr[0] = 0x01U;
  group[1].addr[5] = 0x01U;
  port = pin_port();
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, s_three, group, 3U), OWLINK_ERR_BSSID);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, bad_ssid, group, 1U), OWLINK_ERR_SSID);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, bad_password, &pins[0], 1U),
            OWLINK_ERR_PASSWORD);
  port = fake_port();
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, s_three, pins, 3U),
            OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, s_three, group, 3U), OWLINK_ERR_BSSID);
  memset(group, 0, sizeof(group));
  ASSERT_EQ(owlink_init_networks_bssid(&m, &port, NULL, s_three, group, 3U), OWLINK_OK);
  reset(NULL);
  ASSERT_EQ(owlink_set_networks_bssid(&s_mgr, s_three, pins, 3U), OWLINK_ERR_UNSUPPORTED);
  ASSERT_FALSE(status().network_change_pending);
  ASSERT_LOCKING();
}

static void test_S45_scan_chosen_ap(void)
{
  static const owlink_network_t one[1] = {{"NetB", "pass-b"}};
  static const owlink_network_t empty_pw[2] = {{"NetD", ""}, {"NetE", "pass-e"}};
  static const uint8_t zero[6] = {0U, 0U, 0U, 0U, 0U, 0U};
  static const uint8_t group[6] = {0x03U, 0U, 0U, 0U, 0U, 0x07U};
  owlink_config_t cfg = scan_bssid_cfg(OWLINK_SELECT_STRONGEST, false);
  owlink_bssid_t pins[3];
  owlink_port_t port;
  owlink_t m;
  int scans;

  /* The chosen network's strongest access point, by BSSID and channel. */
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  scan_add_ap("NetB", -50, 2U, false, 11U);
  scan_add_ap("NetC", -60, 3U, true, 6U);
  join_now();
  check_join_ap(0, "NetB", 2U, 11U);
  ASSERT_TRUE(latest_event(OWLINK_EVENT_JOINING)->has_bssid);

  /* Only eligible entries count: an open access point of a secured network ranks nothing and
   * is never a target; the unseen network joins by SSID. */
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  scan_add_ap("NetC", -60, 3U, true, 6U);
  scan_add_ap("NetB", -50, 2U, true, 11U);
  join_now();
  check_join_ap(0, "NetC", 3U, 6U);
  fail_and_rejoin();
  check_join_ap(1, "NetB", 1U, 1U);
  fail_and_rejoin();
  check_join_ssid(2, "NetA");

  /* A "" password matches open and secured entries alike; a zero or group BSSID is never a
   * target. */
  reset_pins(&cfg, pin_scan_port(), empty_pw, NULL, 2U);
  scan_add_ap("NetD", -60, 5U, false, 4U);
  scan_add_ap("NetD", -40, 4U, true, 3U);
  join_now();
  check_join_ap(0, "NetD", 4U, 3U);
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  scan_add_raw("NetB", -40, zero, false, 2U);
  scan_add_raw("NetB", -45, group, false, 2U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  join_now();
  check_join_ap(0, "NetB", 1U, 1U);

  /* SEEN: the earliest network seen, its strongest eligible entry. */
  cfg = scan_bssid_cfg(OWLINK_SELECT_SEEN, false);
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  scan_add_ap("NetC", -40, 3U, true, 6U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  scan_add_ap("NetB", -50, 2U, false, 11U);
  join_now();
  check_join_ap(0, "NetB", 2U, 11U);

  /* Without scan_bssid: ranked by SSID as before, joined by SSID. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  scan_add_ap("NetB", -50, 2U, true, 11U);
  scan_add_ap("NetC", -60, 3U, true, 6U);
  join_now();
  check_join_ssid(0, "NetB");

  /* A pinned network, also without scan_bssid: seen only through its pinned entry (or a hidden
   * one with the pin), which ranks it and gives the channel. */
  memset(pins, 0, sizeof(pins));
  pins[1] = ap(1U);
  reset_pins(&cfg, pin_scan_port(), s_three, pins, 3U);
  scan_add_ap("NetB", -40, 2U, false, 11U);
  scan_add_ap("NetB", -80, 1U, false, 9U);
  scan_add_ap("NetC", -60, 3U, true, 6U);
  join_now();
  check_join_ssid(0, "NetC");
  fail_and_rejoin();
  check_join_ap(1, "NetB", 1U, 9U);
  reset_pins(&cfg, pin_scan_port(), s_three, pins, 3U);
  scan_add_ap("", -30, 1U, false, 9U);
  scan_add_ap("NetC", -60, 3U, true, 6U);
  join_now();
  check_join_ap(0, "NetB", 1U, 9U);

  /* One network with two access points: a scan before every join, the first included. */
  cfg = scan_bssid_cfg(OWLINK_SELECT_STRONGEST, false);
  reset_pins(&cfg, pin_scan_port(), one, NULL, 1U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  scan_add_ap("NetB", -50, 2U, false, 11U);
  join_now();
  ASSERT_EQ(s_calls_scan_start, 1);
  check_join_ap(0, "NetB", 2U, 11U);
  fail_and_rejoin();
  ASSERT_EQ(s_calls_scan_start, 2);
  check_join_ap(1, "NetB", 2U, 11U);

  /* prefer_last with scan_bssid still scans, and targets the last network's entry. */
  cfg = scan_bssid_cfg(OWLINK_SELECT_STRONGEST, true);
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  scan_add_ap("NetB", -70, 1U, false, 1U);
  scan_add_ap("NetC", -50, 3U, true, 6U);
  join_now();
  check_join_ap(0, "NetC", 3U, 6U);
  fail_and_rejoin();
  check_join_ap(1, "NetB", 1U, 1U);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  scans = s_calls_scan_start;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, scans + 1);
  check_join_ap(2, "NetB", 1U, 1U);

  /* scan_bssid on a port without join_bssid: OWLINK_ERR_UNSUPPORTED (also with ORDER). */
  port = scan_port();
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  cfg = policy(OWLINK_SELECT_ORDER, false);
  cfg.scan_bssid = true;
  port = fake_port();
  ASSERT_EQ(owlink_init_networks(&m, &port, &cfg, s_three, 3U), OWLINK_ERR_UNSUPPORTED);
  port = pin_port();
  ASSERT_EQ(owlink_init_networks(&m, &port, &cfg, s_three, 3U), OWLINK_OK);
  ASSERT_LOCKING();
}

/*=======================================================================================
 * Cooldown helpers (S33, S46 on)
 *=======================================================================================*/

static const owlink_network_t s_four[4] = {
    {"NetA", "pass-a"}, {"NetB", "pass-b"}, {"NetC", NULL}, {"NetD", "pass-d"}};
static const owlink_network_t s_ten[10] = {
    {"N0", "pass-0"}, {"N1", "pass-1"}, {"N2", "pass-2"}, {"N3", "pass-3"}, {"N4", "pass-4"},
    {"N5", "pass-5"}, {"N6", "pass-6"}, {"N7", "pass-7"}, {"N8", "pass-8"}, {"N9", "pass-9"}};

/* Cooldowns of @p ms after @p failures, with @p select; a fixed 1 s backoff, no restarts. */
static owlink_config_t cooldown_cfg(owlink_select_t select, uint32_t ms, uint8_t failures)
{
  owlink_config_t cfg;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.select = (uint8_t)select;
  cfg.cooldown_ms = ms;
  cfg.cooldown_failures = failures;
  cfg.backoff_max_ms = 1000U;
  cfg.jitter_pct = 0U;
  cfg.restart_after_failures = 0U;
  return cfg;
}

/* Joins to @p ssid read FAILED with @p reason from now on (OWLINK_REASON_NONE: no longer). */
static void fail_joins_to(const char *ssid, owlink_reason_t reason)
{
  int slot = -1;
  int i;

  for (i = 0; i < MAX_FAIL; i++)
  {
    if ((s_fail_ssid[i] != NULL) && (strcmp(s_fail_ssid[i], ssid) == 0))
    {
      s_fail_ssid[i] = NULL;
    }
  }
  for (i = 0; (i < MAX_FAIL) && (slot < 0) && (reason != OWLINK_REASON_NONE); i++)
  {
    if (s_fail_ssid[i] == NULL)
    {
      slot = i;
    }
  }
  if (slot >= 0)
  {
    s_fail_ssid[slot] = ssid;
    s_fail_why[slot] = reason;
  }
  ASSERT_TRUE((slot >= 0) || (reason == OWLINK_REASON_NONE));
}

/* start() with every join failing (AP_NOT_FOUND): the first join has started and failed. */
static void join_failing(void)
{
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  advance(100U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
}

/* Network @p index's failures and cooldown, read through the API. */
static owlink_network_state_t net_state(size_t index)
{
  owlink_network_state_t ns;

  ASSERT_EQ(owlink_get_network_state(&s_mgr, index, &ns), OWLINK_OK);
  return ns;
}

/*=======================================================================================
 * Cooldowns
 *=======================================================================================*/

/* Advance the fake clock by @p ms, then one owlink_poll(). */
static void poll_after(uint32_t ms)
{
  s_clock += ms;
  (void)owlink_poll(&s_mgr);
}

/* Poll 10 ms apart until the next join has started (its JOINING committed unless the take
 * failed), and no further. */
static void poll_until_join(void)
{
  int joins = s_calls_join;
  int guard = 0;

  while ((s_calls_join == joins) && (guard < 100000))
  {
    poll_after(10U);
    guard++;
  }
  ASSERT_TRUE(s_calls_join > joins);
}

/* Run until the manager is in @p st (bounded). */
static void run_until_state(owlink_state_t st)
{
  int guard = 0;

  while ((state() != st) && (guard < 10000))
  {
    advance(10U);
    guard++;
  }
  ASSERT_EQ(state(), st);
}

/* Joins @p from to @p from + @p n - 1 went to @p ssids, in order. */
static void check_joins(int from, const char *const *ssids, int n)
{
  int k;

  for (k = 0; k < n; k++)
  {
    ASSERT_TRUE(joined(from + k, ssids[k]));
  }
}

/* report_no_traffic() on the current connection, then the poll that rejoins: FAILED. */
static void no_traffic_now(void)
{
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_NO_TRAFFIC);
}

static void test_S46_cooldown(void)
{
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  static const char *const first5[5] = {"NetA", "NetB", "NetC", "NetA", "NetB"};
  static const char *const cba[9] = {"NetC", "NetB", "NetA", "NetC", "NetB",
                                     "NetA", "NetC", "NetB", "NetA"};
  static const char *const s29_order[6] = {"NetA", "NetB", "NetC", "NetA", "NetB", "NetC"};
  static const char *const strongest[5] = {"NetC", "NetB", "NetA", "NetD", "NetB"};
  static const char *const seen[5] = {"NetB", "NetC", "NetA", "NetD", "NetC"};
  owlink_config_t cfg;
  owlink_port_t port;
  owlink_network_state_t ns;
  uint32_t end;
  bool a_again;
  int i;
  int k;

  /* NetA not found, NetB and NetC unable to start (DRIVER_ERROR, which doesn't count): after
   * two failed joins NetA cools, and the rounds skip it until its cooldown ends. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 10000U, 2U);
  reset_networks(&cfg, s_three, 3U);
  fail_joins_to("NetA", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetC", OWLINK_REASON_DRIVER_ERROR);
  join_now();
  run_until_join();
  ns = net_state(0U);
  ASSERT_EQ(ns.failures, 1);
  ASSERT_FALSE(ns.cooling);
  ASSERT_EQ(ns.cooldown_left_ms, 0);
  run_until_join();
  run_until_join();
  run_until_join();
  check_joins(0, first5, 5);
  ns = net_state(0U);
  ASSERT_EQ(ns.failures, 0);
  ASSERT_TRUE(ns.cooling);
  ASSERT_TRUE((ns.cooldown_left_ms > 0U) && (ns.cooldown_left_ms <= 10000U));
  end = s_clock + ns.cooldown_left_ms;
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_EQ(net_state(2U).failures, 0);
  ASSERT_EQ(status().counters.cooldowns, 1);
  ASSERT_EQ(status().networks_cooling, 1);
  ASSERT_TRUE(status().cooldown_on);
  a_again = false;
  for (i = 0; (i < 30) && !a_again; i++)
  {
    run_until_join();
    k = s_calls_join - 1;
    if (joined(k, "NetA"))
    {
      a_again = true;
      ASSERT_TRUE(s_join_at[k] >= end);        /* not while it cools */
      ASSERT_TRUE(s_join_at[k] < end + 4000U); /* within the round after it */
    }
  }
  ASSERT_TRUE(a_again);
  ASSERT_LOCKING();

  /* CONNECTED clears a network's count; LINK_LOST doesn't count; NO_TRAFFIC does. A hollow
   * NetA (NO_TRAFFIC) keeps its count over its next CONNECTED, even after NetB proved traffic;
   * an OK report on NetA then clears it. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
  reset_networks(&cfg, two, 2U);
  fail_joins_to("NetA", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetB", OWLINK_REASON_AP_NOT_FOUND);
  join_now();
  run_until_join();
  run_until_join();
  ASSERT_EQ(net_state(0U).failures, 1);
  ASSERT_EQ(net_state(1U).failures, 1);
  fail_joins_to("NetA", OWLINK_REASON_NONE);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(net_state(0U).failures, 0);
  ASSERT_EQ(net_state(1U).failures, 1);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_LINK_LOST);
  ASSERT_EQ(net_state(0U).failures, 0);
  run_until_join();
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  no_traffic_now();
  ASSERT_EQ(net_state(0U).failures, 1);
  fail_joins_to("NetB", OWLINK_REASON_NONE);
  run_until_join();
  ASSERT_TRUE(joined(s_calls_join - 1, "NetB"));
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  advance(200U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  run_until_join();
  ASSERT_TRUE(joined(s_calls_join - 1, "NetB")); /* the plain retry */
  run_until_join();
  ASSERT_TRUE(joined(s_calls_join - 1, "NetA"));
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(net_state(0U).failures, 1); /* unproven: kept */
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  advance(200U);
  ASSERT_EQ(net_state(0U).failures, 0);
  ASSERT_LOCKING();

  /* An answered health probe clears the count too. */
  cfg = health_cfg();
  cfg.cooldown_ms = 600000U;
  port = probe_port();
  reset(NULL);
  ASSERT_EQ(owlink_init_networks(&s_mgr, &port, &cfg, two, 2U), OWLINK_OK);
  after_init();
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  connect_now();
  no_traffic_now();
  run_until_join();
  run_until_join();
  ASSERT_TRUE(joined(2, "NetA"));
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(net_state(0U).failures, 1);
  s_probe_read = OWLINK_PROBE_OK;
  run_until_probe(1);
  advance(200U);
  ASSERT_EQ(net_state(0U).failures, 0);
  ASSERT_LOCKING();

  /* Every network cooling: each tried once per round, the soonest-ending first (C, B, A, the
   * order they first failed in: STRONGEST's), with no scan (none available to rank). */
  cfg = cooldown_cfg(OWLINK_SELECT_STRONGEST, 600000U, 1U);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetA", -70);
  scan_add("NetB", -60);
  scan_add("NetC", -50);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  for (k = 0; k < 9; k++)
  {
    run_until_join();
  }
  check_joins(0, cba, 9);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(status().counters.cooldowns, 8);
  ASSERT_EQ(status().networks_cooling, 3);

  /* Every network cooling, the soonest one's join failing uncounted (DRIVER_ERROR, so its
   * cooldown still ends first): tried once in the round, then the next soonest. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 1U);
  reset_networks(&cfg, s_three, 3U);
  join_failing();
  run_until_join();
  run_until_join();
  fail_joins_to("NetA", OWLINK_REASON_DRIVER_ERROR);
  run_until_join();
  ASSERT_EQ(status().networks_cooling, 3);
  ASSERT_TRUE(joined(3, "NetA"));
  run_until_join();
  ASSERT_TRUE(joined(4, "NetB"));
  ASSERT_LOCKING();

  /* stop() clears every network's count and cooldown (the counters stay); so does a change of
   * networks, running or in IDLE. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 1U);
  reset_networks(&cfg, s_three, 3U);
  join_failing();
  run_until_join();
  ASSERT_TRUE(net_state(0U).cooling);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_IDLE);
  ASSERT_FALSE(net_state(0U).cooling);
  ASSERT_EQ(status().networks_cooling, 0);
  ASSERT_EQ(status().counters.cooldowns, 1);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  run_until_join();
  advance(100U);
  ASSERT_TRUE(net_state(0U).cooling);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  run_until_state(OWLINK_STATE_STARTING);
  ASSERT_TRUE(net_state(0U).cooling);
  ASSERT_EQ(owlink_set_networks(&s_mgr, s_three, 3U), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(count_events(OWLINK_EVENT_NETWORK_CHANGED), 1);
  ASSERT_FALSE(net_state(0U).cooling);
  ASSERT_EQ(status().networks_cooling, 0);
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(owlink_set_networks(&s_mgr, two, 2U), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(status().network_count, 2);
  ASSERT_FALSE(net_state(0U).cooling);
  ASSERT_LOCKING();

  /* A hung driver: NetA, NetB, NetA, NetB, NetA all time out, NetA cools at its third; the
   * radio restart clears both (restartable failures), cooldown included. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
  cfg.join_timeout_ms = 1000U;
  cfg.restart_after_failures = 5U;
  reset_networks(&cfg, two, 2U);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(5U);
  ASSERT_TRUE(net_state(0U).cooling);
  ASSERT_EQ(net_state(1U).failures, 2);
  ASSERT_EQ(status().networks_cooling, 1);
  run_restarts(1);
  ns = net_state(0U);
  ASSERT_EQ(ns.failures, 0);
  ASSERT_FALSE(ns.cooling);
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_EQ(status().networks_cooling, 0);

  /* NetA's password is wrong (AUTH_FAILED), NetB to NetD time out: the restart after the fifth
   * timeout keeps NetA's two failures, and NetA cools at its third. */
  reset_networks(&cfg, s_four, 4U);
  fail_joins_to("NetA", OWLINK_REASON_AUTH_FAILED);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_restarts(1);
  ASSERT_EQ(status().counters.failures, 7);
  ASSERT_EQ(net_state(0U).failures, 2);
  ASSERT_FALSE(net_state(0U).cooling);
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_EQ(net_state(2U).failures, 0);
  ASSERT_EQ(net_state(3U).failures, 0);
  run_failures(2U);
  ASSERT_TRUE(joined(7, "NetD"));
  ASSERT_TRUE(joined(8, "NetA"));
  ASSERT_TRUE(net_state(0U).cooling);
  ASSERT_LOCKING();

  /* ORDER with cooldowns (in rounds), a radio restart, then STARTING's timeout: the next join is
   * the one without cooldowns (NetC), also with prefer_last: STARTING's failure leaves the order
   * where the last join left it. */
  for (i = 0; i < 3; i++)
  {
    cfg = policy(OWLINK_SELECT_ORDER, i == 2);
    cfg.join_timeout_ms = 1000U;
    cfg.cooldown_ms = (i == 0) ? 0U : 600000U;
    reset_networks(&cfg, s_three, 3U);
    join_now();
    set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
    run_failures(5U);
    set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
    run_failures(1U);
    ASSERT_EQ(s_calls_restart, 1);
    ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_DRIVER_ERROR], 1);
    set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
    run_until_join();
    ASSERT_EQ(s_calls_join, 6);
    ASSERT_TRUE(joined(5, "NetC"));
  }

  /* STRONGEST: the interface off during a scan, then a scan that fails: list order goes on
   * from the last join (NetA failed: NetB next), not from the network it was on. */
  cfg = policy(OWLINK_SELECT_STRONGEST, false);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetB", -50);
  scan_add("NetC", -60);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  run_until_join();
  run_until_join();
  run_until_join();
  ASSERT_TRUE(joined(2, "NetA"));
  s_scan_poll = OWLINK_SCAN_RUNNING;
  run_until_state(OWLINK_STATE_SCANNING);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_DRIVER_ERROR);
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  s_scan_poll = OWLINK_SCAN_FAILED;
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 3);
  ASSERT_TRUE(joined(3, "NetB"));

  /* ORDER with cooldowns and nothing cooling: S29's order; the status shows the latest tried. */
  cfg = policy(OWLINK_SELECT_ORDER, false);
  cfg.join_timeout_ms = 1000U;
  cfg.cooldown_ms = 600000U;
  cfg.cooldown_failures = 10U;
  reset_networks(&cfg, s_three, 3U);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(1U);
  ASSERT_TRUE(ssid_is(status().ssid, "NetA"));
  run_failures(4U);
  run_restarts(1);
  run_until_join();
  ASSERT_EQ(s_calls_join, 6);
  check_joins(0, s29_order, 6);
  ASSERT_LOCKING();

  /* prefer_last with the last connected network cooling: skipped, and the scan isn't skipped
   * for it (a scan, then NetB, the strongest available). */
  cfg = cooldown_cfg(OWLINK_SELECT_STRONGEST, 600000U, 1U);
  cfg.prefer_last = true;
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetA", -70);
  scan_add("NetB", -60);
  scan_add("NetC", -50);
  fail_joins_to("NetA", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  run_until_join();
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(ssid_is(status().ssid, "NetC"));
  no_traffic_now();
  ASSERT_TRUE(net_state(2U).cooling);
  run_until_join();
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 2);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 3);
  ASSERT_TRUE(joined(1, "NetB"));
  ASSERT_TRUE(joined(2, "NetA"));
  ASSERT_TRUE(joined(3, "NetB"));

  /* STRONGEST with the strongest seen network cooling: the next available seen one; none seen
   * available: the first available in list order (NetA, not NetD after the last join). */
  cfg = cooldown_cfg(OWLINK_SELECT_STRONGEST, 600000U, 1U);
  reset_scan(&cfg, s_four, 4U);
  scan_add("NetB", -60);
  scan_add("NetC", -50);
  fail_joins_to("NetC", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetA", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetD", OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  for (k = 0; k < 5; k++)
  {
    run_until_join();
  }
  check_joins(0, strongest, 5);
  ASSERT_EQ(s_calls_scan_start, 2);

  /* SEEN with the earliest seen network cooling: the next seen one, as above. */
  cfg = cooldown_cfg(OWLINK_SELECT_SEEN, 600000U, 1U);
  reset_scan(&cfg, s_four, 4U);
  scan_add("NetC", -50);
  scan_add("NetB", -60);
  fail_joins_to("NetB", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetA", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetC", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetD", OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  for (k = 0; k < 5; k++)
  {
    run_until_join();
  }
  check_joins(0, seen, 5);
  ASSERT_EQ(s_calls_scan_start, 2);

  /* Without scan_bssid: one network cooling, two available: a scan; two cooling: none (list
   * order). */
  cfg = cooldown_cfg(OWLINK_SELECT_STRONGEST, 600000U, 1U);
  reset_scan(&cfg, s_three, 3U);
  scan_add("NetA", -70);
  scan_add("NetB", -60);
  scan_add("NetC", -50);
  fail_joins_to("NetC", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetA", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  run_until_join();
  run_until_join();
  run_until_join();
  fail_joins_to("NetB", OWLINK_REASON_AP_NOT_FOUND);
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_TRUE(joined(3, "NetB"));
  run_until_join();
  run_until_join();
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_TRUE(joined(4, "NetA"));
  ASSERT_TRUE(joined(5, "NetA"));

  /* A plain retry ignores cooldowns: NetB, cooling and unproven, connected through the
   * fallback, drops: its plain retry is NetB. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 1U);
  reset_networks(&cfg, two, 2U);
  fail_joins_to("NetA", OWLINK_REASON_AP_NOT_FOUND);
  join_now();
  run_until_join();
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  no_traffic_now();
  run_until_join();
  ASSERT_TRUE(joined(2, "NetA")); /* every network cooling: the untried one */
  run_until_join();
  ASSERT_TRUE(joined(3, "NetB")); /* a new round: the soonest-ending */
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(net_state(1U).cooling);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  run_until_join();
  ASSERT_TRUE(joined(4, "NetB"));
  ASSERT_TRUE(net_state(1U).cooling);
  ASSERT_LOCKING();
}

static void test_S47_cooldown_config_and_view(void)
{
  static const char *const order[5] = {"NetA", "NetB", "NetC", "NetA", "NetB"};
  static owlink_t blank; /* zero-filled: not initialised */
  owlink_config_t cfg;
  owlink_port_t port = fake_port();
  owlink_network_state_t ns;
  owlink_t m;
  uint32_t left;
  uint32_t end;
  int i;
  int s;

  /* cooldown_failures 0 with cooldowns on: OWLINK_ERR_CONFIG; with them off: valid. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.cooldown_ms = 1000U;
  cfg.cooldown_failures = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "TestNet", NULL), OWLINK_ERR_CONFIG);
  cfg.cooldown_failures = 1U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "TestNet", NULL), OWLINK_OK);
  cfg.cooldown_ms = 0U;
  cfg.cooldown_failures = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "TestNet", NULL), OWLINK_OK);

  /* Cooldowns off (cooldown_failures 3, then 0): every network failing writes no slot; no
   * cooldown, every state zero, and list order as in 0.9.1 (the status on the next network). */
  for (i = 0; i < 2; i++)
  {
    ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
    cfg.cooldown_failures = (i == 0) ? 3U : 0U;
    reset_networks(&cfg, s_three, 3U);
    join_failing();
    ASSERT_TRUE(ssid_is(status().ssid, "NetB"));
    run_failures(4U);
    ASSERT_EQ(status().counters.failures, 5);
    check_joins(0, order, 5);
    ASSERT_FALSE(status().cooldown_on);
    ASSERT_EQ(status().networks_cooling, 0);
    ASSERT_EQ(status().counters.cooldowns, 0);
    for (s = 0; s < 3; s++)
    {
      ns = net_state((size_t)s);
      ASSERT_TRUE(all_zero(&ns, sizeof(ns)));
    }
    for (s = 0; s < (int)OWLINK_COOLDOWN_SLOTS; s++)
    {
      ASSERT_EQ(s_mgr.cooldown[s].network, 0xFF);
    }
  }

  /* owlink_get_network_state(): out NULL first (nothing written), then *out zeroed, the
   * manager, the lock, and under it the index (past the list: OWLINK_ERR_NO_ENTRY); a failed
   * give: OWLINK_ERR_UNLOCK, filled when the index was in the list. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 60000U, 1U);
  reset_networks(&cfg, s_three, 3U);
  join_failing();
  run_until_join();
  ASSERT_EQ(owlink_get_network_state(&s_mgr, 0U, NULL), OWLINK_ERR_NULL);
  memset(&ns, 0xA5, sizeof(ns));
  ASSERT_EQ(owlink_get_network_state(NULL, 0U, &ns), OWLINK_ERR_NULL);
  ASSERT_TRUE(all_zero(&ns, sizeof(ns)));
  memset(&ns, 0xA5, sizeof(ns));
  ASSERT_EQ(owlink_get_network_state(&blank, 0U, &ns), OWLINK_ERR_NOT_INIT);
  ASSERT_TRUE(all_zero(&ns, sizeof(ns)));
  memset(&ns, 0xA5, sizeof(ns));
  s_lock_fail_next = true;
  ASSERT_EQ(owlink_get_network_state(&s_mgr, 9U, &ns), OWLINK_ERR_LOCK); /* before the index */
  ASSERT_TRUE(all_zero(&ns, sizeof(ns)));
  memset(&ns, 0xA5, sizeof(ns));
  ASSERT_EQ(owlink_get_network_state(&s_mgr, 3U, &ns), OWLINK_ERR_NO_ENTRY);
  ASSERT_TRUE(all_zero(&ns, sizeof(ns)));
  ASSERT_EQ(owlink_get_network_state(&s_mgr, 256U, &ns), OWLINK_ERR_NO_ENTRY);
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_get_network_state(&s_mgr, 0U, &ns), OWLINK_ERR_UNLOCK);
  ASSERT_TRUE(ns.cooling);
  memset(&ns, 0xA5, sizeof(ns));
  ASSERT_EQ(owlink_get_network_state(&s_mgr, 3U, &ns), OWLINK_ERR_UNLOCK);
  ASSERT_TRUE(all_zero(&ns, sizeof(ns)));
  s_lock_fail_gives = false;
  ASSERT_TRUE(net_state(0U).cooling);

  /* The values (NetA failing, NetB and NetC uncounted): the time left counts down with the
   * clock; at its end, not cooling. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 10000U, 2U);
  reset_networks(&cfg, s_three, 3U);
  fail_joins_to("NetA", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetC", OWLINK_REASON_DRIVER_ERROR);
  join_now();
  run_until_join();
  ns = net_state(0U);
  ASSERT_EQ(ns.failures, 1);
  ASSERT_FALSE(ns.cooling);
  ASSERT_EQ(ns.cooldown_left_ms, 0);
  run_until_join();
  run_until_join();
  run_until_join();
  ns = net_state(0U);
  ASSERT_EQ(ns.failures, 0);
  ASSERT_TRUE(ns.cooling);
  left = ns.cooldown_left_ms;
  ASSERT_TRUE((left > 1000U) && (left <= 10000U));
  s_clock += 1000U;
  ASSERT_EQ(net_state(0U).cooldown_left_ms, left - 1000U);
  s_clock += left - 1000U;
  ns = net_state(0U);
  ASSERT_FALSE(ns.cooling);
  ASSERT_EQ(ns.cooldown_left_ms, 0);
  ASSERT_EQ(status().networks_cooling, 0);
  ASSERT_EQ(status().counters.cooldowns, 1);

  /* The cooldown ends cooldown_ms after the failure's commit, exactly; a choice at that very
   * clock reading takes NetA (no longer cooling), where one a ms earlier would take NetB. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 10000U, 1U);
  reset_networks(&cfg, s_three, 3U);
  fail_joins_to("NetA", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("NetC", OWLINK_REASON_DRIVER_ERROR);
  join_now();
  end = must_first(OWLINK_EVENT_FAILED)->at + 10000U;
  ASSERT_EQ(net_state(0U).cooldown_left_ms, end - s_clock);
  run_until_join();
  run_until_join();
  ASSERT_TRUE(joined(2, "NetC"));
  poll_after(50U); /* NetC fails: BACKOFF, every network tried */
  ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  ASSERT_TRUE(s_clock + 1000U < end);
  s_clock = end;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_join, 4);
  ASSERT_TRUE(joined(3, "NetA"));
  ASSERT_LOCKING();
}

/* S48: commits retried with the cooldown state. */
static void test_S48_cooldown_commits_retried(void)
{
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  static const owlink_bssid_t pins[2] = {{{0x02U, 0U, 0U, 0U, 0U, 0x01U}},
                                         {{0U, 0U, 0U, 0U, 0U, 0U}}};
  owlink_config_t cfg;
  owlink_network_state_t ns;
  const event_t *e;
  int i;

  /* A reset on proven traffic, kept through a failed take, applied at the next good one. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
  reset_networks(&cfg, two, 2U);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  connect_now();
  no_traffic_now();
  run_until_join();
  run_until_join();
  ASSERT_TRUE(joined(2, "NetA"));
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(net_state(0U).failures, 1);
  ASSERT_EQ(owlink_report_traffic_ok(&s_mgr, status().connection), OWLINK_OK);
  fail_take_at(3); /* the poll's take, the report's, then the next poll's */
  poll_after(50U);
  poll_after(50U);
  ASSERT_EQ(net_state(0U).failures, 1);
  poll_after(50U);
  ASSERT_EQ(net_state(0U).failures, 0);
  ASSERT_TRUE(status().counters.lock_failures >= 1U);

  /* A retried FAILED commit counts the failure, and then the cooldown, once. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 2U);
  reset_networks(&cfg, two, 2U);
  fail_joins_to("NetA", OWLINK_REASON_AP_NOT_FOUND);
  fail_joins_to("NetB", OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  for (i = 0; i < 2; i++)
  {
    poll_until_join();
    if (i == 1)
    {
      poll_until_join();
    }
    ASSERT_TRUE(joined(s_calls_join - 1, "NetA"));
    ASSERT_EQ(state(), OWLINK_STATE_JOINING);
    s_lock_fail_after_port = true;
    poll_after(50U); /* FAILED read: leave(), then the commit's take fails */
    ASSERT_EQ(state(), OWLINK_STATE_JOINING);
    ASSERT_EQ(net_state(0U).failures, i);
    poll_after(50U); /* the retry */
    ASSERT_EQ(state(), OWLINK_STATE_BACKOFF);
  }
  ns = net_state(0U);
  ASSERT_EQ(ns.failures, 0);
  ASSERT_TRUE(ns.cooling);
  ASSERT_EQ(status().counters.cooldowns, 1);
  ASSERT_EQ(status().counters.failures, 3);

  /* A retried JOINING commit keeps the event's BSSID. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
  reset_pins(&cfg, pin_port(), two, pins, 2U);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  (void)owlink_poll(&s_mgr);
  s_lock_fail_after_port = true;
  poll_after(50U); /* join_bssid(), then JOINING's take fails */
  ASSERT_EQ(state(), OWLINK_STATE_STARTING);
  ASSERT_EQ(count_events(OWLINK_EVENT_JOINING), 0);
  poll_after(50U);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  e = latest_event(OWLINK_EVENT_JOINING);
  ASSERT_TRUE(e->has_bssid);
  ASSERT_TRUE(memcmp(e->bssid, pins[0].addr, 6U) == 0);
  ASSERT_EQ(s_calls_join, 1);

  /* Retried RADIO_RESTARTED, NETWORK_CHANGED and STOPPED commits clear the slots, as their
   * first attempts would have. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
  cfg.join_timeout_ms = 1000U;
  cfg.restart_after_failures = 2U;
  reset_networks(&cfg, two, 2U);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
  run_failures(2U);
  ASSERT_EQ(net_state(0U).failures, 1);
  s_lock_fail_after_port = true;
  run_restarts(1);
  advance(100U);
  ASSERT_EQ(count_events(OWLINK_EVENT_RADIO_RESTARTED), 1);
  ASSERT_EQ(net_state(0U).failures, 0);
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_TRUE(status().counters.lock_failures >= 1U);
  for (i = 0; i < 2; i++)
  {
    cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
    reset_networks(&cfg, two, 2U);
    join_failing();
    set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 1);
    run_until_join();
    ASSERT_EQ(net_state(0U).failures, 1);
    if (i == 0)
    {
      ASSERT_EQ(owlink_set_networks(&s_mgr, two, 2U), OWLINK_OK);
    }
    else
    {
      ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
    }
    s_lock_fail_after_port = true;
    poll_after(50U); /* leave(), then the commit's take fails */
    ASSERT_EQ(net_state(0U).failures, 1);
    poll_after(50U); /* the retry */
    ASSERT_EQ(count_events((i == 0) ? OWLINK_EVENT_NETWORK_CHANGED : OWLINK_EVENT_STOPPED), 1);
    ASSERT_EQ(net_state(0U).failures, 0);
  }
  ASSERT_LOCKING();
}

/* S49: the eight slots, through the API. */
static void test_S49_cooldown_slots(void)
{
  owlink_config_t cfg;
  int named;
  int k;
  int s;

  /* A fresh manager: eight free slots. Network 0's first failure takes one, which every read
   * then finds. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 3U);
  reset_networks(&cfg, s_ten, 9U);
  for (s = 0; s < (int)OWLINK_COOLDOWN_SLOTS; s++)
  {
    ASSERT_EQ(s_mgr.cooldown[s].network, 0xFF);
  }
  fail_joins_to("N1", OWLINK_REASON_DRIVER_ERROR);
  fail_joins_to("N8", OWLINK_REASON_DRIVER_ERROR);
  join_failing();
  run_until_join();
  named = 0;
  for (s = 0; s < (int)OWLINK_COOLDOWN_SLOTS; s++)
  {
    named += (s_mgr.cooldown[s].network == 0U) ? 1 : 0;
  }
  ASSERT_EQ(named, 1);
  ASSERT_EQ(net_state(0U).failures, 1);

  /* Nine networks, N1 and N8 not counted in the first round: seven slots taken. In the second,
   * N1 takes the free slot; N8 then replaces the slot not cooling with the fewest failures
   * (N1's, not the lowest slot). */
  for (k = 2; k <= 9; k++)
  {
    run_until_join();
  }
  ASSERT_TRUE(joined(9, "N0"));
  fail_joins_to("N1", OWLINK_REASON_NONE);
  fail_joins_to("N8", OWLINK_REASON_NONE);
  for (k = 10; k <= 18; k++)
  {
    run_until_join();
  }
  ASSERT_TRUE(joined(17, "N8"));
  ASSERT_TRUE(joined(18, "N0"));
  ASSERT_EQ(net_state(8U).failures, 1);
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_EQ(net_state(0U).failures, 2);
  ASSERT_EQ(net_state(2U).failures, 2);
  ASSERT_EQ(net_state(7U).failures, 2);

  /* Ten networks, each failure a cooldown: the slots fill, then (all eight cooling) N8 and N9
   * replace the slots whose cooldowns end soonest (N0's and N1's). */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 600000U, 1U);
  reset_networks(&cfg, s_ten, 10U);
  join_failing();
  for (k = 1; k <= 10; k++)
  {
    run_until_join();
  }
  ASSERT_TRUE(net_state(8U).cooling);
  ASSERT_TRUE(net_state(9U).cooling);
  ASSERT_TRUE(net_state(2U).cooling);
  ASSERT_FALSE(net_state(0U).cooling);
  ASSERT_FALSE(net_state(1U).cooling);
  ASSERT_EQ(status().networks_cooling, 8);
  ASSERT_EQ(status().counters.cooldowns, 10);
  ASSERT_TRUE(joined(10, "N0"));
  ASSERT_LOCKING();
}

/*=======================================================================================
 * Event history
 *=======================================================================================*/

static owlink_history_entry_t s_hist[8];
static owlink_history_entry_t s_hist2[8 + 1]; /* used as 4 entries, the rest a guard */

/* The kept event numbered after @p after, which must be there. */
static owlink_history_entry_t hist_after(uint32_t after)
{
  owlink_history_entry_t e;

  ASSERT_EQ(owlink_get_history(&s_mgr, after, &e), OWLINK_OK);
  return e;
}

/* The number before the oldest kept: where a reader starts. */
static uint32_t hist_start(void)
{
  owlink_status_t st = status();

  return st.counters.events - (uint32_t)st.history_count;
}

/* The latest event's number. */
static uint32_t hist_newest(void)
{
  return status().counters.events;
}

/* Two events, STOPPED then STARTED, from the requests (any state but IDLE). */
static void two_events(void)
{
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  poll_after(100U);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  poll_after(100U);
}

static bool all_bytes(const void *p, size_t n, uint8_t value)
{
  const uint8_t *b = (const uint8_t *)p;
  size_t i;
  bool same = true;

  for (i = 0U; i < n; i++)
  {
    same = same && (b[i] == value);
  }
  return same;
}

static void test_S50_history(void)
{
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  static const owlink_bssid_t pins[2] = {{{0x02U, 0U, 0U, 0U, 0U, 0x01U}},
                                         {{0U, 0U, 0U, 0U, 0U, 0U}}};
  owlink_history_entry_t e;
  owlink_history_entry_t e2;
  owlink_status_t st;
  owlink_config_t cfg;
  const event_t *failed;
  uint32_t n;
  uint32_t first;
  int i;

  /* A history of 4: STARTED, JOINING NetA (pinned), FAILED, JOINING NetB, CONNECTED: the
   * first is dropped; each entry is its event, numbered as the callbacks' events. */
  (void)owlink_config_defaults(&cfg);
  reset_pins(&cfg, pin_port(), two, pins, 2U);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_OK);
  st = status();
  ASSERT_EQ(st.history_capacity, 4);
  ASSERT_EQ(st.history_count, 0);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  failed = latest_event(OWLINK_EVENT_FAILED);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  run_until_join();
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  st = status();
  ASSERT_EQ(st.counters.events, 5);
  ASSERT_EQ(st.history_count, 4);
  ASSERT_EQ(s_event_count, 5);
  for (i = 0; i < 5; i++)
  {
    ASSERT_EQ(s_events[i].number, (uint32_t)i + 1U);
  }
  ASSERT_EQ(hist_start(), 1);
  e = hist_after(hist_start());
  ASSERT_EQ(e.number, 2);
  ASSERT_EQ(e.id, OWLINK_EVENT_JOINING);
  ASSERT_TRUE(ssid_is(e.ssid, "NetA"));
  ASSERT_TRUE(e.has_bssid);
  ASSERT_TRUE(memcmp(e.bssid, pins[0].addr, 6U) == 0);
  ASSERT_EQ(e.at_ms, (uint64_t)(s_events[1].at - 1000U));
  e = hist_after(2U);
  ASSERT_EQ(e.number, 3);
  ASSERT_EQ(e.id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(e.reason, OWLINK_REASON_AUTH_FAILED);
  ASSERT_EQ(e.raw, 202);
  ASSERT_EQ(e.retry_ms, failed->retry_ms);
  ASSERT_TRUE(ssid_is(e.ssid, "NetA"));
  ASSERT_FALSE(e.has_bssid);
  e = hist_after(3U);
  ASSERT_EQ(e.id, OWLINK_EVENT_JOINING);
  ASSERT_TRUE(ssid_is(e.ssid, "NetB"));
  ASSERT_FALSE(e.has_bssid);
  e = hist_after(4U);
  ASSERT_EQ(e.number, 5);
  ASSERT_EQ(e.id, OWLINK_EVENT_CONNECTED);
  ASSERT_EQ(e.connection, status().connection);
  ASSERT_EQ(owlink_get_history(&s_mgr, 5U, &e), OWLINK_ERR_NO_ENTRY); /* none newer */
  ASSERT_EQ(hist_after(0U).number, 2);                                 /* behind: the oldest */

  /* A drop: DISCONNECTED then FAILED, the same clock; inside the DISCONNECTED callback both
   * are already numbered and kept. */
  s_history_in_disconnected = true;
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_TRUE(s_history_seen_in_disconnected);
  e = hist_after(5U);
  e2 = hist_after(6U);
  ASSERT_EQ(e.id, OWLINK_EVENT_DISCONNECTED);
  ASSERT_EQ(e.reason, OWLINK_REASON_LINK_LOST);
  ASSERT_TRUE(ssid_is(e.ssid, "NetB"));
  ASSERT_EQ(e2.id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(e.at_ms, e2.at_ms);
  ASSERT_EQ(hist_start(), 3);

  /* The age is worked out at each read. */
  e = hist_after(6U);
  s_clock += 1000U;
  e2 = hist_after(6U);
  ASSERT_EQ(e2.age_ms, e.age_ms + 1000U);
  ASSERT_EQ(e2.at_ms, e.at_ms);

  /* No callback: still numbered and kept. */
  n = hist_newest();
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, NULL, NULL), OWLINK_OK);
  two_events();
  ASSERT_EQ(hist_newest(), n + 2U);
  ASSERT_EQ(hist_after(n).id, OWLINK_EVENT_STOPPED);
  ASSERT_EQ(owlink_set_event_cb(&s_mgr, on_event, NULL), OWLINK_OK);

  /* Off: nothing kept, the numbering goes on. */
  ASSERT_EQ(owlink_set_history(&s_mgr, NULL, 0U), OWLINK_OK);
  st = status();
  ASSERT_EQ(st.history_capacity, 0);
  ASSERT_EQ(st.history_count, 0);
  n = hist_newest();
  two_events();
  ASSERT_EQ(hist_newest(), n + 2U);
  ASSERT_EQ(owlink_get_history(&s_mgr, 0U, &e), OWLINK_ERR_NO_ENTRY);
  ASSERT_TRUE(all_zero(&e, sizeof(e)));

  /* Set while running: emptied, the numbering continued; the old buffer is left alone after. */
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_OK);
  two_events();
  ASSERT_EQ(status().history_count, 2);
  ASSERT_EQ(hist_after(hist_start()).number, n + 3U);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist2, 4U), OWLINK_OK);
  ASSERT_EQ(status().history_count, 0);
  memset(s_hist, 0x5A, sizeof(s_hist));
  two_events();
  ASSERT_TRUE(all_bytes(s_hist, sizeof(s_hist), 0x5AU));
  ASSERT_EQ(status().history_count, 2);

  /* A smaller buffer after the ring passed its slot 4: nothing written past it. */
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 8U), OWLINK_OK);
  for (i = 0; i < 3; i++)
  {
    two_events(); /* six events: the next slot is 6 */
  }
  memset(s_hist2, 0xA5, sizeof(s_hist2));
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist2, 4U), OWLINK_OK);
  n = hist_newest();
  for (i = 0; i < 3; i++)
  {
    two_events();
  }
  ASSERT_TRUE(all_bytes(&s_hist2[4], 5U * sizeof(s_hist2[0]), 0xA5U)); /* none past slot 3 */
  ASSERT_EQ(status().history_count, 4);
  ASSERT_EQ(hist_after(hist_start()).number, n + 3U);

  /* The numbers wrap: 4294967294, 4294967295, 0, 1; a reader started from the status reads
   * every one. */
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_OK);
  s_mgr.counters.events = 0xFFFFFFFDU;
  two_events();
  two_events();
  st = status();
  ASSERT_EQ(st.counters.events, 1);
  first = hist_start();
  ASSERT_EQ(first, 0xFFFFFFFDU);
  e = hist_after(first);
  ASSERT_EQ(e.number, 0xFFFFFFFEU);
  e = hist_after(e.number);
  ASSERT_EQ(e.number, 0xFFFFFFFFU);
  e = hist_after(e.number);
  ASSERT_EQ(e.number, 0);
  e = hist_after(e.number);
  ASSERT_EQ(e.number, 1);
  ASSERT_EQ(owlink_get_history(&s_mgr, 1U, &e), OWLINK_ERR_NO_ENTRY);
  ASSERT_EQ(hist_after(0xFFFFFFF0U).number, 0xFFFFFFFEU); /* behind, across the wrap */

  /* C: owlink_init() turns the history off and starts the numbering over; an after kept from
   * before it reads as ahead: the oldest. */
  reset_networks(NULL, two, 2U);
  st = status();
  ASSERT_EQ(st.history_capacity, 0);
  ASSERT_EQ(st.counters.events, 0);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_OK);
  join_now();
  ASSERT_EQ(hist_newest(), 2);
  ASSERT_EQ(hist_after(100U).number, 1);
  ASSERT_LOCKING();
}

/* S51: the results, and a retried commit. */
static void test_S51_history_config(void)
{
  static owlink_t blank; /* zero-filled: not initialised */
  owlink_history_entry_t e;
  uint32_t n;

  reset(NULL);
  ASSERT_EQ(owlink_set_history(NULL, s_hist, 4U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_history(&blank, s_hist, 4U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_set_history(&blank, NULL, 4U), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(owlink_set_history(&s_mgr, NULL, 4U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_history(&s_mgr, NULL, OWLINK_HISTORY_MAX + 1U), OWLINK_ERR_NULL);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, OWLINK_HISTORY_MAX + 1U), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_set_history(&s_mgr, NULL, 0U), OWLINK_OK);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 0U), OWLINK_OK);
  ASSERT_EQ(status().history_capacity, 0);
  s_lock_fail_next = true;
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_ERR_LOCK);
  ASSERT_EQ(status().history_capacity, 0); /* nothing changed */
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  ASSERT_EQ(status().history_capacity, 4); /* set */
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, OWLINK_HISTORY_MAX), OWLINK_OK);
  ASSERT_EQ(status().history_capacity, OWLINK_HISTORY_MAX);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_OK);

  /* owlink_get_history(): out NULL first, then *out zeroed, the manager, the lock, and under it
   * the entry (none: OWLINK_ERR_NO_ENTRY); a failed give: filled when found. */
  join_now();
  ASSERT_EQ(owlink_get_history(&s_mgr, 0U, NULL), OWLINK_ERR_NULL);
  memset(&e, 0xA5, sizeof(e));
  ASSERT_EQ(owlink_get_history(NULL, 0U, &e), OWLINK_ERR_NULL);
  ASSERT_TRUE(all_zero(&e, sizeof(e)));
  memset(&e, 0xA5, sizeof(e));
  ASSERT_EQ(owlink_get_history(&blank, 0U, &e), OWLINK_ERR_NOT_INIT);
  ASSERT_TRUE(all_zero(&e, sizeof(e)));
  memset(&e, 0xA5, sizeof(e));
  s_lock_fail_next = true;
  ASSERT_EQ(owlink_get_history(&s_mgr, 0U, &e), OWLINK_ERR_LOCK);
  ASSERT_TRUE(all_zero(&e, sizeof(e)));
  memset(&e, 0xA5, sizeof(e));
  ASSERT_EQ(owlink_get_history(&s_mgr, 2U, &e), OWLINK_ERR_NO_ENTRY);
  ASSERT_TRUE(all_zero(&e, sizeof(e)));
  s_lock_fail_gives = true;
  ASSERT_EQ(owlink_get_history(&s_mgr, 0U, &e), OWLINK_ERR_UNLOCK);
  ASSERT_EQ(e.number, 1);
  ASSERT_EQ(e.id, OWLINK_EVENT_STARTED);
  memset(&e, 0xA5, sizeof(e));
  ASSERT_EQ(owlink_get_history(&s_mgr, 2U, &e), OWLINK_ERR_UNLOCK);
  ASSERT_TRUE(all_zero(&e, sizeof(e)));
  s_lock_fail_gives = false;

  /* A commit whose take fails numbers and keeps nothing; its retry does, once. */
  n = hist_newest();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, 201);
  s_lock_fail_after_port = true;
  poll_after(50U); /* leave(), then FAILED's take fails */
  ASSERT_EQ(hist_newest(), n);
  ASSERT_EQ(owlink_get_history(&s_mgr, n, &e), OWLINK_ERR_NO_ENTRY);
  poll_after(50U); /* the retry */
  ASSERT_EQ(hist_newest(), n + 1U);
  e = hist_after(n);
  ASSERT_EQ(e.number, n + 1U);
  ASSERT_EQ(e.id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->number, n + 1U);
  ASSERT_LOCKING();
}

/* C08: what the test's emit does after a given line (it runs without the lock). */
static int s_hook_line;      /* after this line (from 1), the hook runs; 0: never */
static int s_hook_kind;      /* 1: two events; 2: the history set again; 3: as 1, then a give */
static void collect_with_hook(void *ctx, const char *line)
{
  collect_line(ctx, line);
  if ((s_hook_line != 0) && (s_lines == s_hook_line))
  {
    s_hook_line = 0;
    if (s_hook_kind == 2)
    {
      ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 3U), OWLINK_OK);
    }
    else
    {
      two_events();
      if (s_hook_kind == 3)
      {
        fail_give_at(2); /* the read past the header's newest */
      }
    }
  }
}

static owlink_result_t history_lines(const owlink_t *m, owlink_line_fn emit)
{
  s_out_len = 0U;
  s_out[0] = '\0';
  s_lines = 0;
  return owlink_history_lines(m, emit, &s_lines);
}

/* Fill three entries (STARTED, STOPPED, STARTED) in a history of 3. */
static void three_entries(void)
{
  reset(NULL);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 3U), OWLINK_OK);
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0); /* STARTING waits: no join */
  poll_after(10U);
  two_events();
  ASSERT_EQ(hist_newest(), 3);
}

static void test_C08_history_lines(void)
{
  static const owlink_network_t two[2] = {{"NetA", "pass-a"}, {"NetB", "pass-b"}};
  static const owlink_bssid_t pins[2] = {{{0x02U, 0U, 0U, 0U, 0U, 0x01U}},
                                         {{0U, 0U, 0U, 0U, 0U, 0U}}};
  static owlink_t blank; /* zero-filled: not initialised */
  static const char longest[] =
      "#4294967295 4294967295.9 s ago: FAILED xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx, "
      "RECOVERY_TIMEOUT (code -2147483648), retry in 4294967.2 s\n";
  owlink_config_t cfg;
  owlink_history_entry_t *slot;

  /* Each kind of line: a pinned join's BSSID, a failure's reason, code and retry, a
   * connection's number, an interruption's reason without a code, a DISCONNECTED's code. */
  (void)owlink_config_defaults(&cfg);
  reset_pins(&cfg, pin_port(), two, pins, 2U);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 8U), OWLINK_OK);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  run_until_join();
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 7);
  advance(60U);
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_EQ(s_lines, 8);
  ASSERT_OUT("History     : 7 of 7 events\n");
  ASSERT_OUT("#1 ");
  ASSERT_OUT(" s ago: STARTED NetA\n");
  ASSERT_OUT(" s ago: JOINING NetA (02:00:00:00:00:01)\n");
  ASSERT_OUT(" s ago: FAILED NetA, AUTH_FAILED (code 202), retry in 0.5 s\n");
  ASSERT_OUT(" s ago: JOINING NetB\n");
  ASSERT_OUT(" s ago: CONNECTED NetB, connection 1\n");
  ASSERT_OUT(" s ago: DISCONNECTED NetB, LINK_LOST (code 0)\n");
  ASSERT_OUT("#7 ");
  ASSERT_OUT(" s ago: LINK_INTERRUPTED NetB, LINK_LOST\n");

  /* Off; not initialised; NULL. */
  reset(NULL);
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_EQ(s_lines, 1);
  ASSERT_OUT("History     : off\n");
  ASSERT_EQ(history_lines(&blank, collect_line), OWLINK_ERR_NOT_INIT);
  ASSERT_EQ(s_lines, 1);
  ASSERT_OUT("History     : not initialised\n");
  ASSERT_EQ(history_lines(NULL, collect_line), OWLINK_ERR_NULL);
  ASSERT_EQ(history_lines(&s_mgr, NULL), OWLINK_ERR_NULL);
  ASSERT_EQ(s_lines, 0);

  /* C: the lock failing before (the status), and during the entries; failed gives. */
  three_entries();
  s_lock_fail_next = true;
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_LOCK);
  ASSERT_EQ(s_lines, 1);
  ASSERT_OUT("History     : unavailable (lock)\n");
  fail_take_at(3); /* the status, the first entry, then the second fails */
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_LOCK);
  ASSERT_EQ(s_lines, 3);
  ASSERT_OUT("History     : 3 of 3 events\n");
  ASSERT_OUT(" s ago: STARTED TestNet\n");
  ASSERT_OUT("History     : unavailable (lock)\n");
  fail_take_at(0);
  s_lock_fail_gives = true;
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_UNLOCK);
  s_lock_fail_gives = false;
  ASSERT_EQ(s_lines, 4);
  fail_give_at(5); /* the status, three entries, then the read that finds nothing */
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_UNLOCK);
  ASSERT_EQ(s_lines, 4);
  fail_give_at(1); /* only the status's (the header's) */
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_UNLOCK);
  ASSERT_EQ(s_lines, 4);
  fail_give_at(1);
  fail_take_at(3); /* and the second entry's take: the lock's failure wins */
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_LOCK);
  ASSERT_EQ(s_lines, 3);
  fail_take_at(0);
  fail_give_at(0);
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);

  /* During the dump: two events after the first entry overwrite the second (skipped) and are
   * newer than the header (not shown); with a failed give on the read past the header's
   * newest, OWLINK_ERR_UNLOCK; the history set again ends the entries. */
  three_entries();
  s_hook_line = 2;
  s_hook_kind = 1;
  ASSERT_EQ(history_lines(&s_mgr, collect_with_hook), OWLINK_OK);
  ASSERT_EQ(s_lines, 3);
  ASSERT_OUT("#1 ");
  ASSERT_NOT_OUT("#2 ");
  ASSERT_OUT("#3 ");
  ASSERT_NOT_OUT("#4 ");
  three_entries();
  s_hook_line = 2;
  s_hook_kind = 3;
  ASSERT_EQ(history_lines(&s_mgr, collect_with_hook), OWLINK_ERR_UNLOCK);
  fail_give_at(0);
  ASSERT_EQ(s_lines, 3);
  three_entries();
  s_hook_line = 2;
  s_hook_kind = 2;
  ASSERT_EQ(history_lines(&s_mgr, collect_with_hook), OWLINK_OK);
  ASSERT_EQ(s_lines, 2);

  /* Across the wrap: 4294967295, 0, 1, 2, all shown. */
  three_entries();
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 4U), OWLINK_OK);
  s_mgr.counters.events = 0xFFFFFFFEU;
  two_events();
  two_events();
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_EQ(s_lines, 5);
  ASSERT_OUT("History     : 4 of 2 events\n");
  ASSERT_OUT("#4294967295 ");
  ASSERT_OUT("#0 ");
  ASSERT_OUT("#1 ");
  ASSERT_OUT("#2 ");
  /* C: a failed give on the read that finds nothing leaves it zeroed, numbered 0, inside the
   * wrapped range: not an entry (it has no SSID). */
  fail_give_at(6); /* the status, four entries, then that read */
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_ERR_UNLOCK);
  ASSERT_EQ(s_lines, 5);
  fail_give_at(0);

  /* The longest line, whole: the entry made so in the application's buffer, the manager's
   * clock moved on. */
  three_entries();
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 1U), OWLINK_OK);
  s_mgr.counters.events = 0xFFFFFFFEU;
  ASSERT_EQ(owlink_stop(&s_mgr), OWLINK_OK);
  poll_after(100U);
  ASSERT_EQ(hist_newest(), 0xFFFFFFFFU);
  slot = &s_hist[0];
  slot->id = OWLINK_EVENT_FAILED;
  slot->reason = OWLINK_REASON_RECOVERY_TIMEOUT;
  slot->raw = INT32_MIN;
  slot->retry_ms = UINT32_MAX;
  slot->at_ms = 0U;
  memset(slot->ssid, 'x', OWLINK_SSID_MAX_LEN);
  slot->ssid[OWLINK_SSID_MAX_LEN] = '\0';
  slot->has_bssid = false;
  s_mgr.clock_ms = 4294967295999ULL;
  s_mgr.tick_ms = s_clock;
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_EQ(strlen(longest), 131U);
  ASSERT_OUT(longest);
  ASSERT_LOCKING();
}

static void test_C07_status_bssid(void)
{
  owlink_config_t cfg;

  /* The BSSID line where the port reports one, after Channel. */
  reset(NULL);
  s_info_bssid = true;
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("BSSID       : 02:11:22:33:44:55\n");
  s_info_bssid = false;
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_NOT_OUT("BSSID");
  ASSERT_NOT_OUT("Cooldown");

  /* The Cooldown line with cooldowns on: the networks cooling now, the cooldowns so far. */
  cfg = cooldown_cfg(OWLINK_SELECT_ORDER, 60000U, 1U);
  reset_networks(&cfg, s_three, 3U);
  join_failing();
  run_until_join();
  run_until_join();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Cooldown    : 2 cooling, 2 cooldowns\n");
  ASSERT_LOCKING();
}

/*=======================================================================================
 * Roaming (S52 on)
 *=======================================================================================*/

static const owlink_network_t s_one_a[1] = {{"NetA", "pass-a"}};

/* Roaming on the weak-signal trigger: an RSSI below -75 dBm, read every second; roam scans at
 * least 10 s apart, a 3 s scan timeout; a fixed 1 s backoff, no restarts. */
static owlink_config_t roam_cfg(void)
{
  owlink_config_t cfg;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.roam_rssi_dbm = -75;
  cfg.roam_check_ms = 1000U;
  cfg.roam_scan_min_ms = 10000U;
  cfg.scan_timeout_ms = 3000U;
  cfg.backoff_max_ms = 1000U;
  cfg.jitter_pct = 0U;
  cfg.restart_after_failures = 0U;
  return cfg;
}

/* The scanning, BSSID-joining port with the probe. */
static owlink_port_t roam_probe_port(void)
{
  owlink_port_t port = pin_scan_port();

  port.probe_start = fp_probe_start;
  port.probe_read = fp_probe_read;
  return port;
}

/* info() reports the access point ap(@p id). */
static void info_ap(uint8_t id)
{
  owlink_bssid_t pin = ap(id);

  s_info_bssid = true;
  memcpy(s_info_ap, pin.addr, 6U);
}

/* A fresh manager on @p port with @p networks and @p pins, connected (its first join), info()
 * reporting the access point ap(1) at -80 dBm; no scan results. Connected at 1150. */
static void roam_connected_on(const owlink_config_t *cfg, owlink_port_t port,
                              const owlink_network_t *networks, const owlink_bssid_t *pins,
                              uint8_t count)
{
  reset_pins(cfg, port, networks, pins, count);
  info_ap(1U);
  s_info_rssi = -80;
  connect_now();
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
}

static void roam_connected(const owlink_config_t *cfg, const owlink_network_t *networks,
                           const owlink_bssid_t *pins, uint8_t count)
{
  roam_connected_on(cfg, pin_scan_port(), networks, pins, count);
}

/* Poll 10 ms apart until the next scan_start() (bounded), and no further. */
static void poll_until_scan(void)
{
  int scans = s_calls_scan_start;
  int guard = 0;

  while ((s_calls_scan_start == scans) && (guard < 100000))
  {
    poll_after(10U);
    guard++;
  }
  ASSERT_TRUE(s_calls_scan_start > scans);
}

/* Poll for @p ms: every wait above 0 (never polling again at once), at most the period. */
static void wait_never_zero(uint32_t ms)
{
  uint32_t left = ms;
  uint32_t wait;

  while (left > 0U)
  {
    wait = owlink_poll(&s_mgr);
    ASSERT_TRUE(wait > 0U);
    ASSERT_TRUE(wait <= s_mgr.cfg.poll_period_ms);
    if (wait == 0U)
    {
      wait = 1U; /* a failed check: go on all the same */
    }
    if (wait > left)
    {
      wait = left;
    }
    s_clock += wait;
    left -= wait;
  }
}

/* The number of events @p id so far. */
static int events_of(owlink_event_id_t id)
{
  int n = 0;
  int i;

  for (i = 0; i < s_event_count; i++)
  {
    if (s_events[i].id == id)
    {
      n++;
    }
  }
  return n;
}

/* The latest JOINING is a roam's to ap(@p id) on @p ssid, after a DISCONNECTED with ROAMING. */
static void check_roam_event(const char *ssid, uint8_t id)
{
  owlink_bssid_t pin = ap(id);
  const event_t *joining = latest_event(OWLINK_EVENT_JOINING);
  const event_t *edge = latest_event(OWLINK_EVENT_DISCONNECTED);

  ASSERT_EQ(joining->reason, OWLINK_REASON_ROAMING);
  ASSERT_TRUE(joining->has_bssid);
  ASSERT_TRUE(memcmp(joining->bssid, pin.addr, 6U) == 0);
  ASSERT_TRUE(ssid_is(joining->ssid, ssid));
  ASSERT_EQ(edge->reason, OWLINK_REASON_ROAMING);
  ASSERT_EQ(edge->raw, 0);
  ASSERT_TRUE((edge + 1) == joining); /* DISCONNECTED right before it */
}

static void test_S52_weak_signal_roam(void)
{
  static const uint8_t zero[6] = {0U, 0U, 0U, 0U, 0U, 0U};
  static const uint8_t group[6] = {0x03U, 0U, 0U, 0U, 0U, 0x07U};
  owlink_config_t cfg = roam_cfg();
  owlink_bssid_t pins[1];
  uint32_t first;

  /* Two weak reads (-80 below -75) start a scan; an access point of the same SSID 10 dB
   * stronger: leave(), DISCONNECTED then JOINING with ROAMING, join_bssid() to its BSSID and
   * channel, CONNECTED. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -70, 2U, false, 11U);
  advance(1000U);
  ASSERT_EQ(s_calls_scan_start, 0); /* one weak read */
  advance(1500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 3150U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(strstr(s_log, "scan;leave;cb:DISCONNECTED;cb:JOINING;join;cb:CONNECTED;") != NULL);
  check_roam_event("NetA", 2U);
  check_join_ap(1, "NetA", 2U, 11U);
  check_join(1, "NetA", "pass-a");
  ASSERT_EQ(status().counters.roams, 1);
  ASSERT_EQ(status().counters.roam_scans, 1);
  ASSERT_EQ(status().counters.join_attempts, 2);
  ASSERT_EQ(status().counters.join_successes, 2);
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_EQ(status().counters.failures, 0);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_ROAMING], 0);
  ASSERT_TRUE(status().roam_on);

  /* One weak read, then a strong one: no scan. Weak again twice: a scan. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  advance(1000U);
  s_info_rssi = -60;
  advance(5000U);
  ASSERT_EQ(s_calls_scan_start, 0);
  s_info_rssi = -80;
  advance(1000U);
  ASSERT_EQ(s_calls_scan_start, 0); /* the strong reads counted from 0 again */
  advance(1100U);
  ASSERT_EQ(s_calls_scan_start, 1);

  /* An RSSI equal to roam_rssi_dbm is not weak. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  s_info_rssi = -75;
  advance(5000U);
  ASSERT_EQ(s_calls_scan_start, 0);

  /* A candidate only 5 dB stronger: no move (the margin is 8); exactly 8 dB: the move. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -75, 2U, false, 11U);
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_calls_join, 1);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().counters.roams, 0);
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -72, 2U, false, 11U);
  advance(2500U);
  check_join_ap(1, "NetA", 2U, 11U);

  /* The current access point itself, a zero and a group BSSID are never chosen: the weaker
   * ordinary one is. An open access point of a secured network is never chosen either. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -40, 1U, false, 1U);
  scan_add_raw("NetA", -41, zero, false, 1U);
  scan_add_raw("NetA", -42, group, false, 1U);
  scan_add_ap("NetA", -43, 4U, true, 1U);
  scan_add_ap("NetA", -71, 3U, false, 9U);
  advance(2500U);
  check_join_ap(1, "NetA", 3U, 9U);
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -43, 4U, true, 1U);
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_calls_join, 1);

  /* A pinned network never roams (SAME_SSID). */
  pins[0] = ap(1U);
  roam_connected(&cfg, s_one_a, pins, 1U);
  scan_add_ap("NetA", -50, 2U, false, 11U);
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_calls_join, 1);

  /* A second trigger within roam_scan_min_ms waits, and scans when it ends (10 s after the
   * first scan's start). */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  first = s_scan_at;
  advance(first + 9990U - s_clock);
  ASSERT_EQ(s_calls_scan_start, 1);
  advance(20U);
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, first + 10000U);

  /* After a roam scan the weak reads count from 0: with a 1 s minimum, the next scan comes two
   * reads (2 s) after it. */
  cfg.roam_scan_min_ms = 1000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  advance(2500U);
  first = s_scan_at;
  advance(first + 1990U - s_clock);
  ASSERT_EQ(s_calls_scan_start, 1);
  advance(20U);
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, first + 2000U);
  cfg.roam_scan_min_ms = 10000U;

  /* A scan that never ends: given up at scan_timeout_ms (3025, off the poll period's beat:
   * the wait comes down to it), no move; a FAILED scan: no move. */
  cfg.scan_timeout_ms = 3025U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -50, 2U, false, 11U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2200U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_TRUE(s_mgr.roam_scanning);
  advance(s_scan_at + 3020U - s_clock);
  ASSERT_TRUE(s_mgr.roam_scanning);
  advance(10U);
  ASSERT_FALSE(s_mgr.roam_scanning);
  ASSERT_EQ(s_calls_join, 1);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  cfg.scan_timeout_ms = 3000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -50, 2U, false, 11U);
  s_scan_poll = OWLINK_SCAN_FAILED;
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_FALSE(s_mgr.roam_scanning);
  ASSERT_EQ(s_calls_join, 1);

  /* No RSSI in info(): no weak read; at the decision, no move. An RSSI without a BSSID: no
   * move (the current access point couldn't be excluded). */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -50, 2U, false, 11U);
  s_info_no_rssi = true;
  advance(5000U);
  ASSERT_EQ(s_calls_scan_start, 0);
  s_info_no_rssi = false;
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2000U);
  ASSERT_EQ(s_calls_scan_start, 1);
  s_info_no_rssi = true;
  s_scan_poll = OWLINK_SCAN_DONE;
  advance(100U);
  ASSERT_FALSE(s_mgr.roam_scanning);
  ASSERT_EQ(s_calls_join, 1);
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -50, 2U, false, 11U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2100U);
  ASSERT_EQ(s_calls_scan_start, 1);
  s_info_bssid = false;
  s_scan_poll = OWLINK_SCAN_DONE;
  advance(100U);
  ASSERT_FALSE(s_mgr.roam_scanning);
  ASSERT_EQ(s_calls_join, 1);
  ASSERT_LOCKING();
}

static void test_S53_periodic_roam(void)
{
  owlink_config_t cfg = roam_cfg();

  /* roam_scan_ms alone: a scan every period while connected, the first a period after
   * CONNECTED (1150), each next a period after the latest scan's start. */
  cfg.roam_rssi_dbm = 0;
  cfg.roam_scan_ms = 20000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  advance(19900U);
  ASSERT_EQ(s_calls_scan_start, 0);
  advance(100U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 21150U);
  advance(20000U);
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, 41150U);
  ASSERT_TRUE(status().roam_on);

  /* Both triggers: a weak trigger between periods scans (once the minimum has passed) and
   * moves the next periodic scan a period after it. */
  cfg = roam_cfg();
  cfg.roam_scan_ms = 20000U;
  cfg.roam_scan_min_ms = 5000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  s_info_rssi = -60;
  advance(20100U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 21150U);
  s_info_rssi = -80;
  advance(5000U); /* weak at 22150 and 23150: asked, held by the minimum until 26150 */
  s_info_rssi = -60;
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, 26150U);
  advance(19800U); /* to 46100 */
  ASSERT_EQ(s_calls_scan_start, 2);
  advance(100U);
  ASSERT_EQ(s_calls_scan_start, 3);
  ASSERT_EQ(s_scan_at, 46150U);

  /* roam_scan_min_ms holds a periodic scan: a 5 s period with a 10 s minimum scans every
   * 10 s. */
  cfg = roam_cfg();
  cfg.roam_rssi_dbm = 0;
  cfg.roam_scan_ms = 5000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  advance(5100U);
  ASSERT_EQ(s_scan_at, 6150U);
  advance(9800U); /* to 16100 */
  ASSERT_EQ(s_calls_scan_start, 1);
  advance(200U);
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, 16150U);
  advance(10000U);
  ASSERT_EQ(s_calls_scan_start, 3);
  ASSERT_EQ(s_scan_at, 26150U);
  ASSERT_LOCKING();
}

static void test_S54_roam_scope(void)
{
  owlink_config_t cfg = roam_cfg();
  owlink_bssid_t pins[3];

  /* OWLINK_ROAM_LIST: another network of the list, stronger by the margin: the move to it
   * (JOINING names it; DISCONNECTED the one it left). */
  cfg.roam_scope = (uint8_t)OWLINK_ROAM_LIST;
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetB", -60, 5U, false, 3U);
  advance(2500U);
  check_roam_event("NetB", 5U);
  ASSERT_TRUE(ssid_is(latest_event(OWLINK_EVENT_DISCONNECTED)->ssid, "NetA"));
  check_join_ap(1, "NetB", 5U, 3U);
  check_join(1, "NetB", "pass-b");
  ASSERT_TRUE(ssid_is(status().ssid, "NetB"));

  /* SAME_SSID (the default) ignores the other networks. */
  cfg.roam_scope = (uint8_t)OWLINK_ROAM_SAME_SSID;
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetB", -50, 5U, false, 3U);
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_calls_join, 1);

  /* A pinned other network only through its pin (its other access points never). */
  cfg.roam_scope = (uint8_t)OWLINK_ROAM_LIST;
  memset(pins, 0, sizeof(pins));
  pins[1] = ap(9U);
  roam_connected(&cfg, s_three, pins, 3U);
  scan_add_ap("NetB", -50, 5U, false, 3U);
  scan_add_ap("NetB", -60, 9U, false, 4U);
  advance(2500U);
  check_join_ap(1, "NetB", 9U, 4U);

  /* An open network (NetC, no password) only through its open access points. */
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetC", -50, 6U, false, 1U);
  scan_add_ap("NetC", -65, 7U, true, 2U);
  advance(2500U);
  check_join_ap(1, "NetC", 7U, 2U);
  check_join(1, "NetC", NULL);

  /* Ties: the earlier network in the list (whatever the entries' order), then the earlier
   * entry. */
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetC", -60, 6U, true, 1U);
  scan_add_ap("NetB", -60, 5U, false, 2U);
  advance(2500U);
  check_join_ap(1, "NetB", 5U, 2U);
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetA", -60, 3U, false, 1U);
  scan_add_ap("NetA", -60, 2U, false, 2U);
  advance(2500U);
  check_join_ap(1, "NetA", 3U, 1U);

  /* A cooling network is never chosen: NetA cools after its failed join, NetB connects, and
   * NetA's stronger access point is skipped. */
  cfg.cooldown_ms = 600000U;
  cfg.cooldown_failures = 1U;
  reset_pins(&cfg, pin_scan_port(), s_three, NULL, 3U);
  info_ap(1U);
  s_info_rssi = -80;
  fail_joins_to("NetA", OWLINK_REASON_AUTH_FAILED);
  join_now();
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  fail_joins_to("NetA", OWLINK_REASON_NONE);
  run_until_join();
  ASSERT_TRUE(joined(1, "NetB"));
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_TRUE(net_state(0U).cooling);
  scan_add_ap("NetA", -40, 7U, false, 1U);
  advance(2500U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_calls_join, 2);
  ASSERT_LOCKING();
}

/* S55: the roam to ap(2) (one network) or NetB ap(5) (s_three, LIST), up to its JOINING. */
static void roam_until_joining(void)
{
  int guard = 0;

  while ((events_of(OWLINK_EVENT_JOINING) < 2) && (guard < 100000))
  {
    poll_after(10U);
    guard++;
  }
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  ASSERT_TRUE(s_mgr.roam_join);
}

static void test_S55_failed_roam(void)
{
  owlink_config_t cfg = roam_cfg();
  owlink_config_t list = roam_cfg();
  int joins;
  int k;
  uint32_t commit;

  /* The roam's join fails (AUTH_FAILED): FAILED names the target's network; the next join is
   * a plain retry of the network left, by SSID; neither network's cooldown count moves
   * (cooldowns on, one failure each). In rounds (cooldowns) and without them. */
  list.roam_scope = (uint8_t)OWLINK_ROAM_LIST;
  list.cooldown_ms = 600000U;
  list.cooldown_failures = 1U;
  roam_connected(&list, s_three, NULL, 3U);
  scan_add_ap("NetB", -60, 5U, false, 3U);
  fail_joins_to("NetB", OWLINK_REASON_AUTH_FAILED);
  advance(2300U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_AUTH_FAILED);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
  ASSERT_TRUE(ssid_is(status().failure_ssid, "NetB"));
  ASSERT_EQ(net_state(1U).failures, 0);
  ASSERT_FALSE(net_state(1U).cooling);
  ASSERT_EQ(status().counters.cooldowns, 0);
  ASSERT_FALSE(s_mgr.roam_join);
  fail_joins_to("NetB", OWLINK_REASON_NONE);
  run_until_join();
  check_join_ssid(2, "NetA");
  ASSERT_EQ(net_state(0U).failures, 0);
  cfg.roam_scope = (uint8_t)OWLINK_ROAM_LIST; /* ORDER without rounds */
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetB", -60, 5U, false, 3U);
  fail_joins_to("NetB", OWLINK_REASON_AUTH_FAILED);
  advance(2300U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  fail_joins_to("NetB", OWLINK_REASON_NONE);
  run_until_join();
  check_join_ssid(2, "NetA");

  /* That retry failing too: the normal rules (the next network, the cooldown count). NetA
   * fails from the roam's JOINING on (before, the connection to it would read FAILED). */
  roam_connected(&list, s_three, NULL, 3U);
  scan_add_ap("NetB", -60, 5U, false, 3U);
  fail_joins_to("NetB", OWLINK_REASON_AUTH_FAILED);
  roam_until_joining();
  fail_joins_to("NetA", OWLINK_REASON_AUTH_FAILED);
  advance(100U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  ASSERT_TRUE(ssid_is(last_event()->ssid, "NetB"));
  run_until_join();
  check_join_ssid(2, "NetA");
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  ASSERT_TRUE(net_state(0U).cooling);
  ASSERT_EQ(status().counters.cooldowns, 1);
  run_until_join();
  ASSERT_FALSE(joined(3, "NetA"));

  /* A timed-out roam join (JOIN_TIMEOUT) falls back the same way; its timeout runs from the
   * join_bssid() call, which waited 200 ms for the old association to go. */
  cfg = roam_cfg();
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  s_leaving_after_leave = true;
  roam_until_joining();
  commit = latest_event(OWLINK_EVENT_JOINING)->at;
  s_leaving_after_leave = false;
  hold_while_leaving(200U);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  poll_until_join();
  k = s_calls_join - 1;
  ASSERT_TRUE(s_join_at[k] >= commit + 200U);
  check_join_ap(k, "NetA", 2U, 11U);
  advance(s_join_at[k] + 19950U - s_clock);
  ASSERT_EQ(state(), OWLINK_STATE_JOINING);
  wait_never_zero(40U);
  advance(60U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_JOIN_TIMEOUT);
  ASSERT_EQ(last_event()->at - s_join_at[k], 20000U);
  run_until_join();
  check_join_ssid(k + 1, "NetA");

  /* The owed join waits while the link reads LEAVING, and at leave_timeout_ms (300) joins
   * anyway; the wait is never 0 meanwhile. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  s_leaving_after_leave = true;
  roam_until_joining();
  commit = latest_event(OWLINK_EVENT_JOINING)->at;
  joins = s_calls_join;
  s_leaving_after_leave = false;
  hold_while_leaving(290U);
  poll_until_join();
  ASSERT_EQ(s_calls_join, joins + 1);
  ASSERT_EQ(s_join_at[s_calls_join - 1], commit + 300U);

  /* join_bssid() returning false: leave() and FAILED with DRIVER_ERROR, then the fallback. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  roam_until_joining();
  s_join_ok = false;
  joins = s_calls_leave;
  poll_until_join();
  advance(10U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(s_calls_leave, joins + 1);
  s_join_ok = true;
  run_until_join();
  check_join_ssid(s_calls_join - 1, "NetA");

  /* The failed target is skipped by the next 5 roam scans, then chosen again; the next roam
   * scan waits out roam_scan_min_ms from the failed roam's scan. */
  cfg.roam_scan_min_ms = 3000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  roam_until_joining();
  fail_joins_to("NetA", OWLINK_REASON_AUTH_FAILED); /* the roam's join on */
  commit = s_scan_at;
  advance(100U);
  ASSERT_EQ(last_event()->id, OWLINK_EVENT_FAILED);
  fail_joins_to("NetA", OWLINK_REASON_NONE);
  run_until_join();
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  poll_until_scan();
  ASSERT_TRUE(s_scan_at >= commit + 3000U);
  for (k = 1; k < 5; k++)
  {
    poll_until_scan();
  }
  advance(100U);
  ASSERT_EQ(status().counters.roam_scans, 6);
  ASSERT_EQ(status().counters.roams, 1);
  poll_until_scan();
  advance(100U);
  ASSERT_EQ(status().counters.roams, 2);
  check_roam_event("NetA", 2U);

  /* A change of networks during the roam's JOINING: NETWORK_CHANGED, and the next failure
   * follows the normal rules on the new list (no plain retry of the network left). */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  s_leaving_after_leave = true;
  roam_until_joining();
  ASSERT_EQ(owlink_set_networks(&s_mgr, s_three, 3U), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_leaving_after_leave = false;
  advance(60U);
  ASSERT_FALSE(s_mgr.roam_join);
  ASSERT_EQ(latest_event(OWLINK_EVENT_NETWORK_CHANGED)->id, OWLINK_EVENT_NETWORK_CHANGED);
  run_until_join();
  k = s_calls_join - 1;
  check_join_ssid(k, "NetA");
  fail_and_rejoin();
  check_join_ssid(k + 1, "NetB");

  /* The link drops during a roam scan: the driver's row wins, the scan is forgotten. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2200U);
  ASSERT_TRUE(s_mgr.roam_scanning);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_LINK_LOST);
  ASSERT_FALSE(s_mgr.roam_scanning);

  /* LINK_INTERRUPTED during a roam scan, then back: the port's old scan runs on, so the next
   * roam scan's start is refused, and retried a check (1 s) later; the waits are never 0. */
  cfg.roam_scan_min_ms = 1000U;
  roam_connected(&cfg, s_one_a, NULL, 1U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2200U);
  ASSERT_TRUE(s_mgr.roam_scanning);
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_FALSE(s_mgr.roam_scanning);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  s_scan_start_ok = false;
  s_scan_poll = OWLINK_SCAN_DONE;
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  poll_until_scan(); /* asked after two weak reads: refused */
  commit = s_scan_at;
  ASSERT_FALSE(s_mgr.roam_scanning);
  wait_never_zero(900U);
  s_scan_start_ok = true;
  poll_until_scan();
  ASSERT_EQ(s_scan_at, commit + 1000U);
  ASSERT_TRUE(s_mgr.roam_scanning);

  /* NO_TRAFFIC with roaming on: the same rejoin as ever. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  advance(60U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_NO_TRAFFIC);
  ASSERT_LOCKING();
}

static void test_S55_roam_and_probes(void)
{
  owlink_config_t cfg = roam_cfg();
  uint32_t probe_at;

  /* A probe and a roam scan due at the same poll: the scan first; the probe starts at the poll
   * that reads the scan's end, never while it runs. */
  cfg.roam_rssi_dbm = 0;
  cfg.roam_scan_ms = 2000U;
  cfg.health_period_ms = 2000U;
  cfg.health_timeout_ms = 300U;
  roam_connected_on(&cfg, roam_probe_port(), s_one_a, NULL, 1U);
  s_probe_read = OWLINK_PROBE_OK;
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2100U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 3150U);
  ASSERT_EQ(s_calls_probe_start, 0);
  wait_never_zero(1000U);
  ASSERT_EQ(s_calls_probe_start, 0); /* the probe's due passed: held by the scan */
  s_scan_poll = OWLINK_SCAN_DONE;
  advance(50U);
  ASSERT_EQ(s_calls_probe_start, 1);
  ASSERT_TRUE(strstr(s_log, "scan;probe;") != NULL);

  /* A probe in flight holds a roam scan until it ends (here its timeout); the wait is never 0
   * across the held request and the held probe, the minimum already passed. */
  cfg.roam_scan_ms = 1100U;
  cfg.health_period_ms = 1000U;
  roam_connected_on(&cfg, roam_probe_port(), s_one_a, NULL, 1U);
  s_probe_read = OWLINK_PROBE_RUNNING;
  advance(1000U);
  ASSERT_EQ(s_calls_probe_start, 1);
  probe_at = s_probe_at;
  ASSERT_EQ(probe_at, 2150U);
  wait_never_zero(250U); /* asked at 2250, held by the probe until 2450 */
  ASSERT_EQ(s_calls_scan_start, 0);
  advance(100U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, probe_at + 300U);

  /* The minimum already passed, a probe in flight: the request waits for the probe (here its
   * timeout), the waits never 0. Weak reads every 300 ms: a scan at 1750; the probe at 2150
   * (900 ms timeout); asked at 2350, the minimum (500 ms) passed: held until 3050. */
  cfg = roam_cfg();
  cfg.roam_check_ms = 300U;
  cfg.roam_scan_min_ms = 500U;
  cfg.health_period_ms = 1000U;
  cfg.health_timeout_ms = 900U;
  roam_connected_on(&cfg, roam_probe_port(), s_one_a, NULL, 1U);
  s_probe_read = OWLINK_PROBE_RUNNING;
  advance(1200U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 1750U);
  ASSERT_EQ(s_probe_at, 2150U);
  wait_never_zero(650U);
  ASSERT_EQ(s_calls_scan_start, 1);
  advance(100U);
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, 3050U);
  ASSERT_LOCKING();
}

static void test_S56_roam_config(void)
{
  owlink_config_t cfg = roam_cfg();
  owlink_config_t bad;
  owlink_port_t port = pin_scan_port();
  owlink_port_t no_scan = pin_port();
  owlink_port_t no_bssid = scan_port();
  owlink_t m;
  owlink_status_t st;

  /* Off by default, and with both triggers 0 whatever the rest says. */
  ASSERT_EQ(owlink_config_defaults(&bad), OWLINK_OK);
  bad.roam_check_ms = 0U;
  bad.roam_scan_min_ms = 0U;
  bad.roam_margin_db = 255U;
  ASSERT_EQ(owlink_init(&m, &no_scan, &bad, "NetA", "pass-a"), OWLINK_OK);
  ASSERT_EQ(owlink_get_status(&m, &st), OWLINK_OK);
  ASSERT_FALSE(st.roam_on);

  /* OWLINK_ERR_CONFIG: a positive roam_rssi_dbm, roam_check_ms 0 with the weak trigger,
   * roam_scope 2, roaming with scan_timeout_ms 0 (each trigger). */
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  ASSERT_EQ(owlink_get_status(&m, &st), OWLINK_OK);
  ASSERT_TRUE(st.roam_on);
  bad = cfg;
  bad.roam_rssi_dbm = 1;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.roam_check_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  bad.roam_rssi_dbm = 0;
  bad.roam_scan_ms = 1000U;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_OK);
  bad = cfg;
  bad.roam_scope = 2U;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  bad.roam_rssi_dbm = 0; /* roaming off: the scope is checked all the same */
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  bad = cfg;
  bad.scan_timeout_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  bad.roam_rssi_dbm = 0;
  bad.roam_scan_ms = 1000U;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  bad.roam_scan_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &bad, "NetA", "pass-a"), OWLINK_OK);

  /* OWLINK_ERR_UNSUPPORTED on a port without the scan or without join_bssid, after the
   * configuration's checks and before the credentials'. */
  ASSERT_EQ(owlink_init(&m, &no_scan, &cfg, "NetA", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init(&m, &no_bssid, &cfg, "NetA", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  bad = cfg;
  bad.roam_rssi_dbm = 0;
  bad.roam_scan_ms = 1000U;
  ASSERT_EQ(owlink_init_networks(&m, &no_bssid, &bad, s_three, 3U), OWLINK_ERR_UNSUPPORTED);
  bad = cfg;
  bad.roam_rssi_dbm = 5;
  ASSERT_EQ(owlink_init(&m, &no_scan, &bad, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  ASSERT_EQ(owlink_init(&m, &no_scan, &cfg, "", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "", "pass-a"), OWLINK_ERR_SSID);
}

static void test_S57_roam_commits_retried(void)
{
  owlink_config_t cfg = roam_cfg();
  int leaves;
  int joins;

  /* The roam's JOINING commit fails: retried alone at the next due poll (no second leave()),
   * its events raised once, roams counted once, the network it left right. */
  cfg.roam_scope = (uint8_t)OWLINK_ROAM_LIST;
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetB", -60, 5U, false, 3U);
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance(2200U);
  ASSERT_TRUE(s_mgr.roam_scanning);
  s_lock_fail_after_port = true;
  s_scan_poll = OWLINK_SCAN_DONE;
  leaves = s_calls_leave;
  poll_after(50U);
  ASSERT_EQ(s_calls_leave, leaves + 1);
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  advance(200U);
  ASSERT_EQ(s_calls_leave, leaves + 1);
  ASSERT_EQ(events_of(OWLINK_EVENT_DISCONNECTED), 1);
  ASSERT_EQ(events_of(OWLINK_EVENT_JOINING), 2);
  ASSERT_EQ(status().counters.roams, 1);
  ASSERT_EQ(s_mgr.roam_from, 0);
  check_roam_event("NetB", 5U);
  check_join_ap(1, "NetB", 5U, 3U);

  /* The owed join_bssid() returns false and its FAILED commit fails: retried, one FAILED,
   * no second join. */
  roam_connected(&cfg, s_three, NULL, 3U);
  scan_add_ap("NetB", -60, 5U, false, 3U);
  roam_until_joining();
  s_join_ok = false;
  s_lock_fail_after_port = true;
  joins = s_calls_join;
  poll_until_join();
  ASSERT_TRUE(s_mgr.commit_pending);
  advance(200U);
  ASSERT_EQ(s_calls_join, joins + 1);
  ASSERT_EQ(events_of(OWLINK_EVENT_FAILED), 1);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_DRIVER_ERROR);
  s_join_ok = true;

  /* A port reading with reason ROAMING is taken as one without a reason: FAILED is
   * CONNECT_FAILED while joining and LINK_LOST after; JOINING at the join timeout is
   * JOIN_TIMEOUT; nothing is counted under ROAMING. */
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_ROAMING, 7);
  advance(60U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_CONNECT_FAILED);
  reset(NULL);
  connect_now();
  set_link(OWLINK_LINK_FAILED, OWLINK_REASON_ROAMING, 7);
  advance(60U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_LINK_LOST);
  reset(NULL);
  join_now();
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_ROAMING, 7);
  advance(20000U);
  ASSERT_EQ(last_event()->reason, OWLINK_REASON_JOIN_TIMEOUT);
  ASSERT_EQ(status().counters.failures_by_reason[OWLINK_REASON_ROAMING], 0);
  ASSERT_LOCKING();
}

static void test_C09_status_roaming(void)
{
  owlink_config_t cfg = roam_cfg();

  /* The Roaming line with roaming on: the roams and roam scans so far; none with it off. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Roaming     : 0 roams, 0 scans\n");
  scan_add_ap("NetA", -60, 2U, false, 11U);
  advance(2500U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Roaming     : 1 roams, 1 scans\n");
  reset(NULL);
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_NOT_OUT("Roaming");
  ASSERT_LOCKING();
}

static void test_C08_history_lines_roam(void)
{
  owlink_config_t cfg = roam_cfg();

  /* A roam in the history lines: DISCONNECTED with ROAMING (code 0), then JOINING naming the
   * access point it targets, with ROAMING. */
  roam_connected(&cfg, s_one_a, NULL, 1U);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 8U), OWLINK_OK);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  advance(2500U);
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT(" s ago: DISCONNECTED NetA, ROAMING (code 0)\n");
  ASSERT_OUT(" s ago: JOINING NetA (02:00:00:00:00:02), ROAMING\n");
  ASSERT_LOCKING();
}

/*=======================================================================================
 * The internet probe (S58 on)
 *=======================================================================================*/

/* The internet probe on: every second, a 300 ms timeout, 2 failures (the default); DNS for
 * example.com, or HTTP of /generate_204 from connectivity.example. */
static owlink_config_t inet_cfg(owlink_inet_t kind)
{
  owlink_config_t cfg;

  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  cfg.inet_period_ms = 1000U;
  cfg.inet_timeout_ms = 300U;
  cfg.inet_kind = (uint8_t)kind;
  cfg.inet_host = (kind == OWLINK_INET_HTTP) ? "connectivity.example" : "example.com";
  cfg.inet_path = "/generate_204";
  return cfg;
}

/* The fake port with the health probe and both internet probes. */
static owlink_port_t inet_port(void)
{
  owlink_port_t port = probe_port();

  port.dns_start = fp_dns_start;
  port.dns_read = fp_inet_read;
  port.http_start = fp_http_start;
  port.http_read = fp_inet_read;
  return port;
}

/* A fresh manager on the internet probing port, one network (the fake state as reset()
 * leaves it). */
static void reset_inet(const owlink_config_t *cfg)
{
  owlink_port_t port = inet_port();

  reset(NULL);
  ASSERT_EQ(owlink_init(&s_mgr, &port, cfg, "TestNet", "secret-pass"), OWLINK_OK);
  after_init();
}

/* Run until @p n internet probes have been started (bounded). */
static void run_until_inet(int n)
{
  int guard = 0;

  while ((s_calls_inet_start < n) && (guard < 100000))
  {
    advance(5U);
    guard++;
  }
  ASSERT_TRUE(s_calls_inet_start >= n);
}

/* Run until there have been @p n events @p id (bounded). */
static void run_until_count(owlink_event_id_t id, int n)
{
  int guard = 0;

  while ((count_events(id) < n) && (guard < 100000))
  {
    advance(5U);
    guard++;
  }
  ASSERT_TRUE(count_events(id) >= n);
}

static void test_S58_dns_probe(void)
{
  owlink_config_t cfg = inet_cfg(OWLINK_INET_DNS);
  const event_t *up;
  const event_t *down;
  uint32_t t0;
  int starts;

  /* Off by default: no probe, and the status says so. */
  reset_inet(NULL);
  connect_now();
  advance(5000U);
  ASSERT_EQ(s_calls_inet_start, 0);
  ASSERT_EQ(s_calls_inet_read, 0);
  ASSERT_FALSE(status().inet_on);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_UNKNOWN);

  /* A pass: the first probe at the first poll that reads UP after CONNECTED (entered within a
   * period of init), with the name, the station's DNS server and the timeout; INTERNET_UP with
   * raw 0 and the connection, the state OK, CONNECTED and its clock kept; the next probe a
   * period after the poll that read the result; no second INTERNET_UP. */
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  connect_now();
  ASSERT_TRUE(status().inet_on);
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  ASSERT_TRUE((t0 - 1000U) < cfg.inet_period_ms);
  ASSERT_EQ(s_calls_inet_start, 1);
  ASSERT_EQ(s_inet_at, t0 + 1U);
  ASSERT_FALSE(s_inet_http);
  ASSERT_TRUE(strcmp(s_inet_probe.host, "example.com") == 0);
  ASSERT_EQ(s_inet_probe.dns_server[0], 0);
  ASSERT_EQ(s_inet_probe.dns_server[3], 0);
  ASSERT_EQ(s_inet_probe.timeout_ms, 300U);
  up = must_first(OWLINK_EVENT_INTERNET_UP);
  ASSERT_EQ(up->at, t0 + 21U);
  ASSERT_EQ(up->raw, 0);
  ASSERT_EQ(up->reason, OWLINK_REASON_NONE);
  ASSERT_EQ(up->retry_ms, 0U);
  ASSERT_EQ(up->connection, must_first(OWLINK_EVENT_CONNECTED)->connection);
  ASSERT_TRUE(ssid_is(up->ssid, "TestNet"));
  ASSERT_FALSE(up->has_bssid);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_OK);
  ASSERT_EQ(status().inet_code, 0);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().time_in_state_ms, (uint64_t)(s_clock - t0));
  ASSERT_EQ(status().connection, up->connection);
  run_until_inet(2);
  ASSERT_EQ(s_inet_at, t0 + 1021U);
  advance(3000U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);

  /* A pass proves traffic: after a NO_TRAFFIC rejoin the escalation starts over. */
  reset_inet(&cfg);
  connect_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  run_until_count(OWLINK_EVENT_CONNECTED, 2);
  ASSERT_TRUE(s_mgr.traffic_unproven);
  ASSERT_EQ(s_mgr.restartable_failures, 1);
  s_inet_read = OWLINK_PROBE_OK;
  run_until_count(OWLINK_EVENT_INTERNET_UP, 1);
  ASSERT_FALSE(s_mgr.traffic_unproven);
  ASSERT_EQ(s_mgr.restartable_failures, 0);

  /* Failures: RCODE 3, then NODATA (-2): INTERNET_DOWN with the last code, still CONNECTED;
   * the probes go on: a timeout (-1) is one more failure, no event; then a pass: INTERNET_UP,
   * the count at 0. */
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 3;
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  ASSERT_EQ(status().counters.inet_failures, 1U);
  ASSERT_EQ(status().inet_code, 3);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_UNKNOWN);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = -2;
  run_until_inet(2);
  advance(30U);
  down = must_first(OWLINK_EVENT_INTERNET_DOWN);
  ASSERT_EQ(down->raw, -2);
  ASSERT_EQ(down->at, t0 + 1041U);
  ASSERT_EQ(down->connection, status().connection);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_DOWN);
  ASSERT_EQ(status().inet_code, -2);
  ASSERT_EQ(s_calls_leave, 0);
  s_inet_read = OWLINK_PROBE_RUNNING;
  run_until_inet(3);
  ASSERT_EQ(s_inet_at, t0 + 2041U);
  advance(320U); /* its timeout at 2341 */
  ASSERT_EQ(status().counters.inet_failures, 3U);
  ASSERT_EQ(status().inet_code, -1);
  ASSERT_EQ(s_mgr.inet_fail_count, 3);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 1);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 0;
  run_until_inet(4);
  advance(30U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 1);
  ASSERT_EQ(latest_event(OWLINK_EVENT_INTERNET_UP)->raw, 0);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_OK);
  ASSERT_EQ(s_mgr.inet_fail_count, 0);
  ASSERT_EQ(status().counters.inet_probes, 4U);
  ASSERT_EQ(status().counters.inet_skipped, 0U);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 0);

  /* A FAILED read is a failure whatever its code, 0 included. */
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = 0;
  connect_now();
  ASSERT_EQ(status().counters.inet_failures, 1U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 0);
  ASSERT_EQ(s_mgr.inet_fail_count, 1);

  /* Back in CONNECTED within a period of the last read (through RECOVERING): the first probe
   * at the first poll that reads UP, not at the old due. */
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  connect_now();
  starts = s_calls_inet_start;
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(count_events(OWLINK_EVENT_CONNECTED), 2);
  ASSERT_EQ(s_calls_inet_start, starts + 1);
  ASSERT_EQ(s_inet_at, latest_event(OWLINK_EVENT_CONNECTED)->at + 1U);
  ASSERT_TRUE((s_inet_at - must_first(OWLINK_EVENT_CONNECTED)->at) < 1000U);

  /* A start the port refuses: skipped, tried again a period later, never read. */
  reset_inet(&cfg);
  s_inet_start_ok = false;
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  advance_to(t0 + 2020U);
  ASSERT_EQ(s_calls_inet_start, 3); /* at t0 + 1, 1001, 2001 */
  ASSERT_EQ(s_inet_at, t0 + 2001U);
  ASSERT_EQ(s_calls_inet_read, 0);
  ASSERT_EQ(status().counters.inet_skipped, 3U);
  ASSERT_EQ(status().counters.inet_probes, 0U);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_UNKNOWN);

  /* Leaving CONNECTED: the probe forgotten, the count reset, the state UNKNOWN, no event (the
   * DISCONNECTED says it). Back in CONNECTED, the first probe at its first UP poll. */
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  connect_now();
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_OK);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = 3;
  run_until_inet(2);
  advance(30U);
  ASSERT_EQ(s_mgr.inet_fail_count, 1);
  s_inet_read = OWLINK_PROBE_RUNNING;
  run_until_inet(3);
  ASSERT_TRUE(s_mgr.inet_probing);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(30U);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_LINK_LOST);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_UNKNOWN);
  ASSERT_FALSE(s_mgr.inet_probing);
  ASSERT_EQ(s_mgr.inet_fail_count, 0);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);
  starts = s_calls_inet_start;
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  run_until_count(OWLINK_EVENT_CONNECTED, 2);
  run_until_inet(starts + 1);
  ASSERT_EQ(s_inet_at, latest_event(OWLINK_EVENT_CONNECTED)->at + 1U);
  ASSERT_LOCKING();
}

static void test_S59_http_probe(void)
{
  static const int32_t fails[5] = {302, 200, -1, -2, -3};
  owlink_config_t cfg = inet_cfg(OWLINK_INET_HTTP);
  uint32_t start;
  int downs;
  int ups;
  int i;

  /* http_start() gets the host, the path, the port, the DNS server and the timeout; 204
   * passes: INTERNET_UP with raw 204. */
  cfg.inet_port = 8080U;
  cfg.inet_dns_server[0] = 9U;
  cfg.inet_dns_server[3] = 7U;
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 204;
  connect_now();
  ASSERT_TRUE(s_inet_http);
  ASSERT_TRUE(strcmp(s_inet_probe.host, "connectivity.example") == 0);
  ASSERT_TRUE(strcmp(s_inet_probe.path, "/generate_204") == 0);
  ASSERT_EQ(s_inet_probe.port, 8080U);
  ASSERT_EQ(s_inet_probe.dns_server[0], 9);
  ASSERT_EQ(s_inet_probe.dns_server[3], 7);
  ASSERT_EQ(s_inet_probe.timeout_ms, 300U);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_UP)->raw, 204);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_OK);
  ASSERT_EQ(status().inet_code, 204);

  /* With one failure the limit, each failing code reads down with it: a portal's 302, a 200,
   * no answer, no address, a malformed response; a pass after each reads up. */
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_failures = 1U;
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 204;
  connect_now();
  for (i = 0; i < 5; i++)
  {
    downs = count_events(OWLINK_EVENT_INTERNET_DOWN);
    ups = count_events(OWLINK_EVENT_INTERNET_UP);
    s_inet_read = (fails[i] > 0) ? OWLINK_PROBE_OK : OWLINK_PROBE_FAILED;
    s_inet_code = fails[i];
    run_until_count(OWLINK_EVENT_INTERNET_DOWN, downs + 1);
    ASSERT_EQ(latest_event(OWLINK_EVENT_INTERNET_DOWN)->raw, fails[i]);
    ASSERT_EQ(status().inet_code, fails[i]);
    s_inet_read = OWLINK_PROBE_OK;
    s_inet_code = 204;
    run_until_count(OWLINK_EVENT_INTERNET_UP, ups + 1);
  }
  ASSERT_EQ(status().counters.inet_failures, 5U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);

  /* inet_status 200: 200 passes, 204 fails. */
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_status = 200U;
  cfg.inet_failures = 1U;
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 200;
  connect_now();
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_UP)->raw, 200);
  s_inet_code = 204;
  run_until_count(OWLINK_EVENT_INTERNET_DOWN, 1);
  ASSERT_EQ(latest_event(OWLINK_EVENT_INTERNET_DOWN)->raw, 204);

  /* A start that takes 100 ms: the timeout counts from its return. */
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_failures = 1U;
  reset_inet(&cfg);
  s_inet_start_ms = 100U;
  connect_now();
  start = s_inet_at + 100U; /* its return */
  advance_to(start + 290U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);
  advance_to(start + 310U);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_DOWN)->at, start + 300U);
  s_inet_start_ms = 0U;

  /* The port's own deadline (FAILED with -2 while it still resolves) before the core's
   * timeout: the event carries -2. A port that keeps reading RUNNING: -1 at inet_timeout_ms. */
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_failures = 1U;
  reset_inet(&cfg);
  connect_now();
  start = s_inet_at;
  advance_to(start + 250U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = -2;
  advance_to(start + 280U);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_DOWN)->raw, -2);
  ASSERT_TRUE(must_first(OWLINK_EVENT_INTERNET_DOWN)->at <= (start + 300U));
  reset_inet(&cfg);
  connect_now();
  start = s_inet_at;
  advance_to(start + 290U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);
  advance_to(start + 310U);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_DOWN)->raw, -1);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_DOWN)->at, start + 300U);
  ASSERT_LOCKING();
}

/* The scanning, BSSID-joining port with both probes. */
static owlink_port_t roam_inet_port(void)
{
  owlink_port_t port = roam_probe_port();

  port.dns_start = fp_dns_start;
  port.dns_read = fp_inet_read;
  port.http_start = fp_http_start;
  port.http_read = fp_inet_read;
  return port;
}

static void test_S60_inet_order(void)
{
  owlink_config_t cfg = inet_cfg(OWLINK_INET_DNS);
  uint32_t t0;
  uint32_t wait;
  int starts;
  int i;

  /* inet_rejoin: the limit leaves and fails with NO_TRAFFIC (no INTERNET_DOWN), counting
   * towards a radio restart; after the rejoin a pass starts the escalation over. */
  cfg.inet_rejoin = true;
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = -1;
  connect_now();
  run_until_count(OWLINK_EVENT_FAILED, 1);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_NO_TRAFFIC);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);
  ASSERT_EQ(s_mgr.restartable_failures, 1);
  ASSERT_EQ(status().counters.inet_failures, 2U);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 0;
  run_until_count(OWLINK_EVENT_INTERNET_UP, 1);
  ASSERT_EQ(s_mgr.restartable_failures, 0);
  ASSERT_FALSE(s_mgr.traffic_unproven);

  /* The link reads DOWN at the poll whose failure reaches the limit: the driver's row wins
   * (LINK_LOST), no notice, the state UNKNOWN; the failure is counted. */
  cfg = inet_cfg(OWLINK_INET_DNS);
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = 3;
  connect_now();
  ASSERT_EQ(s_mgr.inet_fail_count, 1);
  s_inet_read = OWLINK_PROBE_RUNNING;
  run_until_inet(2);
  s_inet_read = OWLINK_PROBE_FAILED;
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(30U);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_LINK_LOST);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_DOWN), 0);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_UNKNOWN);
  ASSERT_EQ(status().counters.inet_failures, 2U);

  /* A pass at a poll that reads JOINING: traffic proven, no INTERNET_UP. */
  reset_inet(&cfg);
  connect_now();
  ASSERT_EQ(owlink_report_no_traffic(&s_mgr, status().connection), OWLINK_OK);
  run_until_count(OWLINK_EVENT_CONNECTED, 2);
  starts = s_calls_inet_start;
  run_until_inet(starts + 1);
  ASSERT_TRUE(s_mgr.traffic_unproven);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 0;
  set_link(OWLINK_LINK_JOINING, OWLINK_REASON_NONE, 0);
  advance(30U);
  ASSERT_EQ(state(), OWLINK_STATE_RECOVERING);
  ASSERT_FALSE(s_mgr.traffic_unproven);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 0);

  /* With the health probe on both run, each with its own count: a health OK between two
   * internet failures doesn't stop the internet limit. */
  cfg = inet_cfg(OWLINK_INET_DNS);
  cfg.health_period_ms = 1000U;
  cfg.health_timeout_ms = 300U;
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = -1;
  s_probe_read = OWLINK_PROBE_OK;
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  run_until_count(OWLINK_EVENT_INTERNET_DOWN, 1);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_DOWN)->at, t0 + 1041U);
  ASSERT_TRUE(s_calls_probe_read >= 1); /* its OK at t0 + 1021, between the two failures */
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 0);

  /* An internet pass and a health failure read at one poll: the pass first, so the health
   * count (1 before) starts over and the failure leaves it at 1: no rejoin. */
  cfg = inet_cfg(OWLINK_INET_DNS);
  cfg.inet_period_ms = 1500U;
  cfg.inet_timeout_ms = 900U;
  cfg.inet_failures = 5U;
  cfg.health_period_ms = 1000U;
  cfg.health_timeout_ms = 900U;
  reset_inet(&cfg);
  connect_now();
  i = 0;
  while (!(s_mgr.probing && s_mgr.inet_probing && (s_mgr.probe_fail_count == 1U)) &&
         (i < 10000))
  {
    advance(10U);
    i++;
  }
  ASSERT_TRUE(s_mgr.probing && s_mgr.inet_probing);
  ASSERT_EQ(s_mgr.probe_fail_count, 1);
  s_probe_read = OWLINK_PROBE_FAILED;
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 0;
  advance(30U);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 0);
  ASSERT_EQ(s_mgr.probe_fail_count, 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 1);

  /* With roaming: while the internet probe runs every wait is above 0 and at most 20 ms. A
   * roam scan asked for (at 3150) while both probes run waits for the later of their ends
   * (the health probe's at 4850, past the internet probe's at 3951); the scan running holds
   * the internet probe due at 4951, which starts when the scan times out (7850). */
  cfg = roam_cfg();
  cfg.inet_period_ms = 1000U;
  cfg.inet_timeout_ms = 900U;
  cfg.inet_failures = 5U;
  cfg.inet_host = "example.com";
  cfg.health_period_ms = 1900U;
  cfg.health_timeout_ms = 1800U;
  cfg.health_failures = 5U;
  roam_connected_on(&cfg, roam_inet_port(), s_one_a, NULL, 1U);
  ASSERT_EQ(s_inet_at, 1151U);
  for (i = 0; i < 30; i++)
  {
    wait = owlink_poll(&s_mgr);
    ASSERT_TRUE(wait > 0U);
    ASSERT_TRUE(!s_mgr.inet_probing || (wait <= 20U));
    s_clock += wait;
  }
  s_scan_poll = OWLINK_SCAN_RUNNING;
  advance_to(3200U);
  ASSERT_TRUE(s_mgr.roam_asked);
  ASSERT_TRUE(s_mgr.probing && s_mgr.inet_probing);
  ASSERT_EQ(s_calls_scan_start, 0);
  advance_to(4840U);
  ASSERT_EQ(s_calls_scan_start, 0);
  advance_to(4860U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 4850U);
  advance_to(5000U);
  wait_never_zero(2800U); /* the internet probe due at 4951, held: no wait of 0 */
  advance_to(7840U);
  ASSERT_EQ(s_calls_inet_start, 2); /* at 1151 and 3051 */
  advance_to(7860U);
  ASSERT_EQ(s_calls_inet_start, 3);
  ASSERT_EQ(s_inet_at, 7850U);

  /* The internet probe alone in flight (3051 to 3951) when a roam scan is asked for (3150):
   * the scan at its end. The next request (5150) waits out the minimum (10800 ms, to 14751),
   * then the internet probe in flight from 14451 to 15351: every wait above 0, the scan at
   * 15351. */
  cfg = roam_cfg();
  cfg.inet_period_ms = 1000U;
  cfg.inet_timeout_ms = 900U;
  cfg.inet_failures = 50U;
  cfg.inet_host = "example.com";
  cfg.roam_scan_min_ms = 10800U;
  roam_connected_on(&cfg, roam_inet_port(), s_one_a, NULL, 1U);
  s_scan_poll = OWLINK_SCAN_FAILED;
  advance_to(3940U);
  ASSERT_TRUE(s_mgr.roam_asked);
  ASSERT_EQ(s_calls_scan_start, 0);
  advance_to(3960U);
  ASSERT_EQ(s_calls_scan_start, 1);
  ASSERT_EQ(s_scan_at, 3951U);
  advance_to(14700U);
  ASSERT_TRUE(s_mgr.roam_asked);
  ASSERT_TRUE(s_mgr.inet_probing);
  ASSERT_EQ(s_calls_scan_start, 1);
  wait_never_zero(640U);
  ASSERT_EQ(s_calls_scan_start, 1);
  advance_to(15360U);
  ASSERT_EQ(s_calls_scan_start, 2);
  ASSERT_EQ(s_scan_at, 15351U);

  /* Right after a roam (scanned at 3150, CONNECTED again by 3400): the first probe at the
   * first poll that reads UP after the new CONNECTED; the state, unknown from the roam's
   * JOINING, reads up again with a second INTERNET_UP. */
  cfg = roam_cfg();
  cfg.inet_period_ms = 1000U;
  cfg.inet_timeout_ms = 300U;
  cfg.inet_host = "example.com";
  roam_connected_on(&cfg, roam_inet_port(), s_one_a, NULL, 1U);
  s_inet_read = OWLINK_PROBE_OK;
  advance(500U);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_OK);
  scan_add_ap("NetA", -60, 2U, false, 11U);
  advance_to(3400U);
  ASSERT_EQ(status().counters.roams, 1U);
  ASSERT_EQ(count_events(OWLINK_EVENT_CONNECTED), 2);
  ASSERT_EQ(s_inet_at, latest_event(OWLINK_EVENT_CONNECTED)->at + 1U);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 2);
  ASSERT_TRUE(latest_event(OWLINK_EVENT_INTERNET_UP) > latest_event(OWLINK_EVENT_CONNECTED));
  ASSERT_LOCKING();
}

static void test_S61_inet_config(void)
{
  static const char long_label[] =
      "a23456789012345678901234567890123456789012345678901234567890123"; /* 63 */
  char name[260];
  char path[140];
  owlink_port_t port = inet_port();
  owlink_port_t plain = fake_port();
  owlink_port_t dns_only = fake_port();
  owlink_config_t cfg;
  owlink_t m;
  size_t i;

  /* Off by default, on any port; inet_kind is checked even then. */
  ASSERT_EQ(owlink_config_defaults(&cfg), OWLINK_OK);
  ASSERT_EQ(cfg.inet_period_ms, 0U);
  ASSERT_EQ(cfg.inet_kind, OWLINK_INET_DNS);
  ASSERT_TRUE(cfg.inet_host == NULL);
  ASSERT_TRUE(cfg.inet_path == NULL);
  ASSERT_EQ(cfg.inet_port, 80U);
  ASSERT_EQ(cfg.inet_status, 204U);
  ASSERT_EQ(cfg.inet_dns_server[0] | cfg.inet_dns_server[1] | cfg.inet_dns_server[2] |
                cfg.inet_dns_server[3],
            0);
  ASSERT_EQ(cfg.inet_timeout_ms, 5000U);
  ASSERT_EQ(cfg.inet_failures, 2U);
  ASSERT_FALSE(cfg.inet_rejoin);
  ASSERT_EQ(owlink_init(&m, &plain, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_kind = 2U;
  ASSERT_EQ(owlink_init(&m, &plain, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);

  /* DNS on: the name rules at their edges; a dotted IPv4 isn't a name to resolve, but "1234"
   * and "010.0.0.1" are names. */
  cfg = inet_cfg(OWLINK_INET_DNS);
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_host = NULL;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "1.2.3.4";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "1234";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_host = "010.0.0.1";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_host = "a..b";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "-a.b";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "a-.b";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "a-b.c-d";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_host = "a_b.com";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = "example.com.";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_host = long_label;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  (void)snprintf(name, sizeof(name), "%sx", long_label); /* a 64-byte label */
  cfg.inet_host = name;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  /* 253 bytes: three 63-byte labels and a 61-byte one, joined; 254 is too long. */
  (void)snprintf(name, sizeof(name), "%s.%s.%s.%.61s", long_label, long_label, long_label,
                 long_label);
  ASSERT_EQ(strlen(name), 253U);
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  (void)snprintf(name, sizeof(name), "%s.%s.%s.%.62s", long_label, long_label, long_label,
                 long_label);
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  /* The timeout below the period, at least one failure; DNS ignores the HTTP fields. */
  cfg = inet_cfg(OWLINK_INET_DNS);
  cfg.inet_timeout_ms = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_timeout_ms = cfg.inet_period_ms;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_timeout_ms = cfg.inet_period_ms - 1U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_failures = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = inet_cfg(OWLINK_INET_DNS);
  cfg.inet_path = NULL;
  cfg.inet_port = 0U;
  cfg.inet_status = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);

  /* HTTP on: a dotted IPv4 too; the path, the port and the status at their edges. */
  cfg = inet_cfg(OWLINK_INET_HTTP);
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_host = "1.2.3.4";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_host = "010.0.0.1";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_path = NULL;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_path = "generate_204";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_path = "/a b";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_path = "/a#b";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_path = "/a\x7f";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_path = "/";
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  path[0] = '/';
  for (i = 1U; i < 128U; i++)
  {
    path[i] = 'p';
  }
  path[128] = '\0';
  cfg.inet_path = path;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  path[128] = 'p';
  path[129] = '\0';
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_port = 0U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_status = 99U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);
  cfg.inet_status = 100U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_status = 599U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg.inet_status = 600U;
  ASSERT_EQ(owlink_init(&m, &port, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);

  /* A port without the kind: OWLINK_ERR_UNSUPPORTED, after the configuration's check and
   * before the network's. */
  dns_only.dns_start = fp_dns_start;
  dns_only.dns_read = fp_inet_read;
  cfg = inet_cfg(OWLINK_INET_DNS);
  ASSERT_EQ(owlink_init(&m, &plain, &cfg, "NetA", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init(&m, &dns_only, &cfg, "NetA", "pass-a"), OWLINK_OK);
  cfg = inet_cfg(OWLINK_INET_HTTP);
  ASSERT_EQ(owlink_init(&m, &dns_only, &cfg, "NetA", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  ASSERT_EQ(owlink_init(&m, &dns_only, &cfg, "", "pass-a"), OWLINK_ERR_UNSUPPORTED);
  cfg.inet_status = 600U;
  ASSERT_EQ(owlink_init(&m, &dns_only, &cfg, "NetA", "pass-a"), OWLINK_ERR_CONFIG);

  /* Half a pair: OWLINK_ERR_PORT, the probe on or off. */
  dns_only.dns_read = NULL;
  ASSERT_EQ(owlink_init(&m, &dns_only, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);
  dns_only = fake_port();
  dns_only.http_read = fp_inet_read;
  ASSERT_EQ(owlink_init(&m, &dns_only, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);
  dns_only = fake_port();
  dns_only.dns_start = fp_dns_start;
  ASSERT_EQ(owlink_init(&m, &dns_only, NULL, "NetA", "pass-a"), OWLINK_ERR_PORT);
}

static void test_S62_inet_commits(void)
{
  owlink_config_t cfg = inet_cfg(OWLINK_INET_DNS);
  owlink_history_entry_t entry;
  owlink_status_t st;
  uint32_t t0;
  uint32_t conn;
  uint32_t wait;
  int leaves;

  /* A notice's commit failing: retried alone at the next due poll, raised once there, the
   * state, its clock and the connection unchanged, numbered and kept in the history. */
  reset_inet(&cfg);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 8U), OWLINK_OK);
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  conn = status().connection;
  s_inet_read = OWLINK_PROBE_OK;
  wait = owlink_poll(&s_mgr); /* not due: the wait left */
  s_clock += wait;
  fail_take_at(3); /* the poll's take, the traffic report's, then the notice's */
  wait = owlink_poll(&s_mgr);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 0);
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_EQ(s_mgr.pending_id, OWLINK_EVENT_INTERNET_UP);
  ASSERT_EQ(wait, s_mgr.cfg.poll_period_ms);
  ASSERT_EQ(status().inet_state, OWLINK_INTERNET_UNKNOWN);
  s_clock += wait;
  (void)owlink_poll(&s_mgr);
  ASSERT_FALSE(s_mgr.commit_pending);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 1);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_UP)->at, s_clock);
  ASSERT_EQ(must_first(OWLINK_EVENT_INTERNET_UP)->connection, conn);
  st = status();
  ASSERT_EQ(st.state, OWLINK_STATE_CONNECTED);
  ASSERT_EQ(st.inet_state, OWLINK_INTERNET_OK);
  ASSERT_EQ(st.connection, conn);
  ASSERT_EQ(st.time_in_state_ms, (uint64_t)(s_clock - t0));
  ASSERT_EQ(owlink_get_history(&s_mgr, st.counters.events - 1U, &entry), OWLINK_OK);
  ASSERT_EQ(entry.id, OWLINK_EVENT_INTERNET_UP);
  ASSERT_EQ(entry.number, st.counters.events);
  ASSERT_EQ(entry.connection, conn);
  ASSERT_EQ(count_events(OWLINK_EVENT_DISCONNECTED), 0);
  ASSERT_EQ(s_calls_leave, 0);

  /* A notice whose take fails ends the step: the health probe due at the same poll (t0 +
   * 1000) starts only at the poll after the retry. */
  cfg.inet_timeout_ms = 999U;
  cfg.health_period_ms = 1000U;
  cfg.health_timeout_ms = 300U;
  reset_inet(&cfg);
  connect_now();
  t0 = must_first(OWLINK_EVENT_CONNECTED)->at;
  advance_to(t0 + 990U);
  ASSERT_EQ(s_calls_probe_start, 0);
  s_inet_read = OWLINK_PROBE_OK;
  s_clock = t0 + 1000U;
  fail_take_at(3);
  wait = owlink_poll(&s_mgr);
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_EQ(s_calls_probe_start, 0);
  s_clock += wait;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 1);
  ASSERT_EQ(s_calls_probe_start, 0);
  wait = owlink_poll(&s_mgr);
  s_clock += wait;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(s_calls_probe_start, 1);
  cfg = inet_cfg(OWLINK_INET_DNS);

  /* A join() that couldn't start with its JOINING commit failing (retried, then FAILED), a
   * later connection, then a notice whose take fails: its retry raises the notice and nothing
   * else (no leave(), no DRIVER_ERROR). */
  reset_inet(&cfg);
  s_join_ok = false;
  s_lock_fail_after_port = true;
  join_now();
  run_until_count(OWLINK_EVENT_FAILED, 1);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(count_events(OWLINK_EVENT_JOINING), 1);
  s_join_ok = true;
  run_until_count(OWLINK_EVENT_JOINING, 2);
  set_link(OWLINK_LINK_UP, OWLINK_REASON_NONE, 0);
  run_until_count(OWLINK_EVENT_CONNECTED, 1);
  leaves = s_calls_leave;
  s_inet_read = OWLINK_PROBE_OK;
  run_until_inet(1);
  wait = owlink_poll(&s_mgr);
  s_clock += wait;
  fail_take_at(3);
  wait = owlink_poll(&s_mgr);
  ASSERT_TRUE(s_mgr.commit_pending);
  s_clock += wait;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(count_events(OWLINK_EVENT_INTERNET_UP), 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  ASSERT_EQ(s_calls_leave, leaves);
  ASSERT_EQ(state(), OWLINK_STATE_CONNECTED);

  /* A join() that couldn't start with its JOINING commit failing twice in a row: at the third
   * due poll JOINING, then leave() and FAILED DRIVER_ERROR exactly once. */
  reset_inet(&cfg);
  s_join_ok = false;
  ASSERT_EQ(owlink_start(&s_mgr), OWLINK_OK);
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  s_lock_fail_after_port = true; /* the take after join(): JOINING's commit */
  while ((s_calls_join == 0) && (s_clock < 3000U))
  {
    wait = owlink_poll(&s_mgr);
    s_clock += (wait == 0U) ? 1U : wait;
  }
  ASSERT_EQ(s_calls_join, 1);
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_TRUE(s_mgr.pending_then_driver_error);
  fail_take_at(1); /* the retry's take */
  wait = owlink_poll(&s_mgr);
  ASSERT_TRUE(s_mgr.commit_pending);
  ASSERT_TRUE(s_mgr.pending_then_driver_error);
  ASSERT_EQ(count_events(OWLINK_EVENT_JOINING), 0);
  s_clock += wait;
  leaves = s_calls_leave;
  (void)owlink_poll(&s_mgr);
  ASSERT_FALSE(s_mgr.commit_pending);
  ASSERT_FALSE(s_mgr.pending_then_driver_error);
  ASSERT_EQ(count_events(OWLINK_EVENT_JOINING), 1);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);
  ASSERT_EQ(latest_event(OWLINK_EVENT_FAILED)->reason, OWLINK_REASON_DRIVER_ERROR);
  ASSERT_EQ(s_calls_leave, leaves + 1);
  advance(100U);
  ASSERT_EQ(count_events(OWLINK_EVENT_FAILED), 1);

  /* The counters and the code are stored at the poller's next good take after the read; a
   * failed take leaves them unsaved; the code stays after two more takes. */
  cfg.inet_failures = 5U;
  reset_inet(&cfg);
  connect_now();
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 3;
  wait = owlink_poll(&s_mgr);
  s_clock += wait;
  (void)owlink_poll(&s_mgr); /* reads the failure, after this poll's takes */
  ASSERT_EQ(s_mgr.inet_failures_unsaved, 1U);
  ASSERT_EQ(status().counters.inet_failures, 0U);
  ASSERT_EQ(status().inet_code, 0);
  fail_take_at(1);
  s_clock += 50U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(status().counters.inet_failures, 0U);
  ASSERT_EQ(status().inet_code, 0);
  ASSERT_TRUE(s_mgr.has_inet_code_unsaved);
  s_clock += 50U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(status().counters.inet_failures, 1U);
  ASSERT_EQ(status().inet_code, 3);
  ASSERT_FALSE(s_mgr.has_inet_code_unsaved);
  s_clock += 50U;
  (void)owlink_poll(&s_mgr);
  s_clock += 50U;
  (void)owlink_poll(&s_mgr);
  ASSERT_EQ(status().inet_code, 3);
  ASSERT_EQ(status().counters.inet_failures, 1U);
  ASSERT_EQ(status().counters.lock_failures, 1U);
}

/* A DNS reply, from the header: example.com's A record 93.184.216.34 by a pointer to the
 * question (compression). */
static const uint8_t s_dns_reply[] = {
    0x12U, 0x34U, 0x81U, 0x80U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U,
    7U,    'e',   'x',   'a',   'm',   'p',   'l',   'e',   3U,    'c',   'o',   'm',
    0U,    0x00U, 0x01U, 0x00U, 0x01U, 0xC0U, 0x0CU, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U,
    0x00U, 0x0EU, 0x10U, 0x00U, 0x04U, 93U,   184U,  216U,  34U};

static void test_M14_dns_bytes(void)
{
  static const uint8_t query[] = {0x12U, 0x34U, 0x01U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U,
                                  0x00U, 0x00U, 0x00U, 0x00U, 7U,    'e',   'x',   'a',
                                  'm',   'p',   'l',   'e',   3U,    'c',   'o',   'm',
                                  0U,    0x00U, 0x01U, 0x00U, 0x01U};
  /* www.example.com (asked in capitals): a CNAME to example.com, then its A record. */
  static const uint8_t cname[] = {
      0x00U, 0x07U, 0x81U, 0x80U, 0x00U, 0x01U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U,
      3U,    'W',   'W',   'W',   7U,    'e',   'x',   'a',   'm',   'p',   'l',   'e',
      3U,    'c',   'o',   'm',   0U,    0x00U, 0x01U, 0x00U, 0x01U, 0xC0U, 0x0CU, 0x00U,
      0x05U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x3CU, 0x00U, 0x02U, 0xC0U, 0x10U, 0xC0U,
      0x10U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x3CU, 0x00U, 0x04U, 10U,
      0U,    0U,    7U};
  uint8_t packet[OWLINK_DNS_REPLY_MAX];
  uint8_t out[OWLINK_DNS_QUERY_MAX + 1U];
  char name[260];
  owlink_dns_answer_t ans;
  size_t n = sizeof(s_dns_reply);
  size_t i;

  /* The query's bytes; too small a buffer, or an invalid name: 0. The longest name fits the
   * longest query exactly. */
  ASSERT_EQ(owlink_dns_query_build(out, sizeof(out), 0x1234U, "example.com"), sizeof(query));
  ASSERT_TRUE(memcmp(out, query, sizeof(query)) == 0);
  ASSERT_EQ(owlink_dns_query_build(out, sizeof(query) - 1U, 0x1234U, "example.com"), 0U);
  ASSERT_EQ(owlink_dns_query_build(out, sizeof(out), 1U, "a..b"), 0U);
  ASSERT_EQ(owlink_dns_query_build(out, sizeof(out), 1U, NULL), 0U);
  for (i = 0U; i < 253U; i++)
  {
    name[i] = ((i % 64U) == 63U) ? '.' : 'a';
  }
  name[253] = '\0';
  ASSERT_EQ(owlink_dns_query_build(out, OWLINK_DNS_QUERY_MAX, 1U, name), OWLINK_DNS_QUERY_MAX);
  ASSERT_EQ(owlink_dns_query_build(out, OWLINK_DNS_QUERY_MAX - 1U, 1U, name), 0U);
  name[253] = 'a';
  name[254] = '\0';
  ASSERT_EQ(owlink_dns_query_build(out, sizeof(out), 1U, name), 0U);

  /* An answer by a pointer; the question matched case-insensitively; a CNAME chain before
   * the A record. */
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1234U, "example.com", &ans),
            OWLINK_DNS_ANSWER);
  ASSERT_EQ(ans.rcode, 0);
  ASSERT_TRUE(ans.has_addr);
  ASSERT_EQ(ans.addr[0], 93);
  ASSERT_EQ(ans.addr[3], 34);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1234U, "EXAMPLE.Com", &ans),
            OWLINK_DNS_ANSWER);
  ASSERT_EQ(owlink_dns_answer_parse(cname, sizeof(cname), 7U, "www.example.com", &ans),
            OWLINK_DNS_ANSWER);
  ASSERT_TRUE(ans.has_addr);
  ASSERT_EQ(ans.addr[0], 10);
  ASSERT_EQ(ans.addr[3], 7);

  /* NODATA (no answers), NXDOMAIN (RCODE 3), an AAAA record only: no address. */
  memcpy(packet, s_dns_reply, n);
  packet[7] = 0U;
  ASSERT_EQ(owlink_dns_answer_parse(packet, 29U, 0x1234U, "example.com", &ans),
            OWLINK_DNS_ANSWER);
  ASSERT_FALSE(ans.has_addr);
  ASSERT_EQ(ans.rcode, 0);
  packet[3] = 0x83U;
  ASSERT_EQ(owlink_dns_answer_parse(packet, 29U, 0x1234U, "example.com", &ans),
            OWLINK_DNS_ANSWER);
  ASSERT_EQ(ans.rcode, 3);
  ASSERT_FALSE(ans.has_addr);
  memcpy(packet, s_dns_reply, n);
  packet[32] = 28U; /* AAAA */
  ASSERT_EQ(owlink_dns_answer_parse(packet, n, 0x1234U, "example.com", &ans),
            OWLINK_DNS_ANSWER);
  ASSERT_FALSE(ans.has_addr);

  /* Ours, cut short before the A record's end (each cut in a buffer of its own size, for the
   * sanitizers), or a reserved label type: MALFORMED. */
  for (i = 29U; i < n; i++)
  {
    uint8_t *cut = (uint8_t *)malloc(i);

    ASSERT_TRUE(cut != NULL);
    if (cut != NULL)
    {
      memcpy(cut, s_dns_reply, i);
      ASSERT_EQ(owlink_dns_answer_parse(cut, i, 0x1234U, "example.com", &ans),
                OWLINK_DNS_MALFORMED);
      free(cut);
    }
  }
  /* A label of type 0x40 (reserved) of 64 bytes, then a zero and an A record: still
   * MALFORMED, never read as a label. */
  memcpy(packet, s_dns_reply, 29U);
  packet[29] = 0x40U;
  memset(&packet[30], 'a', 64U);
  packet[94] = 0U;
  memcpy(&packet[95], &s_dns_reply[31], 14U);
  ASSERT_EQ(owlink_dns_answer_parse(packet, 109U, 0x1234U, "example.com", &ans),
            OWLINK_DNS_MALFORMED);
  /* RCODE 9 (all four bits). */
  memcpy(packet, s_dns_reply, n);
  packet[3] = 0x89U;
  ASSERT_EQ(owlink_dns_answer_parse(packet, n, 0x1234U, "example.com", &ans), OWLINK_DNS_ANSWER);
  ASSERT_EQ(ans.rcode, 9);
  memcpy(packet, s_dns_reply, n);
  packet[29] = 0x80U;
  ASSERT_EQ(owlink_dns_answer_parse(packet, n, 0x1234U, "example.com", &ans),
            OWLINK_DNS_MALFORMED);

  /* Not ours: another id, another question, QR clear, no question, a question for AAAA, cut
   * inside the header or the question: FOREIGN. */
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1235U, "example.com", &ans),
            OWLINK_DNS_FOREIGN);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1234U, "example.org", &ans),
            OWLINK_DNS_FOREIGN);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1234U, "example.co", &ans),
            OWLINK_DNS_FOREIGN);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1234U, "example.com.au", &ans),
            OWLINK_DNS_FOREIGN);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, n, 0x1234U, "www.example.com", &ans),
            OWLINK_DNS_FOREIGN);
  memcpy(packet, s_dns_reply, n);
  packet[2] = 0x01U;
  ASSERT_EQ(owlink_dns_answer_parse(packet, n, 0x1234U, "example.com", &ans),
            OWLINK_DNS_FOREIGN);
  memcpy(packet, s_dns_reply, n);
  packet[5] = 0U;
  ASSERT_EQ(owlink_dns_answer_parse(packet, n, 0x1234U, "example.com", &ans),
            OWLINK_DNS_FOREIGN);
  memcpy(packet, s_dns_reply, n);
  packet[26] = 28U; /* the question is for AAAA */
  ASSERT_EQ(owlink_dns_answer_parse(packet, n, 0x1234U, "example.com", &ans),
            OWLINK_DNS_FOREIGN);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, 11U, 0x1234U, "example.com", &ans),
            OWLINK_DNS_FOREIGN);
  ASSERT_EQ(owlink_dns_answer_parse(s_dns_reply, 20U, 0x1234U, "example.com", &ans),
            OWLINK_DNS_FOREIGN);
}

static void test_M15_http_bytes(void)
{
  static const char want[] = "GET /generate_204 HTTP/1.1\r\nHost: example.com\r\n"
                             "Connection: close\r\nUser-Agent: OpenWiFiLink\r\n\r\n";
  static const char want_port[] = "GET / HTTP/1.1\r\nHost: 10.0.0.1:8080\r\n"
                                  "Connection: close\r\nUser-Agent: OpenWiFiLink\r\n\r\n";
  char out[OWLINK_HTTP_REQUEST_MAX + 1U];
  char host[260];
  char path[140];
  uint8_t ip[4];
  int32_t status = 0;
  size_t i;

  /* The request's bytes, ":port" unless 80; the longest at exactly 457 bytes. */
  ASSERT_EQ(owlink_http_request_build(out, sizeof(out), "example.com", 80U, "/generate_204"),
            sizeof(want) - 1U);
  ASSERT_TRUE(memcmp(out, want, sizeof(want) - 1U) == 0);
  ASSERT_EQ(owlink_http_request_build(out, sizeof(out), "10.0.0.1", 8080U, "/"),
            sizeof(want_port) - 1U);
  ASSERT_TRUE(memcmp(out, want_port, sizeof(want_port) - 1U) == 0);
  for (i = 0U; i < 253U; i++)
  {
    host[i] = ((i % 64U) == 63U) ? '.' : 'h';
  }
  host[253] = '\0';
  path[0] = '/';
  for (i = 1U; i < 128U; i++)
  {
    path[i] = 'p';
  }
  path[128] = '\0';
  ASSERT_EQ(owlink_http_request_build(out, OWLINK_HTTP_REQUEST_MAX, host, 65535U, path),
            OWLINK_HTTP_REQUEST_MAX);
  ASSERT_EQ(owlink_http_request_build(out, OWLINK_HTTP_REQUEST_MAX - 1U, host, 65535U, path),
            0U);

  /* Status lines: whole, decided at 13 bytes and not before; a malformed line as soon as a
   * byte is wrong; a code outside 100 to 599. */
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 204 No Content\r\n", 25U,
                                       &status));
  ASSERT_EQ(status, 204);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.0 302\r\n", 13U, &status));
  ASSERT_EQ(status, 302);
  status = 0;
  ASSERT_FALSE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 204", 12U, &status));
  ASSERT_FALSE(owlink_http_status_parse((const uint8_t *)"HTTP/", 5U, &status));
  ASSERT_FALSE(owlink_http_status_parse((const uint8_t *)"", 0U, &status));
  ASSERT_EQ(status, 0);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"<html>", 1U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/2 200 ", 6U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 2O4 ", 13U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1  204", 13U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 204X", 13U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 099 ", 13U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 600 ", 13U, &status));
  ASSERT_EQ(status, -3);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 599 ", 13U, &status));
  ASSERT_EQ(status, 599);
  ASSERT_TRUE(owlink_http_status_parse((const uint8_t *)"HTTP/1.1 100\r", 13U, &status));
  ASSERT_EQ(status, 100);

  /* A strict dotted IPv4: four parts of 0 to 255, no sign, no leading zero, nothing else. */
  ASSERT_TRUE(owlink_inet_ipv4_parse("1.2.3.4", ip));
  ASSERT_EQ(ip[0], 1);
  ASSERT_EQ(ip[3], 4);
  ASSERT_TRUE(owlink_inet_ipv4_parse("255.255.255.255", ip));
  ASSERT_EQ(ip[2], 255);
  ASSERT_TRUE(owlink_inet_ipv4_parse("0.0.0.0", NULL));
  ASSERT_FALSE(owlink_inet_ipv4_parse("256.1.1.1", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1.2.3", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1.2.3.4.5", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("01.2.3.4", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1.2.3.04", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1.2.3.4 ", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("+1.2.3.4", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1..3.4", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1.2.3.1000", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("1234", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse("", ip));
  ASSERT_FALSE(owlink_inet_ipv4_parse(NULL, ip));
}

static void test_C10_status_internet(void)
{
  static const int32_t codes[4] = {302, -1, -2, -3};
  static const char *const words[4] = {"down (HTTP 302)", "down (HTTP no answer)",
                                       "down (HTTP no address)", "down (HTTP bad response)"};
  owlink_config_t cfg = inet_cfg(OWLINK_INET_DNS);
  char want[96];
  int i;

  /* The Internet line with the probe on: unknown before a result, then OK or down with the
   * latest result's kind and code; unknown again outside CONNECTED; none with it off. */
  reset_inet(&cfg);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Internet    : unknown, 0 probes, 0 failed, 0 skipped\n");
  s_inet_read = OWLINK_PROBE_OK;
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Internet    : OK (DNS 0), 1 probes, 0 failed, 0 skipped\n");
  cfg.inet_failures = 1U;
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 3;
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Internet    : down (DNS 3), 1 probes, 1 failed, 0 skipped\n");
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = -2;
  run_until_inet(2);
  advance(30U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Internet    : down (DNS no address), 2 probes, 2 failed, 0 skipped\n");
  s_inet_start_ok = false;
  run_until_inet(3);
  advance(10U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT(", 2 probes, 2 failed, 1 skipped\n");
  cfg = inet_cfg(OWLINK_INET_HTTP);
  cfg.inet_failures = 1U;
  for (i = 0; i < 4; i++)
  {
    reset_inet(&cfg);
    s_inet_read = (codes[i] > 0) ? OWLINK_PROBE_OK : OWLINK_PROBE_FAILED;
    s_inet_code = codes[i];
    connect_now();
    (void)snprintf(want, sizeof(want), "Internet    : %s, 1 probes, 1 failed, 0 skipped\n",
                   words[i]);
    ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
    ASSERT_OUT(want);
  }
  reset_inet(&cfg);
  s_inet_read = OWLINK_PROBE_OK;
  s_inet_code = 204;
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Internet    : OK (HTTP 204), 1 probes, 0 failed, 0 skipped\n");
  set_link(OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  advance(30U);
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT("Internet    : unknown, 1 probes, 0 failed, 0 skipped\n");
  reset(NULL);
  connect_now();
  ASSERT_EQ(status_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_NOT_OUT("Internet");
  ASSERT_LOCKING();
}

static void test_C08_history_lines_internet(void)
{
  owlink_config_t cfg = inet_cfg(OWLINK_INET_DNS);

  /* The notices in the history lines: the event, the network and the probe's code. */
  reset_inet(&cfg);
  ASSERT_EQ(owlink_set_history(&s_mgr, s_hist, 8U), OWLINK_OK);
  s_inet_read = OWLINK_PROBE_OK;
  connect_now();
  s_inet_read = OWLINK_PROBE_FAILED;
  s_inet_code = -2;
  run_until_count(OWLINK_EVENT_INTERNET_DOWN, 1);
  ASSERT_EQ(history_lines(&s_mgr, collect_line), OWLINK_OK);
  ASSERT_OUT(" s ago: INTERNET_UP TestNet, code 0\n");
  ASSERT_OUT(" s ago: INTERNET_DOWN TestNet, code -2\n");
  ASSERT_LOCKING();
}

int main(void)
{
  printf("OpenWiFiLink host tests\n");
  RUN(test_S01_start_and_connect);
  RUN(test_S02_interface_off_at_start);
  RUN(test_S03_join_cannot_start);
  RUN(test_S04_join_failure_with_reason);
  RUN(test_S05_drop_before_join_finished);
  RUN(test_S06_join_timeouts);
  RUN(test_S07_interface_off_while_joining);
  RUN(test_S08_driver_rejoin);
  RUN(test_S09_address_lost);
  RUN(test_S10_recovery_timeout);
  RUN(test_S11_drops_while_connected);
  RUN(test_S12_backoff_progression);
  RUN(test_S13_jitter_bounds);
  RUN(test_S14_escalation);
  RUN(test_S15_no_escalation);
  RUN(test_S16_backoff_ends_with_interface_off);
  RUN(test_S17_requests);
  RUN(test_S18_poll_rate);
  RUN(test_S19_clock_wrap);
  RUN(test_S20_init_and_config);
  RUN(test_S21_lock_and_callback_order);
  RUN(test_S22_own_leave_not_a_failure);
  RUN(test_S23_long_states);
  RUN(test_S24_events);
  RUN(test_S25_disconnected);
  RUN(test_S26_stop_starts_over);
  RUN(test_S27_no_traffic_report);
  RUN(test_S28_escalation_by_no_traffic);
  RUN(test_S29_several_networks);
  RUN(test_S30_network_change);
  RUN(test_S31_join_waits_for_leaving);
  RUN(test_S32_failing_lock);
  RUN(test_S33_result_codes);
  RUN(test_S34_port_without_open_networks);
  RUN(test_S35_blocking_take);
  RUN(test_S36_choose_by_scan);
  RUN(test_S37_rounds);
  RUN(test_S38_no_scan);
  RUN(test_S39_scan_config_and_view);
  RUN(test_S40_scan_commits_retried);
  RUN(test_S41_health_probes);
  RUN(test_S42_health_rejoins);
  RUN(test_S43_health_config_and_wait);
  RUN(test_S44_bssid_pin);
  RUN(test_S45_scan_chosen_ap);
  RUN(test_M01_esp_reasons);
  RUN(test_M02_esp_record);
  RUN(test_M03_arduino_esp32_one_time_retry);
  RUN(test_M04_cyw43_codes);
  RUN(test_M05_cyw43_join_tracker);
  RUN(test_M06_uno_r4_status);
  RUN(test_M07_esp_events_of_another_network);
  RUN(test_M08_cyw43_address_until_dhcp_confirms);
  RUN(test_M09_esp_leave_pending);
  RUN(test_M10_scan_buffer);
  RUN(test_M11_cyw43_scan_stale);
  RUN(test_M16_cyw43_scan_channel);
  RUN(test_M12_icmp_echo);
  RUN(test_M13_uno_r4_probe);
  RUN(test_C01_status_connected);
  RUN(test_C02_status_backoff);
  RUN(test_C03_status_failure_without_hint);
  RUN(test_C04_status_null_arguments);
  RUN(test_C05_status_several_networks);
  RUN(test_C06_status_health);
  RUN(test_S46_cooldown);
  RUN(test_S47_cooldown_config_and_view);
  RUN(test_S48_cooldown_commits_retried);
  RUN(test_S49_cooldown_slots);
  RUN(test_S50_history);
  RUN(test_S51_history_config);
  RUN(test_S52_weak_signal_roam);
  RUN(test_S53_periodic_roam);
  RUN(test_S54_roam_scope);
  RUN(test_S55_failed_roam);
  RUN(test_S55_roam_and_probes);
  RUN(test_S56_roam_config);
  RUN(test_S57_roam_commits_retried);
  RUN(test_C09_status_roaming);
  RUN(test_C08_history_lines_roam);
  RUN(test_C07_status_bssid);
  RUN(test_C08_history_lines);
  RUN(test_S58_dns_probe);
  RUN(test_S59_http_probe);
  RUN(test_S60_inet_order);
  RUN(test_S61_inet_config);
  RUN(test_S62_inet_commits);
  RUN(test_M14_dns_bytes);
  RUN(test_M15_http_bytes);
  RUN(test_C10_status_internet);
  RUN(test_C08_history_lines_internet);
  printf("%d tests, %d asserts, %d failures\n", s_tests_run, s_asserts, s_tests_fail);
  return (s_tests_fail == 0) ? 0 : 1;
}
