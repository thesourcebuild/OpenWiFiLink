/**
 * @file test_owlink_threads.c
 * @brief The manager under real threads, with the host's OpenRTOSAL adapter: Win32 on
 *        Windows, pthreads elsewhere (SCENARIOS.md: T01, T02). C only.
 *
 * The manager's lock is the adapter's, wrapped by test_lock(), which records the thread
 * that holds it. Every port call and the event callback check that the calling thread
 * doesn't hold it (the manager never holds its lock across them), and a nested take is
 * counted and refused (OpenRTOSAL's host mutex would return false). A global "locked" flag
 * wouldn't do: another thread may hold the lock legitimately. The test's own state sits
 * behind one small lock of its own, always taken last.
 *
 * T01, the wake: only the polling thread and this one. With a poll period of 1000 ms, a
 * change of the fake link followed by the adapter's wake must reach the manager within
 * 500 ms (without the wake it would wait out the period).
 * T02, the stress: the poller plus threads calling the requests, the reports, the status
 * and the wake while the fake link flips, for a few seconds. Only invariants (no nesting,
 * nothing under the lock, a consistent status) and each thread's progress: no total, which
 * the host's timer resolution would decide.
 *
 * SPDX-License-Identifier: MIT
 */

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L /* clock_gettime(), nanosleep() in C99 */
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "owlink.h"

#if defined(_WIN32)
#include "rtosal_win32.h"
#else
#include <pthread.h>
#include <time.h>
#include "rtosal_pthread.h"
#endif

/* T01's bound and period, T02's length. */
#define POLL_PERIOD_MS 1000U
#define WAKE_BOUND_MS 500U
#define STRESS_MS 3000U
#define MAX_EVENTS 4096

/* ------------------------------------------------------------------------------------- */
/*  The host: threads, the test's own lock, a clock, a sleep (test threads only)          */
/* ------------------------------------------------------------------------------------- */

typedef struct
{
  void (*fn)(void);
#if defined(_WIN32)
  HANDLE handle;
#else
  pthread_t handle;
#endif
} test_thread_t;

#if defined(_WIN32)
typedef DWORD test_tid_t;
static SRWLOCK s_test_lock = SRWLOCK_INIT;
static rtosal_win32_mutex_t s_mgr_lock_storage; /* the manager's, through the adapter */
static rtosal_win32_mutex_t *s_mgr_lock;        /* made by ext_lock_init() */
static HANDLE s_wake_event;               /* the polling thread waits on it */

static void test_lock_take(void)
{
  AcquireSRWLockExclusive(&s_test_lock);
}

static void test_lock_give(void)
{
  ReleaseSRWLockExclusive(&s_test_lock);
}

static test_tid_t self_id(void)
{
  return GetCurrentThreadId();
}

static bool same_thread(test_tid_t a, test_tid_t b)
{
  return a == b;
}

static uint64_t host_ms(void)
{
  return (uint64_t)GetTickCount64();
}

static void host_sleep(uint32_t ms)
{
  Sleep((DWORD)ms);
}

static DWORD WINAPI thread_main(LPVOID arg)
{
  ((test_thread_t *)arg)->fn();
  return 0U;
}

static bool thread_start(test_thread_t *t)
{
  t->handle = CreateThread(NULL, 0U, thread_main, t, 0U, NULL);
  return t->handle != NULL;
}

static void thread_join(test_thread_t *t)
{
  (void)WaitForSingleObject(t->handle, INFINITE);
  (void)CloseHandle(t->handle);
}

static bool ext_lock(void *arg, bool lock)
{
  return rtosal_win32_lock(arg, lock);
}

static void *ext_lock_object(void)
{
  return s_mgr_lock;
}

/* The adapter's lock takes only a mutex made by its helpers (OpenRTOSAL 0.3.0). */
static bool ext_lock_init(void)
{
  s_mgr_lock = rtosal_win32_mutex_create_static(&s_mgr_lock_storage);
  return s_mgr_lock != NULL;
}

