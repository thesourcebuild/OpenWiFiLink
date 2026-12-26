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

  cyw43_arch_lwip_begin();
  if ((result != NULL) && ((uintptr_t)env == s_scan_number) &&
      (s_scan_state == PICO_SCAN_RUNNING))
  {
    (void)memset(&entry, 0, sizeof(entry));
    owlink_scan_set_ssid(&entry, result->ssid, result->ssid_len);
    (void)memcpy(entry.bssid, result->bssid, sizeof(entry.bssid));
    entry.rssi_dbm = result->rssi;
    entry.channel = (uint8_t)result->channel;
    entry.open = (result->auth_mode == 0U);
    owlink_scan_keep(s_scan, OWLINK_PICO_W_SCAN_MAX, &s_scan_count, &entry);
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

  (void)ctx;
  cyw43_arch_lwip_begin();
  if ((s_scan_state == PICO_SCAN_RUNNING) && !cyw43_wifi_scan_active(&cyw43_state))
  {
    s_scan_state = PICO_SCAN_DONE;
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
