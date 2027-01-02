/**
 * @file owlink_arduino_rp2040.cpp
 * @brief OpenWiFiLink port for arduino-pico on the Pico W / Pico 2 W (see
 *        owlink_arduino.h).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)

#include <Arduino.h>
#include <WiFi.h>
#include <pico/critical_section.h>
#include <pico/cyw43_arch.h>
#include "probes/lwip/owlink_lwip_dns.h"
#include "probes/lwip/owlink_lwip_http.h"
#include "probes/lwip/owlink_lwip_icmp.h"
#include "owlink_map.h"
#include "owlink_arduino.h"

/* owlink_map.c uses these numbers: a driver that renumbers fails the build here. */
static_assert(CYW43_LINK_DOWN == OWLINK_CYW43_LINK_DOWN, "cyw43 link codes changed");
static_assert(CYW43_LINK_JOIN == OWLINK_CYW43_LINK_JOIN, "cyw43 link codes changed");
static_assert(CYW43_LINK_UP == OWLINK_CYW43_LINK_UP, "cyw43 link codes changed");
static_assert(CYW43_LINK_FAIL == OWLINK_CYW43_LINK_FAIL, "cyw43 link codes changed");
static_assert(CYW43_LINK_NONET == OWLINK_CYW43_LINK_NONET, "cyw43 link codes changed");
static_assert(CYW43_LINK_BADAUTH == OWLINK_CYW43_LINK_BADAUTH, "cyw43 link codes changed");

/* Armed by join(): a fall back to DOWN before UP means the attempt ended. */
static owlink_cyw43_join_t s_join;

/* The password of the latest join, owned by the port: arduino-pico 6.5.0 copies the SSID into
 * a String (WiFiClass.cpp) but hands its CYW43 shim the caller's password pointer, which the
 * shim keeps (CYW43shim.h). The manager's strings may change after join() returns (a change
 * of networks), so the shim gets this copy. */
static char s_password[OWLINK_PASSWORD_MAX_LEN + 1U];

/* @p password (not NULL) copied into s_password: at most OWLINK_PASSWORD_MAX_LEN bytes, as
 * validated. */
static const char *rp2040_keep_password(const char *password)
{
  size_t n = 0U;

  while ((n < OWLINK_PASSWORD_MAX_LEN) && (password[n] != '\0'))
  {
    s_password[n] = password[n];
    n++;
  }
  s_password[n] = '\0';

  return s_password;
}

/* The scan, as the Pico SDK port does it: cyw43_wifi_scan() with the port's own callback and
 * buffer (the core's WiFi.scanNetworks() keeps a std::map its callback writes while
 * scanNetworks() may clear it). The callback runs in the driver's context (under FreeRTOS the
 * core's lwIP task), so the buffer is guarded by s_crit, a spin lock with interrupts off,
 * set up once in owlink_arduino_port(). cyw43 has no cancel: abandoning bumps the scan's
 * number (the callback's env), and a new scan waits out a stale one. */
#define OWLINK_RP2040_SCAN_MAX 16U
#define OWLINK_RP2040_SCAN_STALE_MS 10000U
#define RP2040_SCAN_IDLE 0U
#define RP2040_SCAN_RUNNING 1U
#define RP2040_SCAN_DONE 2U
static critical_section_t s_crit;
static bool s_crit_ready = false;
static owlink_scan_entry_t s_scan[OWLINK_RP2040_SCAN_MAX];
static uint16_t s_scan_count = 0U;
static uintptr_t s_scan_number = 0U;
static uint8_t s_scan_state = RP2040_SCAN_IDLE;
static uint32_t s_scan_started_ms = 0U;

/* OWLINK_DEBUG_SCAN_TRACE (0 by default: no trace code): each result of a scan that completes,
 * recorded under s_crit and printed by the poll that sees the end (docs/provisioning.md). */
#ifndef OWLINK_DEBUG_SCAN_TRACE
#define OWLINK_DEBUG_SCAN_TRACE 0
#endif
#if OWLINK_DEBUG_SCAN_TRACE
#ifndef OWLINK_DEBUG_PRINTF
#include <stdio.h>
#define OWLINK_DEBUG_PRINTF printf
#endif
#define RP2040_SCAN_TRACE_MAX 32U
typedef struct
{
  uint32_t version;
  uint32_t length;
  uint8_t ctl;
  uint8_t chanspec;
  uint8_t channel;
  int16_t rssi;
} rp2040_scan_trace_t;
static rp2040_scan_trace_t s_trace[RP2040_SCAN_TRACE_MAX];
static uint16_t s_trace_count = 0U;
/* The poll's copy, printed after s_crit is released. */
static rp2040_scan_trace_t s_trace_out[RP2040_SCAN_TRACE_MAX];

