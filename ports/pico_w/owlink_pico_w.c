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
#if LWIP_DHCP
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#endif
#include "owlink_map.h"
#include "owlink_pico_w.h"

#if OWLINK_PICO_W_FREERTOS
#include "semphr.h"
#if !defined(configSUPPORT_STATIC_ALLOCATION) || (configSUPPORT_STATIC_ALLOCATION != 1)
#error "OpenWiFiLink's Pico W port under FreeRTOS needs #define configSUPPORT_STATIC_ALLOCATION 1 in FreeRTOSConfig.h (its lock is a static mutex). The application then provides the idle and timer tasks' memory, or sets #define configKERNEL_PROVIDED_STATIC_MEMORY 1 (FreeRTOS-Kernel V11.1.0 or later)."
#endif
#if !defined(LWIP_NETIF_EXT_STATUS_CALLBACK) || (LWIP_NETIF_EXT_STATUS_CALLBACK != 1)
#error "OpenWiFiLink's Pico W port under FreeRTOS needs #define LWIP_NETIF_EXT_STATUS_CALLBACK 1 in lwipopts.h (owlink_pico_w_notify_task() wakes the task on the station's link and address changes)."
#endif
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

/* Armed by join(): a fall back to DOWN before UP means the attempt ended. It also keeps a
 * previous network's address from counting as a new one's (owlink_map.h). Read and changed
 * only under cyw43_arch_lwip_begin(), since info() may run in any task under FreeRTOS (and
 * owlink_pico_w_port() runs before the manager polls). */
static owlink_cyw43_join_t s_join;

#if OWLINK_PICO_W_FREERTOS
/* The manager's lock: a static mutex, created once (a second owlink_pico_w_port() keeps it). */
static StaticSemaphore_t s_mutex_buf;
static SemaphoreHandle_t s_mutex = NULL;

/* The task owlink_pico_w_notify_task() named: woken on the station netif's changes. */
static TaskHandle_t s_notify_task = NULL;
static netif_ext_callback_t s_netif_cb;
static bool s_netif_cb_added = false; /* under the lwIP core lock */
#endif

/* Under cyw43_arch_lwip_begin(): the station's link code, and whether DHCP runs on its
 * netif and has bound the address. lwIP keeps the address across a link-down and asks for
 * it again at each link-up, so only a bound lease shows the address is this network's. */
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
static bool pico_join(void *ctx, const char *ssid, const char *password)
{
  struct netif *netif = &cyw43_state.netif[CYW43_ITF_STA];
  bool started;

  (void)ctx;
  /* A link still flagged up (the event didn't come within the manager's leave_timeout_ms):
   * take it down as the driver does on the event (cyw43_cb_tcpip_set_link_down()), so only
   * this join's link-up counts. Until then cyw43_tcpip_link_status() would still show the old
   * link and its lease as UP (also after a same-SSID change of password). A removed netif has
   * its flags cleared, so this skips it. */
  cyw43_arch_lwip_begin();
  owlink_cyw43_arm(&s_join, ssid);
  if (netif_is_link_up(netif))
  {
    netif_set_link_down(netif);
  }
  cyw43_arch_lwip_end();
  /* Only starts the join: its progress shows in the link status. WPA2 AES (open when the
   * password is NULL: the SDK picks the auth then). */
  started = (cyw43_arch_wifi_connect_async(ssid, password, CYW43_AUTH_WPA2_AES_PSK) == 0);
  if (!started)
  {
    cyw43_arch_lwip_begin();
    owlink_cyw43_disarm(&s_join);
    cyw43_arch_lwip_end();
  }

  return started;
}

