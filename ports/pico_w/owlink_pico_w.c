/**
 * @file owlink_pico_w.c
 * @brief OpenWiFiLink port for the Pico SDK (see owlink_pico_w.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "lwip/netif.h"
#if LWIP_DHCP
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#endif
#include "owlink_lwip_ping.h"
#include "owlink_map.h"
#include "owlink_pico_w.h"

/* The wake hook needs lwIP's netif callback (lwipopts.h). */
#if defined(LWIP_NETIF_EXT_STATUS_CALLBACK) && (LWIP_NETIF_EXT_STATUS_CALLBACK == 1)
#define OWLINK_PICO_W_WAKE 1
#else
#define OWLINK_PICO_W_WAKE 0
#endif

/* owlink_map.c uses these numbers: a driver that renumbers fails the build here. */
_Static_assert(CYW43_LINK_DOWN == OWLINK_CYW43_LINK_DOWN, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_JOIN == OWLINK_CYW43_LINK_JOIN, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_NOIP == OWLINK_CYW43_LINK_NOIP, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_UP == OWLINK_CYW43_LINK_UP, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_FAIL == OWLINK_CYW43_LINK_FAIL, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_NONET == OWLINK_CYW43_LINK_NONET, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_BADAUTH == OWLINK_CYW43_LINK_BADAUTH,
               "cyw43 link codes changed");

/* Armed by join(): a fall back to DOWN before UP means the attempt ended (owlink_map.h). Read
 * and changed only under cyw43_arch_lwip_begin(), since info() may run in any task under an
 * RTOS (and owlink_pico_w_port() runs before the manager polls). */
static owlink_cyw43_join_t s_join;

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

#if OWLINK_PICO_W_WAKE
/* The wake hook (owlink_pico_w_set_wake()) and lwIP's netif callback that calls it, all
 * under the lwIP core lock (cyw43_arch_lwip_begin(); the callback runs with it held). */
static owlink_wake_fn_t s_wake_fn = NULL;
static void *s_wake_arg = NULL;
static netif_ext_callback_t s_netif_cb;
static bool s_netif_cb_added = false;
#endif

/* Under cyw43_arch_lwip_begin(): the station's link code, and whether DHCP runs on its
 * netif and has bound the address. lwIP keeps the address across a link-down and asks for
 * it again at each link-up, so only a bound lease shows the network has confirmed it. */
static int32_t pico_read_locked(bool *dhcp_running, bool *dhcp_bound)
{
#if LWIP_DHCP
  struct netif *netif = &cyw43_state.netif[CYW43_ITF_STA];
  const struct dhcp *dhcp = netif_dhcp_data(netif);

  *dhcp_running = (dhcp != NULL) && (dhcp->state != DHCP_STATE_OFF);
  *dhcp_bound = (dhcp_supplied_address(netif) != 0U);
#else
  *dhcp_running = false;
  *dhcp_bound = false;
#endif

  return (int32_t)cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
}

/* No waiting here: leave() of an association marks the tracker leaving (its
 * CYW43_EV_DISASSOC will come and reset the driver's join state), link_status() then reads
 * LEAVING until the code falls to DOWN, and the manager holds the next join meanwhile, on its
 * own clock (leave_timeout_ms). */
/* Under cyw43_arch_lwip_begin(): a scan still running is abandoned (its results dropped). */
static void pico_scan_abandon_locked(void)
{
  if (s_scan_state == PICO_SCAN_RUNNING)
  {
    s_scan_number++;
    s_scan_state = PICO_SCAN_IDLE;
  }
}

/* join() and join_bssid(): @p bssid NULL for any access point; @p channel 0 for no hint. */
static bool pico_join_ap(const char *ssid, const char *password, const uint8_t *bssid,
                         uint8_t channel)
{
  struct netif *netif = &cyw43_state.netif[CYW43_ITF_STA];
  bool started;

  /* A link still flagged up (the event didn't come within the manager's leave_timeout_ms):
   * take it down as the driver does on the event (cyw43_cb_tcpip_set_link_down()), so only
   * this join's link-up counts. Until then cyw43_tcpip_link_status() would still show the old
   * link and its lease as UP (also after a same-SSID change of password). A removed netif has
   * its flags cleared, so this skips it. */
  cyw43_arch_lwip_begin();
  pico_scan_abandon_locked();
  owlink_cyw43_arm(&s_join);
  if (netif_is_link_up(netif))
  {
    netif_set_link_down(netif);
  }
  cyw43_arch_lwip_end();
  /* Only starts the join: its progress shows in the link status. WPA2 AES (open when the
   * password is NULL). By BSSID the driver's own call, which takes the channel hint the arch
   * helper doesn't pass. */
  if (bssid == NULL)
  {
    started = (cyw43_arch_wifi_connect_async(ssid, password, CYW43_AUTH_WPA2_AES_PSK) == 0);
  }
  else
  {
    uint32_t hint = (channel != 0U) ? (uint32_t)channel : CYW43_CHANNEL_NONE;
    uint32_t auth = (password != NULL) ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;

    started = (cyw43_wifi_join(&cyw43_state, strlen(ssid), (const uint8_t *)ssid,
                               (password != NULL) ? strlen(password) : 0U,
                               (const uint8_t *)password, auth, bssid, hint) == 0);
  }
  if (!started)
  {
    cyw43_arch_lwip_begin();
    owlink_cyw43_disarm(&s_join);
    cyw43_arch_lwip_end();
  }

  return started;
}