/* The adapter itself as the manager's lock hook (no cast): kept, after its trial take. */
static owlink_result_t ext_lock_enable(owlink_t *m)
{
  return owlink_set_lock(m, rtosal_win32_lock, s_mgr_lock);
}

static bool ext_wake_init(void)
{
  s_wake_event = CreateEventW(NULL, FALSE, FALSE, NULL); /* auto-reset */
  return s_wake_event != NULL;
}

static void ext_wake(void)
{
  rtosal_win32_wake(s_wake_event);
}

static bool ext_wait(uint32_t ms)
{
  return rtosal_win32_wait(s_wake_event, ms);
}
#else
typedef pthread_t test_tid_t;
static pthread_mutex_t s_test_lock = PTHREAD_MUTEX_INITIALIZER;
static rtosal_pthread_mutex_t s_mgr_lock_storage; /* the manager's */
static rtosal_pthread_mutex_t *s_mgr_lock;        /* made by ext_lock_init() */
static rtosal_pthread_wake_t s_wake;              /* the poller waits on it */

static void test_lock_take(void)
{
  (void)pthread_mutex_lock(&s_test_lock);
}

static void test_lock_give(void)
{
  (void)pthread_mutex_unlock(&s_test_lock);
}

static test_tid_t self_id(void)
{
  return pthread_self();
}

static bool same_thread(test_tid_t a, test_tid_t b)
{
  return pthread_equal(a, b) != 0;
}

static uint64_t host_ms(void)
{
  struct timespec now;

  (void)clock_gettime(CLOCK_MONOTONIC, &now);
  return ((uint64_t)now.tv_sec * 1000U) + ((uint64_t)now.tv_nsec / 1000000U);
}

static void host_sleep(uint32_t ms)
{
  struct timespec t;

  t.tv_sec = (time_t)(ms / 1000U);
  t.tv_nsec = (long)(ms % 1000U) * 1000000L;
  (void)nanosleep(&t, NULL);
}

static void *thread_main(void *arg)
{
  ((test_thread_t *)arg)->fn();
  return NULL;
}

static bool thread_start(test_thread_t *t)
{
  return pthread_create(&t->handle, NULL, thread_main, t) == 0;
}

static void thread_join(test_thread_t *t)
{
  (void)pthread_join(t->handle, NULL);
}

static bool ext_lock(void *arg, bool lock)
{
  return rtosal_pthread_lock(arg, lock);
}

static void *ext_lock_object(void)
{
  return s_mgr_lock;
}

/* The adapter's lock takes only a mutex made by its helpers (OpenRTOSAL 0.3.0). */
static bool ext_lock_init(void)
{
  s_mgr_lock = rtosal_pthread_mutex_create_static(&s_mgr_lock_storage);
  return s_mgr_lock != NULL;
}

/* The adapter itself as the manager's lock hook (no cast): kept, after its trial take. */
static owlink_result_t ext_lock_enable(owlink_t *m)
{
  return owlink_set_lock(m, rtosal_pthread_lock, s_mgr_lock);
}

static bool ext_wake_init(void)
{
  return rtosal_pthread_wake_create_static(&s_wake) != NULL;
}

static void ext_wake(void)
{
  rtosal_pthread_wake(&s_wake);
}

static bool ext_wait(uint32_t ms)
{
  return rtosal_pthread_wait(&s_wake, ms);
}
#endif

/* ------------------------------------------------------------------------------------- */
/*  The test's state (all under s_test_lock)                                              */
/* ------------------------------------------------------------------------------------- */

static owlink_t s_wifi;
static owlink_history_entry_t s_hist_a[8]; /* T02: the history, two buffers in turn */
static owlink_history_entry_t s_hist_b[8];

static int s_checks;
static int s_failures;

