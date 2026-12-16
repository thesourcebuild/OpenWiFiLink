/**
 * @file test_wifi_conn_mgr.c
 * @brief Host tests for wifi_conn_mgr: every row of ../SCENARIOS.md, named by its ID.
 *
 * The core runs against a fake port: a scripted link, a fake clock and a scripted random
 * value. The fake port counts its calls, logs their order with the callbacks, and flags any
 * port call or callback made while the manager holds its lock (S21). The status lines are
 * collected through their callback. Build: see ../README.md.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "wifi_conn_mgr.h"
#include "wifi_conn_mgr_map.h"
#include "wifi_conn_mgr_status.h"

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
  wifi_conn_mgr_event_id_t id;
  wifi_conn_mgr_reason_t reason;
  int32_t raw;
  uint32_t retry_ms;
  uint32_t at; /* the fake clock when it came */
} event_t;

#define MAX_EVENTS 512

static wifi_conn_mgr_t s_mgr;
static uint32_t s_clock;
static wifi_conn_mgr_link_status_t s_link;
static bool s_join_ok;
static uint32_t s_rand;
static bool s_locked;
static int s_lock_errors;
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
  (void)ssid;
  (void)password;
  port_call();
  s_calls_join++;
  log_add("join;");
  return s_join_ok;
}

static void fp_leave(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_leave++;
  log_add("leave;");
}

static void fp_link_status(void *ctx, wifi_conn_mgr_link_status_t *out)
{
  (void)ctx;
  port_call();
  s_calls_link++;
  *out = s_link;
}

static void fp_radio_restart(void *ctx)
{
  (void)ctx;
  port_call();
  s_calls_restart++;
  log_add("restart;");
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

static void fp_lock(void *ctx)
{
  (void)ctx;
  if (s_locked)
  {
    s_lock_errors++; /* nested */
  }
  s_locked = true;
}

static void fp_unlock(void *ctx)
{
  (void)ctx;
  if (!s_locked)
  {
    s_lock_errors++;
  }
  s_locked = false;
}

static void fp_info(void *ctx, wifi_conn_mgr_info_t *out)
{
  (void)ctx;
  port_call();
  s_calls_other++;
  out->has_ip = true;
  out->ip[0] = 192U;
  out->ip[1] = 168U;
  out->ip[2] = 1U;
  out->ip[3] = 23U;
  out->has_rssi = true;
  out->rssi_dbm = -54;
}

static void on_event(void *user, const wifi_conn_mgr_event_t *event)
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
    s_events[s_event_count].at = s_clock;
    s_event_count++;
  }
  (void)snprintf(line, sizeof(line), "cb:%s;", wifi_conn_mgr_event_name(event->id));
  log_add(line);
  if (s_stop_in_cb && (event->id == WIFI_CONN_MGR_EVENT_CONNECTED))
  {
    wifi_conn_mgr_stop(&s_mgr);
  }
}

static wifi_conn_mgr_port_t fake_port(void)
{
  wifi_conn_mgr_port_t port;

  memset(&port, 0, sizeof(port));
  port.join = fp_join;
  port.leave = fp_leave;
  port.link_status = fp_link_status;
  port.radio_restart = fp_radio_restart;
  port.now_ms = fp_now_ms;
  port.rand32 = fp_rand32;
  port.lock = fp_lock;
  port.unlock = fp_unlock;
  port.info = fp_info;
  return port;
}

static void set_link(wifi_conn_mgr_link_t link, wifi_conn_mgr_reason_t reason, int32_t raw)
{
  s_link.link = link;
  s_link.reason = reason;
  s_link.raw = raw;
}

/* A fresh manager on the fake port, the clock at @p clock. */
static void reset_at(const wifi_conn_mgr_config_t *cfg, uint32_t clock)
{
  wifi_conn_mgr_port_t port = fake_port();

  s_clock = clock;
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  s_join_ok = true;
  s_rand = 0U;
  s_locked = false;
  s_lock_errors = 0;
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
  ASSERT_TRUE(wifi_conn_mgr_init(&s_mgr, &port, cfg, "TestNet", "secret-pass"));
  wifi_conn_mgr_set_event_cb(&s_mgr, on_event, NULL);
}

static void reset(const wifi_conn_mgr_config_t *cfg)
{
  reset_at(cfg, 1000U);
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
    wait = wifi_conn_mgr_poll(&s_mgr);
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
  (void)wifi_conn_mgr_poll(&s_mgr);
}

static wifi_conn_mgr_status_t status(void)
{
  wifi_conn_mgr_status_t st;

  wifi_conn_mgr_get_status(&s_mgr, &st);
  return st;
}

static wifi_conn_mgr_state_t state(void)
{
  return status().state;
}

static const event_t *last_event(void)
{
  return (s_event_count > 0) ? &s_events[s_event_count - 1] : NULL;
}