static bool pico_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  return pico_join_ap(ssid, password, NULL, 0U);
}

static bool pico_join_bssid(void *ctx, const char *ssid, const char *password,
                            const uint8_t bssid[6], uint8_t channel)
{
  (void)ctx;
  return pico_join_ap(ssid, password, bssid, channel);
}

static void pico_leave(void *ctx)
{
  bool associated;

  (void)ctx;
  /* Leaving an association (the netif link up): its disassociation event will come. */
  cyw43_arch_lwip_begin();
  associated = (netif_is_link_up(&cyw43_state.netif[CYW43_ITF_STA]) != 0U);
  owlink_cyw43_leave(&s_join, associated);
  pico_scan_abandon_locked();
#if OWLINK_LWIP_PING_ON
  owlink_lwip_ping_abandon();
#endif
  cyw43_arch_lwip_end();
  (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
}

static void pico_link_status(void *ctx, owlink_link_status_t *out)
{
  int32_t code;
  bool dhcp_running;
  bool dhcp_bound;

  (void)ctx;
  /* Cheap: the driver's join state, the netif flags and the DHCP state, no bus traffic. */
  cyw43_arch_lwip_begin();
  code = pico_read_locked(&dhcp_running, &dhcp_bound);
  owlink_cyw43_link(&s_join, code, dhcp_running, dhcp_bound, out);
  cyw43_arch_lwip_end();
}

/* Power-cycle the chip: cyw43_deinit() drives WL_REG_ON low and resets the driver (lwIP and
 * the async context stay up; the netif is removed, so connections bound to its address
 * end, while a listen PCB on any address survives); enabling station mode powers it up and
 * reloads its firmware. A chip that doesn't come back fails the next join(); the driver then
 * keeps the bus it claimed for the failed bring-up, so it can't recover without a reset
 * (georgerobotics/cyw43-driver#181). */
static void pico_radio_restart(void *ctx)
{
  (void)ctx;
  cyw43_arch_lwip_begin();
  owlink_cyw43_disarm(&s_join); /* the driver is reset: no event of the old one follows */
  pico_scan_abandon_locked();
  cyw43_arch_lwip_end();
  cyw43_deinit(&cyw43_state);
  cyw43_arch_enable_sta_mode();
}

static uint32_t pico_now_ms(void *ctx)
{
  (void)ctx;
  return to_ms_since_boot(get_absolute_time());
}

static uint32_t pico_rand32(void *ctx)
{
  (void)ctx;
  return get_rand_32();
}

static void pico_info(void *ctx, owlink_info_t *out)
{
  uint8_t bssid[6] = {0U, 0U, 0U, 0U, 0U, 0U};
  const ip4_addr_t *addr;
  int32_t rssi = 0;
  int32_t code;
  bool dhcp_running;
  bool dhcp_bound;

  (void)ctx;
  cyw43_arch_lwip_begin();
  /* UP checks the netif and its address; a removed netif may still hold the old one. The
   * address shows only once DHCP has confirmed it, as for the link status. */
  code = pico_read_locked(&dhcp_running, &dhcp_bound);
  if (owlink_cyw43_counts_up(&s_join, code, dhcp_running, dhcp_bound))
  {
    addr = netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]);
    out->has_ip = true;
    out->ip[0] = ip4_addr1(addr);
    out->ip[1] = ip4_addr2(addr);
    out->ip[2] = ip4_addr3(addr);
    out->ip[3] = ip4_addr4(addr);
  }
  /* The RSSI and the access point: ioctls, read under this lock only while the station is up.
   * cyw43_deinit() (a radio restart) takes the same lock, so it can't come between the check
   * and the reads, and no ioctl goes to a chip it powered off. */
  if (out->has_ip && ((cyw43_state.itf_state & (1U << CYW43_ITF_STA)) != 0U))
  {
    if (cyw43_wifi_get_rssi(&cyw43_state, &rssi) == 0)
    {
      out->has_rssi = true;
      out->rssi_dbm = (int16_t)rssi;
    }
    if ((cyw43_wifi_get_bssid(&cyw43_state, bssid) == 0) && owlink_bssid_set(bssid))
    {
      out->has_bssid = true;
      (void)memcpy(out->bssid, bssid, sizeof(out->bssid));
    }
  }
  cyw43_arch_lwip_end();
}

#if OWLINK_PICO_W_WAKE
/* lwIP's netif callback, with lwIP's core lock held: in an interrupt or a task, by the
 * cyw43 arch mode (owlink_pico_w.h), and also inside the port's own calls. lwIP combines the
 * reasons in one call, so they are tested as bits. LWIP_NSC_IPV4_ADDR_VALID matters: a DHCP
 * bind of the same address as before reports only that one, and it is what ends NO_IP after
 * a rejoin. The old network's disassociation is a link change, so the end of LEAVING wakes
 * the task too. A failed join (wrong password, no network) leaves the netif alone: the next
 * poll, at most poll_period_ms later, sees it. */