static bool s_owned;      /* the manager's lock is held, by s_owner */
static test_tid_t s_owner;
static int s_nested_depth; /* refused nested takes still to be given back */
static int s_nested;       /* nested takes */
static int s_bad_gives;    /* gives by a thread that didn't hold it */
static int s_under_lock;   /* port calls and callbacks made while holding it */
static int s_lock_takes;
static int s_status_bad;
static int s_polls;
static int s_status_reads; /* T02: owlink_get_status() calls by status_reader */
static int s_requests;     /* T02: requests made by requester */
static int s_flips;        /* T02: link changes made by flipper */

static owlink_link_t s_link; /* the fake port's link reading */
static uint32_t s_rand;
static uint32_t s_probe_reads; /* T02: probe_read() calls */
static uint32_t s_dns_reads;   /* T02: dns_read() calls */
static uint32_t s_scans;       /* T02: scan_start() calls */

static owlink_event_id_t s_event_id[MAX_EVENTS];
static uint64_t s_event_ms[MAX_EVENTS];
static int s_event_count;

static bool s_stop; /* the threads end */

static void check(bool ok, const char *what, int line)
{
  test_lock_take();
  s_checks++;
  if (!ok)
  {
    s_failures++;
  }
  test_lock_give();
  if (!ok)
  {
    printf("  FAIL line %d: %s\n", line, what);
  }
}

#define CHECK(cond) check((cond), #cond, (int)__LINE__)

static bool stop_requested(void)
{
  bool stop;

  test_lock_take();
  stop = s_stop;
  test_lock_give();
  return stop;
}

/* Does the calling thread hold the manager's lock? */
static bool self_holds_lock(void)
{
  bool holds;

  test_lock_take();
  holds = s_owned && same_thread(s_owner, self_id());
  test_lock_give();
  return holds;
}

/* The manager's lock: the adapter, with the owner recorded. The record is set after taking
 * the real lock and cleared before giving it back, so a racing taker's record is never
 * wiped. The adapter's result is passed on (a refused nested take is reported as done). */
static bool test_lock(void *arg, bool lock)
{
  bool done = true;

  if (lock)
  {
    if (self_holds_lock())
    {
      /* the host mutex would return false here: count it and don't take */
      test_lock_take();
      s_nested++;
      s_nested_depth++;
      test_lock_give();
    }
    else
    {
      done = ext_lock(arg, true);
      test_lock_take();
      s_owned = true;
      s_owner = self_id();
      s_lock_takes++;
      test_lock_give();
    }
  }
  else
  {
    bool nested = false;

    test_lock_take();
    if (s_nested_depth > 0)
    {
      nested = true;
      s_nested_depth--;
    }
    else
    {
      if (!(s_owned && same_thread(s_owner, self_id())))
      {
        s_bad_gives++;
      }
      s_owned = false;
    }
    test_lock_give();
    if (!nested)
    {
      done = ext_lock(arg, false);
    }
  }

  return done;
}

/* A port call or the callback: the manager must not hold its lock. */
static void not_under_lock(void)
{
  if (self_holds_lock())
  {
    test_lock_take();
    s_under_lock++;
    test_lock_give();
  }
}

/* ------------------------------------------------------------------------------------- */
/*  The fake port                                                                         */
/* ------------------------------------------------------------------------------------- */

static void set_link(owlink_link_t link)
{
  test_lock_take();
  s_link = link;
  test_lock_give();
}

static bool fp_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  (void)ssid;
  (void)password;
  not_under_lock();
  set_link(OWLINK_LINK_JOINING);
  return true;
}

/* join_bssid(): as join() (T02's roams). */
static bool fp_join_bssid(void *ctx, const char *ssid, const char *password,
                          const uint8_t bssid[6], uint8_t channel)
{
  (void)bssid;
  (void)channel;
  return fp_join(ctx, ssid, password);
}

static void fp_leave(void *ctx)
{
  (void)ctx;
  not_under_lock();
  set_link(OWLINK_LINK_DOWN);
}

