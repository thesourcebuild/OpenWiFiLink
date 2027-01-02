/**
 * @file owlink_pico_w_radio.c
 * @brief The Pico SDK port's link functions (see owlink_pico_w.h): join, join by BSSID, leave,
 *        link status, radio restart and info, with the join tracker (owlink_map.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <string.h>
#include "pico/cyw43_arch.h"
#include "pico/time.h"
#include "lwip/netif.h"
#if LWIP_DHCP
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#endif
#include "probes/lwip/owlink_lwip_icmp.h"
#include "owlink_map.h"
#include "owlink_pico_w_internal.h"

/* Armed by join(): a fall back to DOWN before UP means the attempt ended (owlink_map.h). Read
 * and changed only under cyw43_arch_lwip_begin(), since info() may run in any task under an
 * RTOS (and owlink_pico_w_port() runs before the manager polls). */
owlink_cyw43_join_t owlink_pico_w_tracker;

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

/* join() and join_bssid(): @p bssid NULL for any access point. */
static bool pico_join_ap(const char *ssid, const char *password, const uint8_t *bssid)
{
  struct netif *netif = &cyw43_state.netif[CYW43_ITF_STA];
  bool started;

  /* A link still flagged up (the event didn't come within the manager's leave_timeout_ms):
   * take it down as the driver does on the event (cyw43_cb_tcpip_set_link_down()), so only
   * this join's link-up counts. Until then cyw43_tcpip_link_status() would still show the old
   * link and its lease as UP (also after a same-SSID change of password). A removed netif has
   * its flags cleared, so this skips it. */
  cyw43_arch_lwip_begin();
  owlink_pico_w_scan_abandon_locked();
  owlink_cyw43_arm(&owlink_pico_w_tracker);
  if (netif_is_link_up(netif))
  {
    netif_set_link_down(netif);
  }
  cyw43_arch_lwip_end();
  /* Only starts the join: its progress shows in the link status. WPA2 AES (open when the
   * password is NULL). By BSSID the driver's own call, without the channel hint: with one,
   * the CYW43439 finds no network (-2) at once (seen on a Pico W, SDK 2.3.0). */
  if (bssid == NULL)
  {
    started = (cyw43_arch_wifi_connect_async(ssid, password, CYW43_AUTH_WPA2_AES_PSK) == 0);
  }
  else
  {
    uint32_t auth = (password != NULL) ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;

    started = (cyw43_wifi_join(&cyw43_state, strlen(ssid), (const uint8_t *)ssid,
                               (password != NULL) ? strlen(password) : 0U,
                               (const uint8_t *)password, auth, bssid,
                               CYW43_CHANNEL_NONE) == 0);
  }
  if (!started)
  {
    cyw43_arch_lwip_begin();
    owlink_cyw43_disarm(&owlink_pico_w_tracker);
    cyw43_arch_lwip_end();
  }

  return started;
}

bool owlink_pico_w_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  return pico_join_ap(ssid, password, NULL);
}

bool owlink_pico_w_join_bssid(void *ctx, const char *ssid, const char *password,
                              const uint8_t bssid[6], uint8_t channel)
{
  (void)ctx;
  (void)channel; /* no hint: see pico_join_ap() */
  return pico_join_ap(ssid, password, bssid);
}

/* No waiting here: leave() of an association marks the tracker leaving (its
 * CYW43_EV_DISASSOC will come and reset the driver's join state), link_status() then reads
 * LEAVING until the code falls to DOWN, and the manager holds the next join meanwhile, on its
 * own clock (leave_timeout_ms). */
void owlink_pico_w_leave(void *ctx)
{
  bool associated;

  (void)ctx;
  /* Leaving an association (the netif link up): its disassociation event will come. */
  cyw43_arch_lwip_begin();
  associated = (netif_is_link_up(&cyw43_state.netif[CYW43_ITF_STA]) != 0U);
  owlink_cyw43_leave(&owlink_pico_w_tracker, associated);
  owlink_pico_w_scan_abandon_locked();
#if OWLINK_LWIP_ICMP_ON
  owlink_lwip_icmp_abandon();
#endif
  owlink_pico_w_inet_abandon_locked();
  cyw43_arch_lwip_end();
  (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
}

void owlink_pico_w_link_status(void *ctx, owlink_link_status_t *out)
{
  int32_t code;
  bool dhcp_running;
  bool dhcp_bound;

  (void)ctx;
  /* Cheap: the driver's join state, the netif flags and the DHCP state, no bus traffic. */
  cyw43_arch_lwip_begin();
  code = pico_read_locked(&dhcp_running, &dhcp_bound);
  owlink_cyw43_link(&owlink_pico_w_tracker, code, dhcp_running, dhcp_bound, out);
  owlink_pico_w_inet_check_locked(); /* nothing stays open once the core stops reading */
  cyw43_arch_lwip_end();
}

/* Power-cycle the chip: cyw43_deinit() drives WL_REG_ON low and resets the driver (lwIP and
 * the async context stay up; the netif is removed, so connections bound to its address
 * end, while a listen PCB on any address survives); enabling station mode powers it up and
 * reloads its firmware. A chip that doesn't come back fails the next join(); the driver then
 * keeps the bus it claimed for the failed bring-up, so it can't recover without a reset
 * (georgerobotics/cyw43-driver#181). */
void owlink_pico_w_radio_restart(void *ctx)
{
  (void)ctx;
  cyw43_arch_lwip_begin();
  /* The driver is reset: no event of the old one follows. */
  owlink_cyw43_disarm(&owlink_pico_w_tracker);
  owlink_pico_w_scan_abandon_locked();
  cyw43_arch_lwip_end();
  cyw43_deinit(&cyw43_state);
  cyw43_arch_enable_sta_mode();
}

void owlink_pico_w_info(void *ctx, owlink_info_t *out)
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
  if (owlink_cyw43_counts_up(&owlink_pico_w_tracker, code, dhcp_running, dhcp_bound))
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
    /* The channel the radio is tuned to: the station's, unless a scan of ours runs. Zeroed
     * first: the driver ignores the ioctl's status. */
    if (owlink_pico_w_scan_quiet_locked(to_ms_since_boot(get_absolute_time())))
    {
      uint8_t buf[4] = {0U, 0U, 0U, 0U};
      uint32_t ch;

      (void)cyw43_ioctl(&cyw43_state, CYW43_IOCTL_GET_CHANNEL, sizeof(buf), buf, CYW43_ITF_STA);
      ch = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) | ((uint32_t)buf[2] << 16) |
           ((uint32_t)buf[3] << 24);
      if ((ch >= 1U) && (ch <= 14U))
      {
        out->has_channel = true;
        out->channel = (uint8_t)ch;
      }
    }
  }
  cyw43_arch_lwip_end();
}