/* The first event @p id, or NULL. */
static const event_t *first_event(wifi_conn_mgr_event_id_t id)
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
  wifi_conn_mgr_start(&s_mgr);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(100U);
  set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(100U);
}

/* start(), the interface up: JOINING. */
static void join_now(void)
{
  wifi_conn_mgr_start(&s_mgr);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(100U);
}

/*=======================================================================================
 * Core scenarios
 *=======================================================================================*/

static void test_S01_start_and_connect(void)
{
  reset(NULL);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_IDLE);
  join_now();
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_JOINING);
  ASSERT_EQ(s_calls_join, 1);
  set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(100U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  ASSERT_TRUE(wifi_conn_mgr_is_connected(&s_mgr));
  ASSERT_EQ(s_event_count, 3);
  ASSERT_EQ(s_events[0].id, WIFI_CONN_MGR_EVENT_STARTED);
  ASSERT_EQ(s_events[1].id, WIFI_CONN_MGR_EVENT_JOINING);
  ASSERT_EQ(s_events[2].id, WIFI_CONN_MGR_EVENT_CONNECTED);
  ASSERT_EQ(status().counters.join_attempts, 1);
  ASSERT_EQ(status().counters.join_successes, 1);
  ASSERT_EQ(status().counters.failures, 0);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S02_interface_off_at_start(void)
{
  reset(NULL);
  wifi_conn_mgr_start(&s_mgr);
  set_link(WIFI_CONN_MGR_LINK_OFF, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(4900U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_STARTING);
  advance(200U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, WIFI_CONN_MGR_REASON_DRIVER_ERROR);
  ASSERT_EQ(first_event(WIFI_CONN_MGR_EVENT_FAILED)->at -
                first_event(WIFI_CONN_MGR_EVENT_STARTED)->at,
            5000);
  ASSERT_EQ(s_calls_join, 0);
  ASSERT_EQ(s_calls_leave, 0);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S03_join_cannot_start(void)
{
  reset(NULL);
  s_join_ok = false;
  join_now();
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, WIFI_CONN_MGR_REASON_DRIVER_ERROR);
  ASSERT_TRUE(strstr(s_log, "join;cb:JOINING;leave;cb:FAILED;") != NULL);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S04_join_failure_with_reason(void)
{
  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  ASSERT_EQ(status().last_raw, 202);
  ASSERT_EQ(last_event()->id, WIFI_CONN_MGR_EVENT_FAILED);
  ASSERT_EQ(last_event()->reason, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  ASSERT_EQ(last_event()->raw, 202);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S05_drop_before_join_finished(void)
{
  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_LINK_LOST, 2);
  advance(60U);
  ASSERT_EQ(status().last_reason, WIFI_CONN_MGR_REASON_CONNECT_FAILED);
  ASSERT_EQ(last_event()->reason, WIFI_CONN_MGR_REASON_CONNECT_FAILED);
  ASSERT_EQ(s_lock_errors, 0);
}

static void check_join_timeout(wifi_conn_mgr_link_t link, wifi_conn_mgr_reason_t shown,
                               wifi_conn_mgr_reason_t expected)
{
  reset(NULL);
  join_now();
  set_link(link, shown, 0);
  advance(25000U);
  ASSERT_EQ(first_event(WIFI_CONN_MGR_EVENT_FAILED)->reason, expected);
  ASSERT_EQ(first_event(WIFI_CONN_MGR_EVENT_FAILED)->at -
                first_event(WIFI_CONN_MGR_EVENT_JOINING)->at,
            20000);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S06_join_timeouts(void)
{
  check_join_timeout(WIFI_CONN_MGR_LINK_NO_IP, WIFI_CONN_MGR_REASON_NONE,
                     WIFI_CONN_MGR_REASON_DHCP_TIMEOUT);
  check_join_timeout(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE,
                     WIFI_CONN_MGR_REASON_JOIN_TIMEOUT);
  check_join_timeout(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE,
                     WIFI_CONN_MGR_REASON_JOIN_TIMEOUT);
  check_join_timeout(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_AP_NOT_FOUND,
                     WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
}

static void test_S07_interface_off_while_joining(void)
{
  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_OFF, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, WIFI_CONN_MGR_REASON_DRIVER_ERROR);
  ASSERT_EQ(s_calls_leave, 0);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S08_driver_rejoin(void)
{
  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_RECOVERING);
  ASSERT_EQ(last_event()->id, WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED);
  ASSERT_EQ(last_event()->reason, WIFI_CONN_MGR_REASON_LINK_LOST);
  set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 3);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_EQ(status().counters.failures, 0);
  ASSERT_EQ(status().counters.join_successes, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S09_address_lost(void)
{
  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_NO_IP, WIFI_CONN_MGR_REASON_NONE, 2);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_RECOVERING);
  ASSERT_EQ(last_event()->id, WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED);
  ASSERT_EQ(last_event()->reason, WIFI_CONN_MGR_REASON_IP_LOST);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S10_recovery_timeout(void)
{
  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  advance(25000U);
  ASSERT_EQ(first_event(WIFI_CONN_MGR_EVENT_FAILED)->reason,
            WIFI_CONN_MGR_REASON_RECOVERY_TIMEOUT);
  ASSERT_EQ(first_event(WIFI_CONN_MGR_EVENT_FAILED)->at -
                first_event(WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED)->at,
            20000);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void check_drop(wifi_conn_mgr_link_t link, wifi_conn_mgr_reason_t reason,
                       wifi_conn_mgr_reason_t expected, int leaves)
{
  reset(NULL);
  connect_now();
  set_link(link, reason, 7);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, expected);
  ASSERT_EQ(s_calls_leave, leaves);
  ASSERT_EQ(status().counters.disconnects, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S11_drops_while_connected(void)
{
  check_drop(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, WIFI_CONN_MGR_REASON_LINK_LOST,
             1);
  check_drop(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED,
             WIFI_CONN_MGR_REASON_AUTH_FAILED, 1);
  check_drop(WIFI_CONN_MGR_LINK_OFF, WIFI_CONN_MGR_REASON_NONE,
             WIFI_CONN_MGR_REASON_DRIVER_ERROR, 0);

  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  advance(60U);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().last_reason, WIFI_CONN_MGR_REASON_LINK_LOST);
  ASSERT_EQ(s_calls_leave, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S12_backoff_progression(void)
{
  static const uint32_t expected[7] = {500U, 1000U, 2000U, 4000U, 8000U, 15000U, 15000U};
  int failure = 0;
  int i;

  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  run_failures(7U);
  for (i = 0; i < s_event_count; i++)
  {
    if ((s_events[i].id == WIFI_CONN_MGR_EVENT_FAILED) && (failure < 7))
    {
      ASSERT_EQ(s_events[i].retry_ms, expected[failure]);
      failure++;
    }
  }
  ASSERT_EQ(failure, 7);

  /* Connected: the backoff starts over. */
  set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(40000U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(last_event()->retry_ms, 500);
  ASSERT_EQ(s_lock_errors, 0);
}

static void check_jitter(uint32_t rand, uint32_t expected)
{
  reset(NULL);
  s_rand = rand;
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_EQ(last_event()->retry_ms, expected);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S13_jitter_bounds(void)
{
  check_jitter(0U, 500U);
  check_jitter(1000U, 1500U);
  check_jitter(1001U, 500U);
}

static void test_S14_escalation(void)
{
  wifi_conn_mgr_config_t cfg;
  uint32_t failures;

  wifi_conn_mgr_config_defaults(&cfg);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);

  run_failures(4U);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(status().counters.failures, 5);
  ASSERT_EQ(status().counters.radio_restarts, 1);
  ASSERT_TRUE(strstr(s_log, "restart;cb:RADIO_RESTARTED;") != NULL);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_STARTING);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_JOINING);

  run_restarts(2);
  ASSERT_EQ(status().counters.failures, 10);

  /* Connected: the count starts over, so the next restart comes after 5 more failures. */
  set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 3);
  advance(40000U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  failures = status().counters.failures;
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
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
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_failures(3U);
  set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 3);
  advance(40000U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0); /* LINK_LOST: not counted */
  advance(60U);
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_failures(5U);
  ASSERT_EQ(s_calls_restart, 0);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(status().counters.failures, 9);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S15_no_escalation(void)
{
  wifi_conn_mgr_config_t cfg;

  wifi_conn_mgr_config_defaults(&cfg);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_failures(3U);
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  run_failures(4U);
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND, 201);
  run_failures(3U);
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_CONNECT_FAILED, 4);
  run_failures(3U);
  ASSERT_EQ(s_calls_restart, 0);
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_failures(2U);
  ASSERT_EQ(s_calls_restart, 0);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  ASSERT_EQ(status().counters.failures, 15);

  /* restart_after_failures 0: never, however many restartable failures. */
  cfg.restart_after_failures = 0U;
  reset(&cfg);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_failures(12U);
  ASSERT_EQ(status().counters.failures, 12);
  ASSERT_EQ(s_calls_restart, 0);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S16_backoff_ends_with_interface_off(void)
{
  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(WIFI_CONN_MGR_LINK_OFF, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(600U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_STARTING);
  ASSERT_TRUE(strstr(s_log, "cb:FAILED;cb:INTERFACE_OFF;") != NULL);
  ASSERT_EQ(s_calls_join, 1);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_JOINING);
  ASSERT_EQ(s_calls_join, 2);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S17_requests(void)
{
  int events;

  /* Connected: stop(). */
  reset(NULL);
  connect_now();
  wifi_conn_mgr_stop(&s_mgr);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_IDLE);
  ASSERT_EQ(s_calls_leave, 1);

  /* Running: start() changes nothing. */
  reset(NULL);
  connect_now();
  events = s_event_count;
  wifi_conn_mgr_start(&s_mgr);
  advance(200U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  ASSERT_EQ(s_event_count, events);

  /* Idle: start(); stop() before a poll stays idle. */
  reset(NULL);
  wifi_conn_mgr_start(&s_mgr);
  wifi_conn_mgr_stop(&s_mgr);
  advance(200U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_IDLE);
  ASSERT_EQ(s_event_count, 0);

  /* Connected: stop(); start() before a poll stays connected. */
  reset(NULL);
  connect_now();
  wifi_conn_mgr_stop(&s_mgr);
  wifi_conn_mgr_start(&s_mgr);
  advance(200U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  ASSERT_EQ(s_calls_leave, 0);

  /* stop() from the callback: carried out at the next due poll. */
  reset(NULL);
  s_stop_in_cb = true;
  connect_now();
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_IDLE);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:STOPPED;") != NULL);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S18_poll_rate(void)
{
  uint32_t wait;
  int link_calls;
  int now_calls;

  reset(NULL);
  connect_now();
  wait = wifi_conn_mgr_poll(&s_mgr); /* the last poll ran at this clock: not due */
  ASSERT_EQ(wait, 50);
  link_calls = s_calls_link;
  now_calls = s_calls_now;
  s_clock += 10U;
  wait = wifi_conn_mgr_poll(&s_mgr);
  ASSERT_EQ(s_calls_link, link_calls);
  ASSERT_EQ(s_calls_now, now_calls + 1);
  ASSERT_EQ(wait, 40); /* the remaining time */

  /* In BACKOFF with 30 ms left, the wait is 30. */
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(last_event()->retry_ms, 500);
  s_clock = last_event()->at + 470U;
  wait = wifi_conn_mgr_poll(&s_mgr);
  ASSERT_EQ(wait, 30);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S19_clock_wrap(void)
{
  reset_at(NULL, UINT32_MAX - 5000U);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  advance(25000U);
  ASSERT_EQ(first_event(WIFI_CONN_MGR_EVENT_FAILED)->reason,
            WIFI_CONN_MGR_REASON_JOIN_TIMEOUT);
  ASSERT_EQ((uint32_t)(first_event(WIFI_CONN_MGR_EVENT_FAILED)->at -
                       first_event(WIFI_CONN_MGR_EVENT_JOINING)->at),
            20000);
  ASSERT_TRUE(first_event(WIFI_CONN_MGR_EVENT_FAILED)->at < 30000U); /* after the wrap */
  ASSERT_EQ(s_lock_errors, 0);
}

/* Polled once a day for @p days. */
static void run_days(int days)
{
  int i;

  for (i = 0; i < days; i++)
  {
    s_clock += 86400000U;
    (void)wifi_conn_mgr_poll(&s_mgr);
  }
}

static void test_S23_long_states(void)
{
  const uint64_t days60 = 60ULL * 86400000ULL;
  uint64_t before;
  uint64_t age;

  reset_at(NULL, UINT32_MAX - 5000U);
  connect_now();
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  before = status().time_in_state_ms;
  run_days(60);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_CONNECTED);
  ASSERT_EQ(status().time_in_state_ms, before + days60);

  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(50U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  wifi_conn_mgr_stop(&s_mgr);
  advance(50U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_IDLE);
  before = status().time_in_state_ms;
  age = status().failure_age_ms;
  run_days(60);
  ASSERT_EQ(status().time_in_state_ms, before + days60);
  ASSERT_EQ(status().failure_age_ms, age + days60);
  ASSERT_EQ(s_lock_errors, 0);
}

static void check_event(const event_t *ev, wifi_conn_mgr_event_id_t id,
                        wifi_conn_mgr_reason_t reason, int32_t raw, uint32_t retry_ms)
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
  static const char *const names[WIFI_CONN_MGR_EVENT_COUNT] = {
      "STARTED", "JOINING",         "CONNECTED",     "LINK_INTERRUPTED",
      "FAILED",  "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED"};
  wifi_conn_mgr_config_t cfg;
  int id;

  wifi_conn_mgr_config_defaults(&cfg);
  cfg.join_timeout_ms = 1000U;
  cfg.restart_after_failures = 1U;
  reset(&cfg);
  connect_now();
  ASSERT_EQ(s_event_count, 3);
  check_event(&s_events[0], WIFI_CONN_MGR_EVENT_STARTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  check_event(&s_events[1], WIFI_CONN_MGR_EVENT_JOINING, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  check_event(&s_events[2], WIFI_CONN_MGR_EVENT_CONNECTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);

  set_link(WIFI_CONN_MGR_LINK_NO_IP, WIFI_CONN_MGR_REASON_NONE, 2);
  advance(60U);
  check_event(&s_events[3], WIFI_CONN_MGR_EVENT_DISCONNECTED, WIFI_CONN_MGR_REASON_IP_LOST, 0,
              0U);
  check_event(last_event(), WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED, WIFI_CONN_MGR_REASON_IP_LOST,
              0, 0U);
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  check_event(last_event(), WIFI_CONN_MGR_EVENT_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202,
              500U);

  /* AUTH_FAILED doesn't escalate; the JOIN_TIMEOUT after it does (restart after 1). */
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_restarts(1);
  ASSERT_EQ(s_calls_restart, 1);
  check_event(first_event(WIFI_CONN_MGR_EVENT_RADIO_RESTARTED),
              WIFI_CONN_MGR_EVENT_RADIO_RESTARTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);
  ASSERT_TRUE(strstr(s_log, "restart;cb:RADIO_RESTARTED;") != NULL);

  /* A failure that doesn't escalate, then the interface off when the backoff ends. */
  advance(60U);
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(WIFI_CONN_MGR_LINK_OFF, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(5000U);
  check_event(first_event(WIFI_CONN_MGR_EVENT_INTERFACE_OFF), WIFI_CONN_MGR_EVENT_INTERFACE_OFF,
              WIFI_CONN_MGR_REASON_NONE, 0, 0U);

  wifi_conn_mgr_stop(&s_mgr);
  advance(60U);
  check_event(last_event(), WIFI_CONN_MGR_EVENT_STOPPED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);

  for (id = 0; id < (int)WIFI_CONN_MGR_EVENT_COUNT; id++)
  {
    ASSERT_TRUE(first_event((wifi_conn_mgr_event_id_t)id) != NULL);
    ASSERT_TRUE(strcmp(wifi_conn_mgr_event_name((wifi_conn_mgr_event_id_t)id), names[id]) == 0);
  }
  ASSERT_TRUE(strcmp(wifi_conn_mgr_event_name(WIFI_CONN_MGR_EVENT_COUNT), "?") == 0);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S25_disconnected(void)
{
  int disconnects;
  int i;

  /* Each exit from CONNECTED: one DISCONNECTED just before the transition's own event, with
   * its reason and raw; leaving RECOVERING raises none (the link was already down). */
  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;cb:DISCONNECTED;cb:LINK_INTERRUPTED;") != NULL);
  check_event(&s_events[3], WIFI_CONN_MGR_EVENT_DISCONNECTED, WIFI_CONN_MGR_REASON_LINK_LOST, 0,
              0U);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:LINK_INTERRUPTED;leave;cb:FAILED;") != NULL);

  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:FAILED;") != NULL);
  check_event(&s_events[3], WIFI_CONN_MGR_EVENT_DISCONNECTED, WIFI_CONN_MGR_REASON_AUTH_FAILED,
              202, 0U);
  check_event(&s_events[4], WIFI_CONN_MGR_EVENT_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202,
              500U);

  reset(NULL);
  connect_now();
  wifi_conn_mgr_stop(&s_mgr);
  advance(60U);
  ASSERT_TRUE(strstr(s_log, "cb:CONNECTED;leave;cb:DISCONNECTED;cb:STOPPED;") != NULL);
  check_event(&s_events[3], WIFI_CONN_MGR_EVENT_DISCONNECTED, WIFI_CONN_MGR_REASON_NONE, 0, 0U);

  /* One DISCONNECTED per disconnect, also over many reconnects. */
  reset(NULL);
  connect_now();
  for (i = 0; i < 5; i++)
  {
    set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
    advance(60U);
    set_link(WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE, 0);
    advance(40000U);
  }
  disconnects = 0;
  for (i = 0; i < s_event_count; i++)
  {
    if (s_events[i].id == WIFI_CONN_MGR_EVENT_DISCONNECTED)
    {
      disconnects++;
    }
  }
  ASSERT_EQ(disconnects, 5);
  ASSERT_EQ(status().counters.disconnects, 5);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S26_stop_starts_over(void)
{
  wifi_conn_mgr_config_t cfg;

  /* 5 JOIN_TIMEOUTs (a restart due, the backoff grown), stop() during the 5th backoff, then
   * start() and an AUTH_FAILED: the first backoff again, and no restart after it. */
  wifi_conn_mgr_config_defaults(&cfg);
  cfg.join_timeout_ms = 1000U;
  reset(&cfg);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_JOINING, WIFI_CONN_MGR_REASON_NONE, 1);
  run_failures(5U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  wifi_conn_mgr_stop(&s_mgr);
  advance(60U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_IDLE);

  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  wifi_conn_mgr_start(&s_mgr);
  advance(100U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_JOINING);
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  check_event(last_event(), WIFI_CONN_MGR_EVENT_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202,
              500U);
  advance(1000U);
  ASSERT_EQ(s_calls_restart, 0);
  ASSERT_EQ(s_lock_errors, 0);
}

static bool init_with(const wifi_conn_mgr_config_t *cfg)
{
  wifi_conn_mgr_port_t port = fake_port();
  wifi_conn_mgr_t m;

  return wifi_conn_mgr_init(&m, &port, cfg, "TestNet", NULL);
}

static void test_S20_init_and_config(void)
{
  wifi_conn_mgr_config_t cfg;
  wifi_conn_mgr_config_t bad;
  wifi_conn_mgr_port_t port = fake_port();
  wifi_conn_mgr_t m;

  wifi_conn_mgr_config_defaults(&cfg);
  ASSERT_EQ(cfg.poll_period_ms, 50);
  ASSERT_EQ(cfg.start_timeout_ms, 5000);
  ASSERT_EQ(cfg.join_timeout_ms, 20000);
  ASSERT_EQ(cfg.recovery_timeout_ms, 20000);
  ASSERT_EQ(cfg.backoff_base_ms, 1000);
  ASSERT_EQ(cfg.backoff_max_ms, 30000);
  ASSERT_EQ(cfg.jitter_pct, 50);
  ASSERT_EQ(cfg.restart_after_failures, 5);

  ASSERT_TRUE(wifi_conn_mgr_init(&m, &port, NULL, "TestNet", NULL));
  ASSERT_EQ(m.cfg.poll_period_ms, cfg.poll_period_ms);
  ASSERT_EQ(m.cfg.start_timeout_ms, cfg.start_timeout_ms);
  ASSERT_EQ(m.cfg.join_timeout_ms, cfg.join_timeout_ms);
  ASSERT_EQ(m.cfg.recovery_timeout_ms, cfg.recovery_timeout_ms);
  ASSERT_EQ(m.cfg.backoff_base_ms, cfg.backoff_base_ms);
  ASSERT_EQ(m.cfg.backoff_max_ms, cfg.backoff_max_ms);
  ASSERT_EQ(m.cfg.jitter_pct, cfg.jitter_pct);
  ASSERT_EQ(m.cfg.restart_after_failures, cfg.restart_after_failures);
  ASSERT_TRUE(init_with(&cfg));

  bad = cfg;
  bad.poll_period_ms = 0U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.start_timeout_ms = 0U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.join_timeout_ms = 0U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.recovery_timeout_ms = 0U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.backoff_base_ms = 0U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.backoff_base_ms = 40000U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.jitter_pct = 101U;
  ASSERT_FALSE(init_with(&bad));
  bad = cfg;
  bad.restart_after_failures = 0U;
  ASSERT_TRUE(init_with(&bad));

  ASSERT_FALSE(wifi_conn_mgr_init(&m, NULL, NULL, "TestNet", NULL));
  ASSERT_FALSE(wifi_conn_mgr_init(&m, &port, NULL, NULL, NULL));
  ASSERT_FALSE(wifi_conn_mgr_init(NULL, &port, NULL, "TestNet", NULL));
  port.unlock = NULL;
  ASSERT_FALSE(wifi_conn_mgr_init(&m, &port, NULL, "TestNet", NULL));
  port = fake_port();
  port.lock = NULL;
  port.unlock = NULL;
  ASSERT_TRUE(wifi_conn_mgr_init(&m, &port, NULL, "TestNet", NULL));
  port = fake_port();
  port.rand32 = NULL;
  ASSERT_FALSE(wifi_conn_mgr_init(&m, &port, NULL, "TestNet", NULL));
  port = fake_port();
  port.info = NULL;
  ASSERT_FALSE(wifi_conn_mgr_init(&m, &port, NULL, "TestNet", NULL));
}

static void test_S21_lock_and_callback_order(void)
{
  /* Every scenario asserts no lock error; the order checks here and in S03, S14, S17. */
  reset(NULL);
  join_now();
  ASSERT_TRUE(strstr(s_log, "join;cb:JOINING;") != NULL);
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_S22_own_leave_not_a_failure(void)
{
  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(400U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_BACKOFF);
  ASSERT_EQ(status().counters.failures, 1);
  advance(200U);
  ASSERT_EQ(state(), WIFI_CONN_MGR_STATE_JOINING);
  ASSERT_EQ(status().counters.failures, 1);
  ASSERT_EQ(s_lock_errors, 0);
}

/*=======================================================================================
 * Port rules
 *=======================================================================================*/

static void check_esp(uint32_t reason, wifi_conn_mgr_link_t link, wifi_conn_mgr_reason_t mapped)
{
  wifi_conn_mgr_link_status_t out;

  wifi_conn_mgr_map_esp_reason(reason, &out);
  ASSERT_EQ(out.link, link);
  ASSERT_EQ(out.reason, mapped);
  ASSERT_EQ(out.raw, (int32_t)reason);
}

static void test_M01_esp_reasons(void)
{
  check_esp(8U, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_esp(202U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  check_esp(205U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  check_esp(15U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  check_esp(204U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  check_esp(201U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
  check_esp(210U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
  check_esp(211U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
  check_esp(212U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
  check_esp(203U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_ASSOC_FAILED);
  check_esp(200U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_LINK_LOST);
  check_esp(2U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_LINK_LOST);
  check_esp(4U, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_LINK_LOST);
}

static wifi_conn_mgr_link_status_t esp_read(const wifi_conn_mgr_esp_record_t *rec, bool address)
{
  wifi_conn_mgr_link_status_t out;

  wifi_conn_mgr_esp_link(rec, address, &out);
  return out;
}

static void test_M02_esp_record(void)
{
  wifi_conn_mgr_esp_record_t rec;

  wifi_conn_mgr_esp_record_init(&rec);
  ASSERT_EQ(esp_read(&rec, false).link, WIFI_CONN_MGR_LINK_OFF);
  wifi_conn_mgr_esp_on_start(&rec);
  ASSERT_EQ(esp_read(&rec, false).link, WIFI_CONN_MGR_LINK_DOWN);
  wifi_conn_mgr_esp_on_connected(&rec);
  ASSERT_EQ(esp_read(&rec, false).link, WIFI_CONN_MGR_LINK_NO_IP);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_UP);
  wifi_conn_mgr_esp_on_disconnected(&rec, 200U);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_FAILED);
  ASSERT_EQ(esp_read(&rec, true).reason, WIFI_CONN_MGR_REASON_LINK_LOST);
  wifi_conn_mgr_esp_on_disconnected(&rec, 8U);
  ASSERT_EQ(esp_read(&rec, true).reason, WIFI_CONN_MGR_REASON_LINK_LOST);
  wifi_conn_mgr_esp_clear_failure(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_DOWN);
  wifi_conn_mgr_esp_mark_off(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_OFF);
  wifi_conn_mgr_esp_on_disconnected(&rec, 202U);
  wifi_conn_mgr_esp_on_connected(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_OFF);
  wifi_conn_mgr_esp_on_start(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_DOWN);
  wifi_conn_mgr_esp_on_stop(&rec);
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_OFF);
}

static void test_M03_arduino_esp32_one_time_retry(void)
{
  wifi_conn_mgr_esp_record_t rec;

  wifi_conn_mgr_esp_record_init(&rec);
  wifi_conn_mgr_esp_on_start(&rec);
  wifi_conn_mgr_esp_on_disconnected(&rec, 202U);
  wifi_conn_mgr_esp_on_disconnected(&rec, 8U); /* the core's own disconnect() */
  wifi_conn_mgr_esp_on_connected(&rec);       /* and its own connect() */
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_FAILED);
  ASSERT_EQ(esp_read(&rec, true).reason, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  wifi_conn_mgr_esp_clear_failure(&rec); /* our join() */
  ASSERT_EQ(esp_read(&rec, true).link, WIFI_CONN_MGR_LINK_UP);
}

static wifi_conn_mgr_link_status_t cyw43_read(wifi_conn_mgr_cyw43_join_t *join, int32_t code)
{
  wifi_conn_mgr_link_status_t out;

  wifi_conn_mgr_cyw43_link(join, code, &out);
  return out;
}

static void test_M04_cyw43_codes(void)
{
  wifi_conn_mgr_cyw43_join_t join = {false};

  ASSERT_EQ(cyw43_read(&join, 3).link, WIFI_CONN_MGR_LINK_UP);
  ASSERT_EQ(cyw43_read(&join, 2).link, WIFI_CONN_MGR_LINK_NO_IP);
  ASSERT_EQ(cyw43_read(&join, 1).link, WIFI_CONN_MGR_LINK_JOINING);
  ASSERT_EQ(cyw43_read(&join, -1).link, WIFI_CONN_MGR_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, -1).reason, WIFI_CONN_MGR_REASON_ASSOC_FAILED);
  ASSERT_EQ(cyw43_read(&join, -2).link, WIFI_CONN_MGR_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, -2).reason, WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
  ASSERT_EQ(cyw43_read(&join, -3).link, WIFI_CONN_MGR_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, -3).reason, WIFI_CONN_MGR_REASON_AUTH_FAILED);
  ASSERT_EQ(cyw43_read(&join, -3).raw, -3);
  ASSERT_EQ(cyw43_read(&join, 0).link, WIFI_CONN_MGR_LINK_DOWN);
  ASSERT_EQ(cyw43_read(&join, 7).link, WIFI_CONN_MGR_LINK_DOWN);
  ASSERT_EQ(cyw43_read(&join, -9).link, WIFI_CONN_MGR_LINK_DOWN);
}

static void test_M05_cyw43_join_tracker(void)
{
  wifi_conn_mgr_cyw43_join_t join = {false};

  wifi_conn_mgr_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read(&join, 1).link, WIFI_CONN_MGR_LINK_JOINING);
  ASSERT_EQ(cyw43_read(&join, 0).link, WIFI_CONN_MGR_LINK_FAILED);
  ASSERT_EQ(cyw43_read(&join, 0).reason, WIFI_CONN_MGR_REASON_CONNECT_FAILED);
  ASSERT_EQ(cyw43_read(&join, 0).raw, 0);
  wifi_conn_mgr_cyw43_disarm(&join);
  ASSERT_EQ(cyw43_read(&join, 0).link, WIFI_CONN_MGR_LINK_DOWN);
  wifi_conn_mgr_cyw43_arm(&join);
  ASSERT_EQ(cyw43_read(&join, 3).link, WIFI_CONN_MGR_LINK_UP);
  ASSERT_EQ(cyw43_read(&join, 0).link, WIFI_CONN_MGR_LINK_DOWN);
}

static void check_wl(int32_t status, bool address, wifi_conn_mgr_link_t link,
                     wifi_conn_mgr_reason_t reason)
{
  wifi_conn_mgr_link_status_t out;

  wifi_conn_mgr_wl_link(status, address, &out);
  ASSERT_EQ(out.link, link);
  ASSERT_EQ(out.reason, reason);
  ASSERT_EQ(out.raw, status);
}

static void test_M06_uno_r4_status(void)
{
  check_wl(0, true, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_wl(3, true, WIFI_CONN_MGR_LINK_UP, WIFI_CONN_MGR_REASON_NONE);
  check_wl(3, false, WIFI_CONN_MGR_LINK_NO_IP, WIFI_CONN_MGR_REASON_NONE);
  check_wl(1, false, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AP_NOT_FOUND);
  check_wl(4, false, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_CONNECT_FAILED);
  check_wl(5, false, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_LINK_LOST);
  check_wl(6, false, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_wl(2, false, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_wl(7, false, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_wl(8, false, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_wl(9, false, WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE);
  check_wl(255, false, WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_DRIVER_ERROR);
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

static void status_lines(const wifi_conn_mgr_t *m, wifi_conn_mgr_line_fn emit)
{
  s_out_len = 0U;
  s_out[0] = '\0';
  s_lines = 0;
  wifi_conn_mgr_status_lines(m, emit, &s_lines);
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

static void test_C01_status_connected(void)
{
  reset(NULL);
  connect_now();
  status_lines(&s_mgr, collect_line);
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
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_C02_status_backoff(void)
{
  reset(NULL);
  join_now();
  set_link(WIFI_CONN_MGR_LINK_FAILED, WIFI_CONN_MGR_REASON_AUTH_FAILED, 202);
  advance(60U);
  status_lines(&s_mgr, collect_line);
  ASSERT_OUT("State       : BACKOFF");
  ASSERT_OUT("Last failure: AUTH_FAILED (code 202), 0 s ago\n");
  ASSERT_OUT("Hint        : check the password (a weak signal can cause this too)\n");
  ASSERT_OUT("Next retry  : in 0.");
  ASSERT_NOT_OUT("secret-pass");
  ASSERT_EQ(s_lock_errors, 0);
}

static void test_C03_status_failure_without_hint(void)
{
  reset(NULL);
  connect_now();
  set_link(WIFI_CONN_MGR_LINK_DOWN, WIFI_CONN_MGR_REASON_NONE, 0);
  advance(60U);
  status_lines(&s_mgr, collect_line);
  ASSERT_OUT("Last failure: LINK_LOST");
  ASSERT_OUT("Disconnects : 1\n");
  ASSERT_OUT("Next retry  : in ");
  ASSERT_NOT_OUT("Hint");
  ASSERT_TRUE(wifi_conn_mgr_reason_hint(WIFI_CONN_MGR_REASON_LINK_LOST) == NULL);
  ASSERT_TRUE(wifi_conn_mgr_reason_hint(WIFI_CONN_MGR_REASON_JOIN_TIMEOUT) != NULL);
}

static void test_C04_status_null_arguments(void)
{
  reset(NULL);
  connect_now();
  status_lines(NULL, collect_line);
  ASSERT_EQ(s_lines, 0);
  status_lines(&s_mgr, NULL);
  ASSERT_EQ(s_lines, 0);
}

/*=======================================================================================
 * Main
 *=======================================================================================*/

int main(void)
{
  printf("wifi_conn_mgr host tests\n");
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
  RUN(test_M01_esp_reasons);
  RUN(test_M02_esp_record);
  RUN(test_M03_arduino_esp32_one_time_retry);
  RUN(test_M04_cyw43_codes);
  RUN(test_M05_cyw43_join_tracker);
  RUN(test_M06_uno_r4_status);
  RUN(test_C01_status_connected);
  RUN(test_C02_status_backoff);
  RUN(test_C03_status_failure_without_hint);
  RUN(test_C04_status_null_arguments);
  printf("%d tests, %d asserts, %d failures\n", s_tests_run, s_asserts, s_tests_fail);
  return (s_tests_fail == 0) ? 0 : 1;
}
