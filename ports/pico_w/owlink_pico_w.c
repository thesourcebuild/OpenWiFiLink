/**
 * @file owlink_pico_w.c
 * @brief OpenWiFiLink port for the Pico SDK (see owlink_pico_w.h): the setup, the wake hook,
 *        the health probe's glue, the clock and the random numbers. The link functions are in
 *        owlink_pico_w_radio.c, the scan in owlink_pico_w_scan.c.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "lwip/netif.h"
#include "probes/lwip/owlink_lwip_icmp.h"
#include "owlink_map.h"
#include "owlink_pico_w.h"
#include "owlink_pico_w_internal.h"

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

#if OWLINK_PICO_W_WAKE
/* The wake hook (owlink_pico_w_set_wake()) and lwIP's netif callback that calls it, all
 * under the lwIP core lock (cyw43_arch_lwip_begin(); the callback runs with it held). */
static owlink_wake_fn_t s_wake_fn = NULL;
static void *s_wake_arg = NULL;
static netif_ext_callback_t s_netif_cb;
static bool s_netif_cb_added = false;
#endif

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

#if OWLINK_LWIP_ICMP_ON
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
    sent = owlink_lwip_icmp_start(to);
  }
  cyw43_arch_lwip_end();

  return sent;
}

static owlink_probe_read_t pico_probe_read(void *ctx)
{
  (void)ctx;
  return owlink_lwip_icmp_read();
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
    owlink_cyw43_disarm(&owlink_pico_w_tracker);
    port->ctx = NULL;
    port->join = owlink_pico_w_join;
    port->leave = owlink_pico_w_leave;
    port->link_status = owlink_pico_w_link_status;
    port->radio_restart = owlink_pico_w_radio_restart;
    port->now_ms = pico_now_ms;
    port->rand32 = pico_rand32;
    port->info = owlink_pico_w_info;
    port->scan_start = owlink_pico_w_scan_start;
    port->scan_poll = owlink_pico_w_scan_poll;
    port->scan_entry = owlink_pico_w_scan_entry;
    port->join_bssid = owlink_pico_w_join_bssid;
#if OWLINK_LWIP_ICMP_ON
#if OWLINK_PICO_W_WAKE
    owlink_lwip_icmp_setup(pico_ping_lock, pico_ping_unlock, pico_ping_notify, NULL);
#else
    owlink_lwip_icmp_setup(pico_ping_lock, pico_ping_unlock, NULL, NULL);
#endif
    port->probe_start = pico_probe_start;
    port->probe_read = pico_probe_read;
#endif
    result = OWLINK_OK;
  }

  return result;
}