/* Under s_crit: one result recorded (@p rec), the rest counted. */
static void rp2040_scan_trace_add(const rp2040_scan_trace_t *rec)
{
  if (s_trace_count < RP2040_SCAN_TRACE_MAX)
  {
    s_trace[s_trace_count] = *rec;
  }
  if (s_trace_count < UINT16_MAX)
  {
    s_trace_count++;
  }
}

/* Outside s_crit: the @p count results copied into s_trace_out. */
static void rp2040_scan_trace_print(uint16_t count)
{
  uint16_t i;

  for (i = 0U; (i < count) && (i < RP2040_SCAN_TRACE_MAX); i++)
  {
    (void)OWLINK_DEBUG_PRINTF("SCAN: version %lu length %lu ctl %u chanspec %u -> channel %u "
                              "rssi %d\n",
                              (unsigned long)s_trace_out[i].version,
                              (unsigned long)s_trace_out[i].length,
                              (unsigned int)s_trace_out[i].ctl,
                              (unsigned int)s_trace_out[i].chanspec,
                              (unsigned int)s_trace_out[i].channel, (int)s_trace_out[i].rssi);
  }
  if (count > RP2040_SCAN_TRACE_MAX)
  {
    (void)OWLINK_DEBUG_PRINTF("SCAN: %u more not shown\n",
                              (unsigned int)(count - RP2040_SCAN_TRACE_MAX));
  }
}
#endif

/* A scan still running is abandoned: its late results are dropped. */
static void rp2040_scan_abandon(void)
{
  critical_section_enter_blocking(&s_crit);
  if (s_scan_state == RP2040_SCAN_RUNNING)
  {
    s_scan_number++;
    s_scan_state = RP2040_SCAN_IDLE;
  }
  critical_section_exit(&s_crit);
}

/* A scan result, in the driver's context: kept when it belongs to the current scan. */
static int rp2040_scan_result(void *env, const cyw43_ev_scan_result_t *result)
{
  owlink_scan_entry_t entry;
  uint8_t ctl;
#if OWLINK_DEBUG_SCAN_TRACE
  rp2040_scan_trace_t rec;
#endif

  if (result != NULL)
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
#if OWLINK_DEBUG_SCAN_TRACE
    rec.version = result->_0[3];
    rec.length = result->_0[4];
    rec.ctl = ctl;
    rec.chanspec = (uint8_t)result->channel;
    rec.channel = entry.channel;
    rec.rssi = result->rssi;
#endif
    critical_section_enter_blocking(&s_crit);
    if (((uintptr_t)env == s_scan_number) && (s_scan_state == RP2040_SCAN_RUNNING))
    {
      owlink_scan_keep(s_scan, OWLINK_RP2040_SCAN_MAX, &s_scan_count, &entry);
#if OWLINK_DEBUG_SCAN_TRACE
      rp2040_scan_trace_add(&rec);
#endif
    }
    critical_section_exit(&s_crit);
  }

  return 0;
}

/* The driver call is made outside s_crit (it takes the driver's own lock). */
static bool rp2040_scan_start(void *ctx)
{
  cyw43_wifi_scan_options_t opts;
  uint32_t now = (uint32_t)millis();
  uintptr_t number = 0U;
  bool may_start;
  bool started = false;

  (void)ctx;
  (void)memset(&opts, 0, sizeof(opts));
  critical_section_enter_blocking(&s_crit);
  may_start = owlink_cyw43_scan_may_start(cyw43_wifi_scan_active(&cyw43_state),
                                          s_scan_started_ms, now, OWLINK_RP2040_SCAN_STALE_MS);
  if (may_start)
  {
    s_scan_number++;
    number = s_scan_number;
    s_scan_count = 0U;
#if OWLINK_DEBUG_SCAN_TRACE
    s_trace_count = 0U;
#endif
    s_scan_started_ms = now;
    s_scan_state = RP2040_SCAN_RUNNING;
  }
  critical_section_exit(&s_crit);
  if (may_start)
  {
    started = (cyw43_wifi_scan(&cyw43_state, &opts, (void *)number, rp2040_scan_result) == 0);
    if (!started)
    {
      rp2040_scan_abandon();
    }
  }

  return started;
}