static void fp_link_status(void *ctx, owlink_link_status_t *out)
{
  (void)ctx;
  not_under_lock();
  test_lock_take();
  out->link = s_link;
  test_lock_give();
  out->reason = OWLINK_REASON_NONE;
  out->raw = 0;
}

static void fp_radio_restart(void *ctx)
{
  (void)ctx;
  not_under_lock();
  set_link(OWLINK_LINK_DOWN);
}

static uint32_t fp_now_ms(void *ctx)
{
  (void)ctx;
  not_under_lock();
  return (uint32_t)host_ms();
}

static uint32_t fp_rand32(void *ctx)
{
  uint32_t r;

  (void)ctx;
  not_under_lock();
  test_lock_take();
  s_rand = (s_rand * 1664525U) + 1013904223U;
  r = s_rand;
  test_lock_give();
  return r;
}

/* The current access point at -80 dBm, for roaming's decisions. */
static void fp_info(void *ctx, owlink_info_t *out)
{
  (void)ctx;
  not_under_lock();
  memset(out, 0, sizeof(*out));
  out->has_rssi = true;
  out->rssi_dbm = -80;
  out->has_bssid = true;
  out->bssid[0] = 0x02U;
  out->bssid[5] = 0x09U;
}

/* The scan: done at once (the port's hook wakes the poller, as a port does on its scan's end),
 * NetA (secured) and NetB (open) each through one access point; NetB the stronger (T02 joins
 * it). Every other scan they read stronger than the current access point by the roaming
 * margin, so a roam comes now and then. */
static bool fp_scan_start(void *ctx)
{
  (void)ctx;
  not_under_lock();
  test_lock_take();
  s_scans++;
  test_lock_give();
  ext_wake();
  return true;
}

static owlink_scan_poll_t fp_scan_poll(void *ctx)
{
  (void)ctx;
  not_under_lock();
  return OWLINK_SCAN_DONE;
}

static bool fp_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool found = index < 2U;
  bool strong;

  (void)ctx;
  not_under_lock();
  test_lock_take();
  strong = (s_scans % 2U) == 0U;
  test_lock_give();
  if (found)
  {
    memset(out, 0, sizeof(*out));
    (void)snprintf(out->ssid, sizeof(out->ssid), "%s", (index == 0U) ? "NetA" : "NetB");
    out->bssid[0] = 0x02U;
    out->bssid[5] = (uint8_t)index;
    out->open = (index == 1U);
    if (strong)
    {
      out->rssi_dbm = (index == 0U) ? (int16_t)-60 : (int16_t)-50;
    }
    else
    {
      out->rssi_dbm = (index == 0U) ? (int16_t)-95 : (int16_t)-90;
    }
  }
  return found;
}

/* The health probe (T02): always sent; every third answer fails. */
static bool fp_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  (void)ctx;
  (void)target;
  (void)timeout_ms;
  not_under_lock();
  return true;
}

static owlink_probe_read_t fp_probe_read(void *ctx)
{
  uint32_t n;

  (void)ctx;
  not_under_lock();
  test_lock_take();
  s_probe_reads++;
  n = s_probe_reads;
  test_lock_give();
  return ((n % 3U) == 0U) ? OWLINK_PROBE_FAILED : OWLINK_PROBE_OK;
}

/* The internet probe (T02): a DNS query, always started; every other answer RCODE 3. */
static bool fp_dns_start(void *ctx, const owlink_inet_probe_t *probe)
{
  (void)ctx;
  (void)probe;
  not_under_lock();
  return true;
}

static owlink_probe_read_t fp_dns_read(void *ctx, int32_t *code)
{
  uint32_t n;

  (void)ctx;
  not_under_lock();
  test_lock_take();
  s_dns_reads++;
  n = s_dns_reads;
  test_lock_give();
  *code = ((n % 2U) == 0U) ? 3 : 0;
  return OWLINK_PROBE_OK;
}