static void pico_netif_changed(struct netif *netif, netif_nsc_reason_t reason,
                               const netif_ext_callback_args_t *args)
{
  const netif_nsc_reason_t wake_on =
      (netif_nsc_reason_t)(LWIP_NSC_LINK_CHANGED | LWIP_NSC_STATUS_CHANGED |
                           LWIP_NSC_IPV4_ADDRESS_CHANGED | LWIP_NSC_IPV4_SETTINGS_CHANGED |
                           LWIP_NSC_IPV4_ADDR_VALID | LWIP_NSC_NETIF_ADDED |
                           LWIP_NSC_NETIF_REMOVED);

  (void)args;
  if ((netif == &cyw43_state.netif[CYW43_ITF_STA]) && ((reason & wake_on) != 0U) &&
      (s_wake_fn != NULL))
  {
    s_wake_fn(s_wake_arg);
  }
}
#endif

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
static bool pico_scan_start(void *ctx)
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
static owlink_scan_poll_t pico_scan_poll(void *ctx)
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

static bool pico_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out)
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

#if OWLINK_LWIP_PING_ON
/* The probe module's hooks: lwIP's own lock (recursive in every arch mode, and held when the
 * reply arrives), and the wake hook when a probe ends. */
static void pico_ping_lock(void *arg)
{
  (void)arg;
  cyw43_arch_lwip_begin();
}

static void pico_ping_unlock(void *arg)
{
  (void)arg;
  cyw43_arch_lwip_end();
}

#if OWLINK_PICO_W_WAKE
static void pico_ping_notify(void *arg)
{
  (void)arg;
  if (s_wake_fn != NULL)
  {
    s_wake_fn(s_wake_arg);
  }
}
#endif

/* An echo to @p target, or (0.0.0.0) to the station's gateway; false without one. The core
 * times the probe (@p timeout_ms unused). */
static bool pico_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  uint8_t to[4];
  bool sent = false;

  (void)ctx;
  (void)timeout_ms;
  cyw43_arch_lwip_begin();
  (void)memcpy(to, target, sizeof(to));
  if ((to[0] == 0U) && (to[1] == 0U) && (to[2] == 0U) && (to[3] == 0U))
  {
    const ip4_addr_t *gw = netif_ip4_gw(&cyw43_state.netif[CYW43_ITF_STA]);

    to[0] = ip4_addr1(gw);
    to[1] = ip4_addr2(gw);
    to[2] = ip4_addr3(gw);
    to[3] = ip4_addr4(gw);
  }
  if ((to[0] != 0U) || (to[1] != 0U) || (to[2] != 0U) || (to[3] != 0U))
  {
    sent = owlink_lwip_ping_start(to);
  }
  cyw43_arch_lwip_end();

  return sent;
}

static owlink_probe_read_t pico_probe_read(void *ctx)
{
  (void)ctx;
  return owlink_lwip_ping_read();
}
#endif

owlink_result_t owlink_pico_w_set_wake(owlink_wake_fn_t fn, void *arg)
{
  owlink_result_t result = OWLINK_ERR_UNSUPPORTED;

#if OWLINK_PICO_W_WAKE
  /* The hook and the registration under one hold of the core lock: added twice, the
   * callback entry would point at itself and lwIP would loop in
   * netif_invoke_ext_callback(). */
  cyw43_arch_lwip_begin();
  s_wake_fn = fn;
  s_wake_arg = (fn != NULL) ? arg : NULL;
  if (!s_netif_cb_added)
  {
    netif_add_ext_callback(&s_netif_cb, pico_netif_changed);
    s_netif_cb_added = true;
  }
  cyw43_arch_lwip_end();
  result = OWLINK_OK;
#else
  (void)fn;
  (void)arg;
#endif

  return result;
}

owlink_result_t owlink_pico_w_port(owlink_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    (void)memset(port, 0, sizeof(*port));
    owlink_cyw43_disarm(&s_join);
    port->ctx = NULL;
    port->join = pico_join;
    port->leave = pico_leave;
    port->link_status = pico_link_status;
    port->radio_restart = pico_radio_restart;
    port->now_ms = pico_now_ms;
    port->rand32 = pico_rand32;
    port->info = pico_info;
    port->scan_start = pico_scan_start;
    port->scan_poll = pico_scan_poll;
    port->scan_entry = pico_scan_entry;
    port->join_bssid = pico_join_bssid;
#if OWLINK_LWIP_PING_ON
#if OWLINK_PICO_W_WAKE
    owlink_lwip_ping_setup(pico_ping_lock, pico_ping_unlock, pico_ping_notify, NULL);
#else
    owlink_lwip_ping_setup(pico_ping_lock, pico_ping_unlock, NULL, NULL);
#endif
    port->probe_start = pico_probe_start;
    port->probe_read = pico_probe_read;
#endif
    result = OWLINK_OK;
  }

  return result;
}
