/**
 * @file owlink_prov_lwip.h
 * @brief The setup page's network interface over lwIP's raw API (Pico SDK, arduino-pico): a
 *        listening TCP PCB, 3 connections and UDP PCBs for DNS and DHCP, all bound to the access
 *        point's netif. Built with OWLINK_PROV_LWIP (the Pico CMake) or on arduino-pico, when
 *        lwIP has LWIP_TCP and LWIP_UDP (OWLINK_PROV_LWIP_ON).
 *
 * Each operation runs as one unit in lwIP's context through the platform's run hook. The
 * client closes first, so the board keeps no TIME_WAIT. docs/provisioning.md#lwip
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_LWIP_H
#define OWLINK_PROV_LWIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "extensions/provisioning/owlink_prov.h"

#if defined(OWLINK_PROV_LWIP) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED))
#include "lwip/opt.h"
#if LWIP_TCP && LWIP_UDP
#define OWLINK_PROV_LWIP_ON 1
#endif
#endif
#ifndef OWLINK_PROV_LWIP_ON
#define OWLINK_PROV_LWIP_ON 0
#endif

#if OWLINK_PROV_LWIP_ON

#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The datagrams kept for each service between two reads (the newest dropped when full). */
#define OWLINK_PROV_LWIP_UDP_QUEUE 4U

/** Work to run in lwIP's context. */
typedef void (*owlink_prov_lwip_fn_t)(void *arg);

/** The platform's hook: @p fn(@p arg) as one unit in lwIP's context (Pico SDK: between
 *  cyw43_arch_lwip_begin() and _end()). */
typedef void (*owlink_prov_lwip_run_t)(void *ctx, owlink_prov_lwip_fn_t fn, void *arg);

struct owlink_prov_lwip;

/** A connection's slot (lwIP's context only). */
typedef struct
{
  struct owlink_prov_lwip *owner;
  struct tcp_pcb *pcb; /* NULL once closed */
  struct pbuf *chain;  /* received, not read yet */
  uint8_t state;
  bool ending;         /* end() called */
  bool fin;            /* the client's FIN came */
  uint32_t unacked;    /* bytes written, not acknowledged */
  uint32_t end_ms;
  uint32_t ack_ms;     /* when the last byte was acknowledged after end() */
} owlink_prov_lwip_slot_t;

/** The connections since init: accepted, refused (all slots busy), closed (the client first),
 *  aborted (no close in time, or close()), reset (by the client, or lwIP reclaiming it). */
typedef struct
{
  uint32_t accepted;
  uint32_t refused;
  uint32_t closed;
  uint32_t aborted;
  uint32_t reset;
} owlink_prov_lwip_stats_t;

/** The interface's settings. */
typedef struct
{
  owlink_prov_lwip_run_t run;   /**< required */
  void *run_ctx;
  uint32_t (*now_ms)(void *ctx); /**< required: a millisecond clock */
  void *now_ctx;
  uint16_t http_port;           /**< 0: 80 */
  uint16_t dns_port;            /**< 0: 53 */
  uint16_t dhcp_port;           /**< 0: 67 */
} owlink_prov_lwip_config_t;

/** The interface (static, the application's or the port's). */
typedef struct owlink_prov_lwip
{
  owlink_prov_lwip_config_t cfg;
  struct netif *netif; /* the access point's, before open() */
  struct tcp_pcb *listen;
  struct udp_pcb *udp[2];
  struct pbuf *queue[2][OWLINK_PROV_LWIP_UDP_QUEUE];
  ip_addr_t from[2][OWLINK_PROV_LWIP_UDP_QUEUE];
  uint16_t from_port[2][OWLINK_PROV_LWIP_UDP_QUEUE];
  uint8_t queued[2];
  uint32_t dropped; /**< datagrams dropped, the queue full */
  owlink_prov_lwip_slot_t slots[OWLINK_PROV_WEB_SLOTS];
  uint8_t accepted[OWLINK_PROV_WEB_SLOTS]; /* slots accepted, not handed out yet */
  uint8_t accepted_n;
  owlink_prov_lwip_stats_t stats; /* lwIP's context only */
} owlink_prov_lwip_t;

/** Fill @p net with the interface @p l over @p cfg (copied): OWLINK_OK, OWLINK_ERR_NULL. */
owlink_result_t owlink_prov_lwip_init(owlink_prov_lwip_t *l, owlink_prov_net_t *net,
                                      const owlink_prov_lwip_config_t *cfg);

/** The access point's netif, which open() binds to: the port sets it after each ap_start(). */
void owlink_prov_lwip_set_netif(owlink_prov_lwip_t *l, struct netif *netif);

/** The connection counts, read in lwIP's context: OWLINK_OK, OWLINK_ERR_NULL. */
owlink_result_t owlink_prov_lwip_stats(owlink_prov_lwip_t *l, owlink_prov_lwip_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PROV_LWIP_ON */

#endif /* OWLINK_PROV_LWIP_H */