static void on_event(void *user, const owlink_event_t *event)
{
  (void)user;
  not_under_lock();
  test_lock_take();
  if (s_event_count < MAX_EVENTS)
  {
    s_event_id[s_event_count] = event->id;
    s_event_ms[s_event_count] = host_ms();
    s_event_count++;
  }
  test_lock_give();
}

/* A fresh manager on the fake port, with the adapter's lock wrapped by test_lock(); with
 * @p health, a probe every 200 ms (T02 only: its polls would hide T01's wake). */
static void fresh_manager(bool health)
{
  owlink_port_t port;
  owlink_config_t cfg;

  memset(&port, 0, sizeof(port));
  port.join = fp_join;
  port.leave = fp_leave;
  port.link_status = fp_link_status;
  port.radio_restart = fp_radio_restart;
  port.now_ms = fp_now_ms;
  port.rand32 = fp_rand32;
  port.info = fp_info;
  port.scan_start = fp_scan_start;
  port.scan_poll = fp_scan_poll;
  port.scan_entry = fp_scan_entry;
  port.probe_start = fp_probe_start;
  port.probe_read = fp_probe_read;
  port.join_bssid = fp_join_bssid;
  port.dns_start = fp_dns_start;
  port.dns_read = fp_dns_read;
  CHECK(owlink_config_defaults(&cfg) == OWLINK_OK);
  cfg.poll_period_ms = POLL_PERIOD_MS;
  cfg.select = (uint8_t)OWLINK_SELECT_STRONGEST; /* a scan with the requester's two networks */
  if (health)
  {
    cfg.health_period_ms = 200U;
    cfg.health_timeout_ms = 100U;
    cfg.cooldown_ms = 300U; /* every counted failure a short cooldown */
    cfg.cooldown_failures = 1U;
    cfg.join_timeout_ms = 15U; /* a join that outlasts two flips fails, on any host's timing */
    cfg.roam_scan_ms = 1U;     /* a roam scan every 1 ms while connected, to any network */
    cfg.roam_scan_min_ms = 1U;
    cfg.roam_scope = (uint8_t)OWLINK_ROAM_LIST;
    cfg.scan_timeout_ms = 5U; /* the poll that reads a scan's end comes soon: nothing wakes it */
    cfg.inet_period_ms = 3U;  /* an internet probe every 3 ms, every other one failing */
    cfg.inet_timeout_ms = 2U;
    cfg.inet_failures = 1U;
    cfg.inet_host = "example.com";
  }

  set_link(OWLINK_LINK_DOWN);
  test_lock_take();
  s_event_count = 0;
  s_stop = false;
  test_lock_give();

  CHECK(owlink_init(&s_wifi, &port, &cfg, "TestNet", "secret-pass") == OWLINK_OK);
  CHECK(ext_lock_enable(&s_wifi) == OWLINK_OK); /* the adapter passes in as the hook */
  CHECK(owlink_set_lock(&s_wifi, test_lock, ext_lock_object()) == OWLINK_OK);
  CHECK(owlink_set_event_cb(&s_wifi, on_event, NULL) == OWLINK_OK);
  if (health)
  {
    CHECK(owlink_set_history(&s_wifi, s_hist_a, 8U) == OWLINK_OK);
  }
}

/* ------------------------------------------------------------------------------------- */
/*  The threads                                                                           */
/* ------------------------------------------------------------------------------------- */

/* The polling thread: the loop every OpenRTOSAL header shows. */
static void poller(void)
{
  while (!stop_requested())
  {
    uint32_t ms = owlink_poll(&s_wifi);

    test_lock_take();
    s_polls++;
    test_lock_give();
    if (ext_wait(ms))
    {
      CHECK(owlink_wake(&s_wifi) == OWLINK_OK);
    }
  }
}

static bool known_ssid(const char *ssid)
{
  return (strcmp(ssid, "TestNet") == 0) || (strcmp(ssid, "NetA") == 0) ||
         (strcmp(ssid, "NetB") == 0) || (strcmp(ssid, "NetC") == 0);
}