static void pico_leave(void *ctx)
{
  bool associated;

  (void)ctx;
  /* Leaving an association (the netif link up): its disassociation event will come. */
  cyw43_arch_lwip_begin();
  associated = (netif_is_link_up(&cyw43_state.netif[CYW43_ITF_STA]) != 0U);
  owlink_cyw43_leave(&s_join, associated);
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
  const ip4_addr_t *addr;
  int32_t rssi = 0;
  int32_t code;
  bool dhcp_running;
  bool dhcp_bound;

  (void)ctx;
  cyw43_arch_lwip_begin();
  /* UP checks the netif and its address; a removed netif may still hold the old one. The
   * address shows only when it counts as this network's, as for the link status. */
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
  cyw43_arch_lwip_end();

  if (out->has_ip && (cyw43_wifi_get_rssi(&cyw43_state, &rssi) == 0))
  {
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)rssi;
  }
}

#if OWLINK_PICO_W_FREERTOS
static void pico_lock(void *ctx)
{
  (void)ctx;
  (void)xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void pico_unlock(void *ctx)
{
  (void)ctx;
  (void)xSemaphoreGive(s_mutex);
}

/* lwIP's netif callback, in task context with lwIP's core lock held. lwIP combines the
 * reasons in one call, so they are tested as bits. LWIP_NSC_IPV4_ADDR_VALID matters: a DHCP
 * bind of the same address as before reports only that one, and it is what ends NO_IP after a
 * join of another network. The old network's disassociation is a link change, so the end of
 * LEAVING wakes the task too. A failed join (wrong password, no network) leaves the netif
 * alone: the next poll, at most poll_period_ms later, sees it. */
static void pico_netif_changed(struct netif *netif, netif_nsc_reason_t reason,
                               const netif_ext_callback_args_t *args)
{
  const netif_nsc_reason_t wake_on =
      (netif_nsc_reason_t)(LWIP_NSC_LINK_CHANGED | LWIP_NSC_STATUS_CHANGED |
                           LWIP_NSC_IPV4_ADDRESS_CHANGED | LWIP_NSC_IPV4_SETTINGS_CHANGED |
                           LWIP_NSC_IPV4_ADDR_VALID | LWIP_NSC_NETIF_ADDED |
                           LWIP_NSC_NETIF_REMOVED);
  TaskHandle_t task;

  (void)args;
  if ((netif == &cyw43_state.netif[CYW43_ITF_STA]) && ((reason & wake_on) != 0U))
  {
    taskENTER_CRITICAL();
    task = s_notify_task;
    taskEXIT_CRITICAL();
    if (task != NULL)
    {
      (void)xTaskNotifyGive(task);
    }
  }
}

void owlink_pico_w_notify_task(TaskHandle_t task)
{
  taskENTER_CRITICAL();
  s_notify_task = task;
  taskEXIT_CRITICAL();

  /* The check and the registration under one hold of the core lock: added twice, the entry
   * would point at itself and lwIP would loop in netif_invoke_ext_callback(). */
  cyw43_arch_lwip_begin();
  if (!s_netif_cb_added)
  {
    netif_add_ext_callback(&s_netif_cb, pico_netif_changed);
    s_netif_cb_added = true;
  }
  cyw43_arch_lwip_end();
}
#endif

void owlink_pico_w_port(owlink_port_t *port)
{
  if (port != NULL)
  {
#if OWLINK_PICO_W_FREERTOS
    if (s_mutex == NULL)
    {
      s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
    }
#endif
    (void)memset(port, 0, sizeof(*port));
    owlink_cyw43_disarm(&s_join);
    port->ctx = NULL;
    port->join = pico_join;
    port->leave = pico_leave;
    port->link_status = pico_link_status;
    port->radio_restart = pico_radio_restart;
    port->now_ms = pico_now_ms;
    port->rand32 = pico_rand32;
#if OWLINK_PICO_W_FREERTOS
    port->lock = pico_lock;
    port->unlock = pico_unlock;
#else
    port->lock = NULL; /* bare metal: the superloop polls and reads the status */
    port->unlock = NULL;
#endif
    port->info = pico_info;
  }
}
