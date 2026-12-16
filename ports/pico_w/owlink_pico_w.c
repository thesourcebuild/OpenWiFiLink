/**
 * @file owlink_pico_w.c
 * @brief OpenWiFiLink port for the Pico SDK (see owlink_pico_w.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "lwip/netif.h"
#include "owlink_map.h"
#include "owlink_pico_w.h"

/* owlink_map.c uses these numbers: a driver that renumbers fails the build here. */
_Static_assert(CYW43_LINK_DOWN == OWLINK_CYW43_LINK_DOWN, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_JOIN == OWLINK_CYW43_LINK_JOIN, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_NOIP == OWLINK_CYW43_LINK_NOIP, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_UP == OWLINK_CYW43_LINK_UP, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_FAIL == OWLINK_CYW43_LINK_FAIL, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_NONET == OWLINK_CYW43_LINK_NONET, "cyw43 link codes changed");
_Static_assert(CYW43_LINK_BADAUTH == OWLINK_CYW43_LINK_BADAUTH,
               "cyw43 link codes changed");

/* Armed by join(): a fall back to DOWN before UP means the attempt ended. */
static owlink_cyw43_join_t s_join;

static bool pico_join(void *ctx, const char *ssid, const char *password)
{
  bool started;

  (void)ctx;
  /* Only starts the join: its progress shows in the link status. WPA2 AES. */
  started = (cyw43_arch_wifi_connect_async(ssid, password, CYW43_AUTH_WPA2_AES_PSK) == 0);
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

static void pico_leave(void *ctx)
{
  (void)ctx;
  owlink_cyw43_disarm(&s_join);
  (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
}

static void pico_link_status(void *ctx, owlink_link_status_t *out)
{
  (void)ctx;
  /* Cheap: the driver's join state and the netif flags, no bus traffic. */
  owlink_cyw43_link(&s_join, (int32_t)cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA),
                    out);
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
  owlink_cyw43_disarm(&s_join);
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
  const ip4_addr_t *addr;
  int32_t rssi = 0;

  (void)ctx;
  cyw43_arch_lwip_begin();
  /* UP checks the netif and its address; a removed netif may still hold the old one. */
  if (cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP)
  {
    addr = netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]);
    out->has_ip = true;
    out->ip[0] = ip4_addr1(addr);
    out->ip[1] = ip4_addr2(addr);
    out->ip[2] = ip4_addr3(addr);
    out->ip[3] = ip4_addr4(addr);
  }
  cyw43_arch_lwip_end();

  if (out->has_ip && (cyw43_wifi_get_rssi(&cyw43_state, &rssi) == 0))
  {
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)rssi;
  }
}

void owlink_pico_w_port(owlink_port_t *port)
{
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
    port->lock = NULL;
    port->unlock = NULL;
    port->info = pico_info;
  }
}