/* T02: the history read from its start (@p st) to its end, at most 16 entries: the numbers
 * increasing, the SSIDs known, the end OWLINK_ERR_NO_ENTRY. */
static bool history_reads_ok(const owlink_status_t *st)
{
  owlink_history_entry_t e;
  uint32_t after = st->counters.events - (uint32_t)st->history_count;
  owlink_result_t r = OWLINK_OK;
  bool ok = true;
  int n = 0;

  while ((r == OWLINK_OK) && (n < 16))
  {
    r = owlink_get_history(&s_wifi, after, &e);
    if (r == OWLINK_OK)
    {
      ok = ok && known_ssid(e.ssid) && (((uint32_t)(e.number - after) - 1U) < 0x80000000U);
      after = e.number;
    }
    else
    {
      ok = ok && (r == OWLINK_ERR_NO_ENTRY);
    }
    n++;
  }
  return ok;
}

static void status_reader(void)
{
  owlink_status_t st;
  owlink_scan_entry_t entry;
  owlink_network_state_t first;
  owlink_network_state_t second;
  owlink_result_t result;
  owlink_result_t scan_result;
  owlink_result_t first_result;
  owlink_result_t second_result;
  bool history_ok;

  while (!stop_requested())
  {
    result = owlink_get_status(&s_wifi, &st);
    scan_result = owlink_get_scan_entry(&s_wifi, 1U, &entry);
    first_result = owlink_get_network_state(&s_wifi, 0U, &first);
    second_result = owlink_get_network_state(&s_wifi, 1U, &second); /* lists of 1 or 2 */
    history_ok = history_reads_ok(&st);
    test_lock_take();
    s_status_reads++;
    if ((result != OWLINK_OK) || (st.network_count == 0U) || (st.network >= st.network_count) ||
        (st.state >= OWLINK_STATE_COUNT) || !known_ssid(st.ssid) ||
        (scan_result != OWLINK_OK) || !known_ssid(entry.ssid) || !st.health_on ||
        (st.counters.probe_failures > st.counters.probes) || !st.cooldown_on ||
        (st.networks_cooling > st.network_count) || (first_result != OWLINK_OK) ||
        (first.cooling != (first.cooldown_left_ms != 0U)) || (first.cooldown_left_ms > 300U) ||
        ((second_result != OWLINK_OK) && (second_result != OWLINK_ERR_NO_ENTRY)) ||
        (second.cooldown_left_ms > 300U) || (st.history_capacity != 8U) ||
        (st.history_count > st.history_capacity) || !history_ok || !st.roam_on ||
        (st.counters.roams > st.counters.roam_scans) ||
        (st.counters.roams > st.counters.join_attempts) || !st.inet_on ||
        ((st.state != OWLINK_STATE_CONNECTED) && (st.inet_state != OWLINK_INTERNET_UNKNOWN)) ||
        (st.counters.inet_failures > st.counters.inet_probes))
    {
      s_status_bad++;
    }
    test_lock_give();
    host_sleep(1U);
  }
}