/* The end shows only as cyw43_wifi_scan_active() turning false: polled. */
static owlink_scan_poll_t rp2040_scan_poll(void *ctx)
{
  owlink_scan_poll_t result = OWLINK_SCAN_FAILED;
  bool active = cyw43_wifi_scan_active(&cyw43_state);
#if OWLINK_DEBUG_SCAN_TRACE
  bool trace = false;
  uint16_t trace_count = 0U;
#endif

  (void)ctx;
  critical_section_enter_blocking(&s_crit);
  if ((s_scan_state == RP2040_SCAN_RUNNING) && !active)
  {
    s_scan_state = RP2040_SCAN_DONE;
#if OWLINK_DEBUG_SCAN_TRACE
    trace = true;
    trace_count = s_trace_count;
    (void)memcpy(s_trace_out, s_trace, sizeof(s_trace_out));
#endif
  }
  if (s_scan_state == RP2040_SCAN_RUNNING)
  {
    result = OWLINK_SCAN_RUNNING;
  }
  else if (s_scan_state == RP2040_SCAN_DONE)
  {
    result = OWLINK_SCAN_DONE;
  }
  else
  {
    /* Abandoned or never started. */
  }
  critical_section_exit(&s_crit);
#if OWLINK_DEBUG_SCAN_TRACE
  if (trace)
  {
    rp2040_scan_trace_print(trace_count);
  }
#endif

  return result;
}

static bool rp2040_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
{
  bool found;

  (void)ctx;
  critical_section_enter_blocking(&s_crit);
  found = index < s_scan_count;
  if (found)
  {
    *out = s_scan[index];
  }
  critical_section_exit(&s_crit);

  return found;
}

static int32_t rp2040_link_code(void)
{
  return (int32_t)cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
}

/* beginNoBlock() first tears the station interface down, then starts the join; with the
 * port's WiFi.setTimeout(0) the core's join code makes no retries of its own. For a secured
 * network it returns as soon as the join has started, and WL_IDLE_STATUS when the core could
 * not start it (cyw43_wifi_join() failed: CYW43shim.cpp, WiFiClass.cpp). The manager never
 * passes an open network here (the port sets no_open_networks); the check keeps the core's
 * strlen(NULL) out of reach regardless. */
/* join() and join_bssid(): @p bssid NULL for any access point (the core copies it); the core
 * takes no channel hint. */
static bool rp2040_join_ap(const char *ssid, const char *password, const uint8_t *bssid)
{
  bool started = false;

  rp2040_scan_abandon();
  if (password != NULL)
  {
    started = (WiFi.beginNoBlock(ssid, rp2040_keep_password(password), bssid) != WL_IDLE_STATUS);
  }
  if (started)
  {
    owlink_cyw43_arm(&s_join);
  }
  else
  {
    owlink_cyw43_disarm(&s_join);
  }

  return started;
}

static bool rp2040_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  return rp2040_join_ap(ssid, password, NULL);
}

static bool rp2040_join_bssid(void *ctx, const char *ssid, const char *password,
                              const uint8_t bssid[6], uint8_t channel)
{
  (void)ctx;
  (void)channel;
  return rp2040_join_ap(ssid, password, bssid);
}

/* Leaving an association (the chip's link code JOIN): its disassociation event resets the
 * driver's join state, so the tracker reads LEAVING until the code falls to DOWN, and the
 * manager holds the next join meanwhile, on its own clock. No waiting here. */
static void rp2040_leave(void *ctx)
{
  (void)ctx;
  owlink_cyw43_leave(&s_join, rp2040_link_code() == (int32_t)CYW43_LINK_JOIN);
  rp2040_scan_abandon();
#if OWLINK_LWIP_ICMP_ON
  owlink_lwip_icmp_abandon();
#endif
#if OWLINK_LWIP_DNS_ON
  owlink_lwip_dns_abandon();
#endif
#if OWLINK_LWIP_HTTP_ON
  owlink_lwip_http_abandon();
#endif
  (void)WiFi.disconnect();
}

/* The core's WiFi.status() folds the three failure codes into one, so the port reads the
 * same two inputs it does: the chip's link code and the address. JOIN without an address is
 * JOINING (nothing public tells association from DHCP here). After a drop the core's
 * link-down hook clears the join state, so a drop is DOWN: LINK_LOST and a fresh join. */
