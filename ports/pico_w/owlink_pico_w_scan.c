/**
 * @file owlink_pico_w_scan.c
 * @brief The Pico SDK port's scan (see owlink_pico_w.h): cyw43_wifi_scan() with its results
 *        kept by the driver's callback, one per access point.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "owlink_map.h"
#include "owlink_pico_w_internal.h"

/* The scan's buffer (owlink_map.h): filled in the driver's context by pico_scan_result(), read
 * by the poller and by owlink_get_scan_entry() in any task, all under cyw43_arch_lwip_begin()
 * (recursive). cyw43 has no cancel: abandoning a scan bumps its number, which the callback
 * gets as its env, so late results are dropped; a new scan waits out a stale one. */
#define OWLINK_PICO_W_SCAN_MAX 16U
#define OWLINK_PICO_W_SCAN_STALE_MS 10000U
#define PICO_SCAN_IDLE 0U
#define PICO_SCAN_RUNNING 1U
#define PICO_SCAN_DONE 2U
static owlink_scan_entry_t s_scan[OWLINK_PICO_W_SCAN_MAX];
static uint16_t s_scan_count = 0U;
static uintptr_t s_scan_number = 0U;
static uint8_t s_scan_state = PICO_SCAN_IDLE;
static uint32_t s_scan_started_ms = 0U;

/* OWLINK_DEBUG_SCAN_TRACE (0 by default: no trace code): each result of a scan that completes,
 * recorded in the callback and printed by the poll that sees the end (docs/provisioning.md). */
#ifndef OWLINK_DEBUG_SCAN_TRACE
#define OWLINK_DEBUG_SCAN_TRACE 0
#endif
#if OWLINK_DEBUG_SCAN_TRACE
#ifndef OWLINK_DEBUG_PRINTF
#include <stdio.h>
#define OWLINK_DEBUG_PRINTF printf
#endif
#define PICO_SCAN_TRACE_MAX 32U
typedef struct
{
  uint32_t version;
  uint32_t length;
  uint8_t ctl;
  uint8_t chanspec;
  uint8_t channel;
  int16_t rssi;
} pico_scan_trace_t;
static pico_scan_trace_t s_trace[PICO_SCAN_TRACE_MAX];
static uint16_t s_trace_count = 0U;
/* The poll's copy, printed after the lock is released. */
static pico_scan_trace_t s_trace_out[PICO_SCAN_TRACE_MAX];

/* Under cyw43_arch_lwip_begin(), in the driver's context: one result recorded, the rest
 * counted. */
static void pico_scan_trace_add(const cyw43_ev_scan_result_t *result, uint8_t ctl,
                                uint8_t channel)
{
  if (s_trace_count < PICO_SCAN_TRACE_MAX)
  {
    s_trace[s_trace_count].version = result->_0[3];
    s_trace[s_trace_count].length = result->_0[4];
    s_trace[s_trace_count].ctl = ctl;
    s_trace[s_trace_count].chanspec = (uint8_t)result->channel;
    s_trace[s_trace_count].channel = channel;
    s_trace[s_trace_count].rssi = result->rssi;
  }
  if (s_trace_count < UINT16_MAX)
  {
    s_trace_count++;
  }
}

/* Outside the lock: the @p count results copied into s_trace_out. */
static void pico_scan_trace_print(uint16_t count)
{
  uint16_t i;

  for (i = 0U; (i < count) && (i < PICO_SCAN_TRACE_MAX); i++)
  {
    (void)OWLINK_DEBUG_PRINTF("SCAN: version %lu length %lu ctl %u chanspec %u -> channel %u "
                              "rssi %d\n",
                              (unsigned long)s_trace_out[i].version,
                              (unsigned long)s_trace_out[i].length,
                              (unsigned int)s_trace_out[i].ctl,
                              (unsigned int)s_trace_out[i].chanspec,
                              (unsigned int)s_trace_out[i].channel, (int)s_trace_out[i].rssi);
  }
  if (count > PICO_SCAN_TRACE_MAX)
  {
    (void)OWLINK_DEBUG_PRINTF("SCAN: %u more not shown\n",
                              (unsigned int)(count - PICO_SCAN_TRACE_MAX));
  }
}
#endif

/* Under cyw43_arch_lwip_begin(): no scan of ours may be running (none active, or the active one
 * stale), so the radio is on the station's channel. */
bool owlink_pico_w_scan_quiet_locked(uint32_t now_ms)
{
  return owlink_cyw43_scan_may_start(cyw43_wifi_scan_active(&cyw43_state), s_scan_started_ms,
                                     now_ms, OWLINK_PICO_W_SCAN_STALE_MS);
}