static void requester(void)
{
  static const owlink_network_t list[2] = {{"NetA", "pass-a"}, {"NetB", NULL}};
  owlink_status_t st;
  unsigned int i = 0U;

  while (!stop_requested())
  {
    CHECK(owlink_get_status(&s_wifi, &st) == OWLINK_OK);
    switch (i % 9U)
    {
    case 0U:
      /* OK, or the connection already gone (NOT_CONNECTED, STALE): a race, not an error */
      (void)owlink_report_no_traffic(&s_wifi, st.connection);
      break;
    case 1U:
      (void)owlink_report_traffic_ok(&s_wifi, st.connection);
      break;
    case 2U:
      CHECK(owlink_set_network(&s_wifi, "NetC", "pass-c") == OWLINK_OK);
      break;
    case 3U:
      CHECK(owlink_set_networks(&s_wifi, list, 2U) == OWLINK_OK);
      break;
    case 4U:
      CHECK(owlink_wake(&s_wifi) == OWLINK_OK);
      break;
    case 5U:
      CHECK(owlink_stop(&s_wifi) == OWLINK_OK);
      break;
    case 6U:
      CHECK(owlink_start(&s_wifi) == OWLINK_OK);
      break;
    case 7U:
      /* The other buffer: the history emptied while the poller records */
      CHECK(owlink_set_history(&s_wifi, (((i / 9U) % 2U) == 0U) ? s_hist_b : s_hist_a, 8U) ==
            OWLINK_OK);
      break;
    default:
      CHECK(owlink_set_network(&s_wifi, "TestNet", "secret-pass") == OWLINK_OK);
      break;
    }
    test_lock_take();
    s_requests++;
    test_lock_give();
    i++;
    host_sleep(2U);
  }
  CHECK(owlink_start(&s_wifi) == OWLINK_OK);
}

/* The driver's side: the link flips, and the port's hook wakes the poller each time. */
static void flipper(void)
{
  /* FAILED: a join that fails counts towards a cooldown. UP twice: a connection lasts two
   * flips, long enough for a roam scan and its decision. */
  static const owlink_link_t links[6] = {OWLINK_LINK_UP,      OWLINK_LINK_UP,
                                         OWLINK_LINK_NO_IP,   OWLINK_LINK_DOWN,
                                         OWLINK_LINK_JOINING, OWLINK_LINK_FAILED};
  unsigned int i = 0U;

  while (!stop_requested())
  {
    set_link(links[i % 6U]);
    ext_wake();
    test_lock_take();
    s_flips++;
    test_lock_give();
    i++;
    host_sleep(7U);
  }
}

static void stop_threads(test_thread_t *threads, int count)
{
  int i;

  test_lock_take();
  s_stop = true;
  test_lock_give();
  ext_wake(); /* the poller may be waiting out its period */
  for (i = 0; i < count; i++)
  {
    thread_join(&threads[i]);
  }
}

/* The first event @p id from index @p from on, waited for up to @p limit_ms; its time, or 0. */
static uint64_t wait_for_event(owlink_event_id_t id, int from, uint32_t limit_ms)
{
  uint64_t start = host_ms();
  uint64_t at = 0U;
  int i;

  while ((at == 0U) && ((host_ms() - start) < limit_ms))
  {
    test_lock_take();
    for (i = from; (i < s_event_count) && (at == 0U); i++)
    {
      if (s_event_id[i] == id)
      {
        at = s_event_ms[i];
      }
    }
    test_lock_give();
    if (at == 0U)
    {
      host_sleep(2U);
    }
  }
  return at;
}

static int event_count(void)
{
  int n;

  test_lock_take();
  n = s_event_count;
  test_lock_give();
  return n;
}

static bool wait_for_state(owlink_state_t state, uint32_t limit_ms)
{
  owlink_status_t st;
  uint64_t start = host_ms();
  bool seen = false;

  while (!seen && ((host_ms() - start) < limit_ms))
  {
    CHECK(owlink_get_status(&s_wifi, &st) == OWLINK_OK);
    seen = (st.state == state);
    if (!seen)
    {
      host_sleep(2U);
    }
  }
  return seen;
}

/* ------------------------------------------------------------------------------------- */
/*  T01, T02                                                                              */
/* ------------------------------------------------------------------------------------- */