static void rp2040_link_status(void *ctx, owlink_link_status_t *out)
{
  int32_t code = rp2040_link_code();

  (void)ctx;
  if (code == CYW43_LINK_JOIN)
  {
    code = (WiFi.localIP() != IPAddress(0U, 0U, 0U, 0U)) ? (int32_t)CYW43_LINK_UP
                                                          : (int32_t)CYW43_LINK_JOIN;
  }
  /* No DHCP check: beginNoBlock() always ends and begins the interface again, and
   * LwipIntfDev::begin() zeroes the address before it starts DHCP (LwipIntfDev.h), so an
   * address shows only once DHCP has granted it. */
  owlink_cyw43_link(&s_join, code, false, false, out);
  /* The internet probe's deadline: nothing stays open once the core stops reading. */
#if OWLINK_LWIP_DNS_ON
  owlink_lwip_dns_check((uint32_t)millis());
#endif
#if OWLINK_LWIP_HTTP_ON
  owlink_lwip_http_check((uint32_t)millis());
#endif
}

/* Power-cycle the chip: powerOff() leaves and powers it off; powerOn(false) powers it up
 * and reloads its firmware without rejoining (the manager joins). lwIP stays up. */
static void rp2040_radio_restart(void *ctx)
{
  (void)ctx;
  owlink_cyw43_disarm(&s_join);
  rp2040_scan_abandon();
  (void)WiFi.powerOff();
  (void)WiFi.powerOn(false);
}

static uint32_t rp2040_now_ms(void *ctx)
{
  (void)ctx;
  return (uint32_t)millis();
}

static uint32_t rp2040_rand32(void *ctx)
{
  (void)ctx;
  return rp2040.hwrand32();
}

static void rp2040_info(void *ctx, owlink_info_t *out)
{
  IPAddress ip = WiFi.localIP();

  (void)ctx;
  if (ip != IPAddress(0U, 0U, 0U, 0U))
  {
    out->has_ip = true;
    out->ip[0] = ip[0];
    out->ip[1] = ip[1];
    out->ip[2] = ip[2];
    out->ip[3] = ip[3];
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)WiFi.RSSI();
    out->has_channel = true;
    out->channel = (uint8_t)WiFi.channel();
    /* Zeroed first: the core ignores its ioctl's result (lwIP_CYW43.cpp). */
    uint8_t bssid[6] = {0U, 0U, 0U, 0U, 0U, 0U};
    (void)WiFi.BSSID(bssid);
    if (owlink_bssid_set(bssid))
    {
      out->has_bssid = true;
      (void)memcpy(out->bssid, bssid, sizeof(out->bssid));
    }
  }
}

#if OWLINK_LWIP_ICMP_ON || OWLINK_LWIP_DNS_ON || OWLINK_LWIP_HTTP_ON
/* The probe modules' hooks: s_crit, as for the scan. No lwIP lock (the core wraps every lwIP
 * call: holding one would deadlock), and no notify. */
static void rp2040_ping_lock(void *arg)
{
  (void)arg;
  critical_section_enter_blocking(&s_crit);
}

static void rp2040_ping_unlock(void *arg)
{
  (void)arg;
  critical_section_exit(&s_crit);
}
#endif

#if OWLINK_LWIP_ICMP_ON
/* An echo to @p target, or (0.0.0.0) to the station's gateway; false without one. The core
 * times the probe (@p timeout_ms unused). */
static bool rp2040_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  uint8_t to[4];
  bool sent = false;

  (void)ctx;
  (void)timeout_ms;
  (void)memcpy(to, target, sizeof(to));
  if ((to[0] == 0U) && (to[1] == 0U) && (to[2] == 0U) && (to[3] == 0U))
  {
    IPAddress gw = WiFi.gatewayIP();

    to[0] = gw[0];
    to[1] = gw[1];
    to[2] = gw[2];
    to[3] = gw[3];
  }
  if ((to[0] != 0U) || (to[1] != 0U) || (to[2] != 0U) || (to[3] != 0U))
  {
    sent = owlink_lwip_icmp_start(to);
  }

  return sent;
}

static owlink_probe_read_t rp2040_probe_read(void *ctx)
{
  (void)ctx;
  return owlink_lwip_icmp_read();
}
#endif