/* Under cyw43_arch_lwip_begin(): a scan still running is abandoned (its results dropped). */
void owlink_pico_w_scan_abandon_locked(void)
{
  if (s_scan_state == PICO_SCAN_RUNNING)
  {
    s_scan_number++;
    s_scan_state = PICO_SCAN_IDLE;
  }
}

/* A scan result, in the driver's context: kept (one per access point, the stronger) when it
 * belongs to the current scan (@p env, its number). The SSID isn't terminated. */
static int pico_scan_result(void *env, const cyw43_ev_scan_result_t *result)
{
  owlink_scan_entry_t entry;
  uint8_t ctl;

  cyw43_arch_lwip_begin();
  if ((result != NULL) && ((uintptr_t)env == s_scan_number) &&
      (s_scan_state == PICO_SCAN_RUNNING))
  {
    (void)memset(&entry, 0, sizeof(entry));
    owlink_scan_set_ssid(&entry, result->ssid, result->ssid_len);
    (void)memcpy(entry.bssid, result->bssid, sizeof(entry.bssid));
    entry.rssi_dbm = result->rssi;
    /* The driver gives a 40 MHz access point's centre channel; its record's ctl_ch is the one
     * stations use (owlink_map.h). */
    ctl = owlink_cyw43_record_ctl_ch((const uint8_t *)result);
    entry.channel = owlink_cyw43_scan_channel((uint8_t)result->channel, ctl);
    entry.open = (result->auth_mode == 0U);
    owlink_scan_keep(s_scan, OWLINK_PICO_W_SCAN_MAX, &s_scan_count, &entry);
#if OWLINK_DEBUG_SCAN_TRACE
    pico_scan_trace_add(result, ctl, entry.channel);
#endif
  }
  cyw43_arch_lwip_end();

  return 0;
}

/* Start a scan (results through pico_scan_result()); not while an abandoned scan may still be
 * running, for at most OWLINK_PICO_W_SCAN_STALE_MS. */
bool owlink_pico_w_scan_start(void *ctx)
{
  cyw43_wifi_scan_options_t opts;
  uint32_t now = to_ms_since_boot(get_absolute_time());
  bool started = false;

  (void)ctx;
  (void)memset(&opts, 0, sizeof(opts));
  cyw43_arch_lwip_begin();
  if (owlink_cyw43_scan_may_start(cyw43_wifi_scan_active(&cyw43_state), s_scan_started_ms, now,
                                  OWLINK_PICO_W_SCAN_STALE_MS))
  {
    s_scan_number++;
    s_scan_count = 0U;
#if OWLINK_DEBUG_SCAN_TRACE
    s_trace_count = 0U;
#endif
    s_scan_started_ms = now;
    s_scan_state = PICO_SCAN_RUNNING;
    started = (cyw43_wifi_scan(&cyw43_state, &opts, (void *)s_scan_number, pico_scan_result) == 0);
    if (!started)
    {
      s_scan_state = PICO_SCAN_IDLE;
    }
  }
  cyw43_arch_lwip_end();

  return started;
}

/* The end shows only as cyw43_wifi_scan_active() turning false: polled. */
owlink_scan_poll_t owlink_pico_w_scan_poll(void *ctx)
{
  owlink_scan_poll_t result = OWLINK_SCAN_FAILED;
#if OWLINK_DEBUG_SCAN_TRACE
  bool trace = false;
  uint16_t trace_count = 0U;
#endif

  (void)ctx;
  cyw43_arch_lwip_begin();
  if ((s_scan_state == PICO_SCAN_RUNNING) && !cyw43_wifi_scan_active(&cyw43_state))
  {
    s_scan_state = PICO_SCAN_DONE;
#if OWLINK_DEBUG_SCAN_TRACE
    trace = true;
    trace_count = s_trace_count;
    (void)memcpy(s_trace_out, s_trace, sizeof(s_trace_out));
#endif
  }
  if (s_scan_state == PICO_SCAN_RUNNING)
  {
    result = OWLINK_SCAN_RUNNING;
  }
  else if (s_scan_state == PICO_SCAN_DONE)
  {
    result = OWLINK_SCAN_DONE;
  }
  else
  {
    /* Abandoned or never started. */
  }
  cyw43_arch_lwip_end();
#if OWLINK_DEBUG_SCAN_TRACE
  if (trace)
  {
    pico_scan_trace_print(trace_count);
  }
#endif

  return result;
}

bool owlink_pico_w_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool found;

  (void)ctx;
  cyw43_arch_lwip_begin();
  found = index < s_scan_count;
  if (found)
  {
    *out = s_scan[index];
  }
  cyw43_arch_lwip_end();

  return found;
}