static void test_T01_wake_latency(void)
{
  test_thread_t poll_thread = {poller, 0};
  uint64_t t0;
  uint64_t at;
  int mark;

  printf("T01 the wake reaches the manager before its poll period\n");
  fresh_manager(false);
  CHECK(thread_start(&poll_thread));
  CHECK(owlink_start(&s_wifi) == OWLINK_OK);
  ext_wake();
  CHECK(wait_for_state(OWLINK_STATE_JOINING, 5000U));

  /* Joined: the link goes UP and the hook wakes the poller. */
  mark = event_count();
  t0 = host_ms();
  set_link(OWLINK_LINK_UP);
  ext_wake();
  at = wait_for_event(OWLINK_EVENT_CONNECTED, mark, 3000U);
  CHECK(at != 0U);
  CHECK((at != 0U) && ((at - t0) < WAKE_BOUND_MS));
  printf("  CONNECTED %llu ms after the wake\n", (unsigned long long)((at != 0U) ? (at - t0) : 0U));

  /* Dropped: the link goes DOWN, the hook wakes the poller. */
  mark = event_count();
  t0 = host_ms();
  set_link(OWLINK_LINK_DOWN);
  ext_wake();
  at = wait_for_event(OWLINK_EVENT_FAILED, mark, 3000U);
  CHECK(at != 0U);
  CHECK((at != 0U) && ((at - t0) < WAKE_BOUND_MS));
  printf("  FAILED %llu ms after the wake\n", (unsigned long long)((at != 0U) ? (at - t0) : 0U));

  stop_threads(&poll_thread, 1);
}

static void test_T02_stress(void)
{
  test_thread_t threads[4] = {{poller, 0}, {status_reader, 0}, {requester, 0}, {flipper, 0}};
  int started = 0;
  int i;
  int takes;
  int polls;
  int status_reads;
  int requests;
  int flips;
  owlink_status_t st;

  printf("T02 the lock under requests, reports, status reads and wakes from four threads\n");
  fresh_manager(true);
  test_lock_take();
  s_lock_takes = 0;
  s_polls = 0;
  s_status_reads = 0;
  s_requests = 0;
  s_flips = 0;
  test_lock_give();
  CHECK(owlink_start(&s_wifi) == OWLINK_OK);
  for (i = 0; i < 4; i++)
  {
    if (thread_start(&threads[i]))
    {
      started++;
    }
  }
  CHECK(started == 4);
  host_sleep(STRESS_MS);
  stop_threads(threads, started);

  test_lock_take();
  takes = s_lock_takes;
  polls = s_polls;
  status_reads = s_status_reads;
  requests = s_requests;
  flips = s_flips;
  test_lock_give();
  CHECK(owlink_get_status(&s_wifi, &st) == OWLINK_OK);
  printf("  %d lock takes, %d polls, %d status reads, %d requests, %d flips, %d events, "
         "%lu cooldowns, %lu roam scans, %lu roams, %lu internet probes\n",
         takes, polls, status_reads, requests, flips, event_count(),
         (unsigned long)st.counters.cooldowns, (unsigned long)st.counters.roam_scans,
         (unsigned long)st.counters.roams, (unsigned long)st.counters.inet_probes);
  /* Each thread worked through the manager: every request kind once, every link twice. */
  CHECK(polls > 10);
  CHECK(status_reads > 10);
  CHECK(requests >= 9);
  CHECK(flips >= 10);
  CHECK(event_count() > 10);
}

int main(void)
{
  int nested;
  int bad_gives;
  int under_lock;
  int status_bad;

  printf("OpenWiFiLink threaded tests\n");
  if (!ext_lock_init())
  {
    printf("  FAIL: the manager's lock\n");
    return 1;
  }
  if (!ext_wake_init())
  {
    printf("  FAIL: the wake object\n");
    return 1;
  }
  test_T01_wake_latency();
  test_T02_stress();

  test_lock_take();
  nested = s_nested;
  bad_gives = s_bad_gives;
  under_lock = s_under_lock;
  status_bad = s_status_bad;
  test_lock_give();
  CHECK(nested == 0);
  CHECK(bad_gives == 0);
  CHECK(under_lock == 0);
  CHECK(status_bad == 0);

  printf("%d checks, %d failures\n", s_checks, s_failures);
  return (s_failures == 0) ? 0 : 1;
}