#if OWLINK_LWIP_DNS_ON || OWLINK_LWIP_HTTP_ON
/* The probe's DNS server, or (0.0.0.0) the station's; false without one. */
static bool rp2040_dns_server(const owlink_inet_probe_t *probe, uint8_t out[4])
{
  memcpy(out, probe->dns_server, 4U);
  if ((out[0] == 0U) && (out[1] == 0U) && (out[2] == 0U) && (out[3] == 0U))
  {
    IPAddress dns = WiFi.dnsIP();

    out[0] = dns[0];
    out[1] = dns[1];
    out[2] = dns[2];
    out[3] = dns[3];
  }

  return (out[0] != 0U) || (out[1] != 0U) || (out[2] != 0U) || (out[3] != 0U);
}
#endif

#if OWLINK_LWIP_DNS_ON
static bool rp2040_dns_start(void *ctx, const owlink_inet_probe_t *probe)
{
  uint8_t server[4];

  (void)ctx;
  return rp2040_dns_server(probe, server) &&
         owlink_lwip_dns_start(server, probe->host, probe->timeout_ms, (uint32_t)millis());
}

static owlink_probe_read_t rp2040_dns_read(void *ctx, int32_t *code)
{
  (void)ctx;
  return owlink_lwip_dns_read(code, (uint32_t)millis());
}
#endif

#if OWLINK_LWIP_HTTP_ON
static bool rp2040_http_start(void *ctx, const owlink_inet_probe_t *probe)
{
  uint8_t server[4];
  bool have = rp2040_dns_server(probe, server);

  (void)ctx;
  /* A strict IPv4 host needs no DNS server. */
  return (have || owlink_inet_ipv4_parse(probe->host, NULL)) &&
         owlink_lwip_http_start(server, probe->host, probe->path, probe->port,
                                probe->timeout_ms, (uint32_t)millis());
}

static owlink_probe_read_t rp2040_http_read(void *ctx, int32_t *code)
{
  (void)ctx;
  return owlink_lwip_http_read(code, (uint32_t)millis());
}
#endif

owlink_result_t owlink_arduino_port(owlink_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    if (!s_crit_ready)
    {
      critical_section_init(&s_crit); /* once: this function may run again */
      s_crit_ready = true;
    }
#if OWLINK_LWIP_ICMP_ON
    owlink_lwip_icmp_setup(rp2040_ping_lock, rp2040_ping_unlock, NULL, NULL);
#endif
#if OWLINK_LWIP_DNS_ON
    owlink_lwip_dns_setup(rp2040_ping_lock, rp2040_ping_unlock, NULL, NULL);
#endif
#if OWLINK_LWIP_HTTP_ON
    owlink_lwip_http_setup(rp2040_ping_lock, rp2040_ping_unlock, NULL, NULL);
#endif
    owlink_cyw43_disarm(&s_join);
    /* No retries inside the core's join code: the manager is the only owner. */
    WiFi.setTimeout(0);

    memset(port, 0, sizeof(*port));
    port->ctx = NULL;
    port->join = rp2040_join;
    port->leave = rp2040_leave;
    port->link_status = rp2040_link_status;
    port->radio_restart = rp2040_radio_restart;
    port->now_ms = rp2040_now_ms;
    port->rand32 = rp2040_rand32;
    port->info = rp2040_info;
    port->scan_start = rp2040_scan_start;
    port->scan_poll = rp2040_scan_poll;
    port->scan_entry = rp2040_scan_entry;
    port->join_bssid = rp2040_join_bssid;
#if OWLINK_LWIP_ICMP_ON
    port->probe_start = rp2040_probe_start;
    port->probe_read = rp2040_probe_read;
#endif
#if OWLINK_LWIP_DNS_ON
    port->dns_start = rp2040_dns_start;
    port->dns_read = rp2040_dns_read;
#endif
#if OWLINK_LWIP_HTTP_ON
    port->http_start = rp2040_http_start;
    port->http_read = rp2040_http_read;
#endif
    /* arduino-pico's CYW43 shim (CYW43shim.cpp, 6.5.0 and its master branch) calls strlen()
     * on the NULL password of an open network, which is undefined: join secured ones only. */
    port->no_open_networks = true;
    result = OWLINK_OK;
  }

  return result;
}

#endif /* ARDUINO_ARCH_RP2040 && !ARDUINO_ARCH_MBED */
