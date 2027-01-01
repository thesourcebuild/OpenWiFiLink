/**
 * @file owlink_prov_sockets.h
 * @brief The setup page's network interface over non-blocking BSD sockets (ESP-IDF, Arduino
 *        ESP32): a listening socket, 3 connections and a UDP socket for DNS, all bound to the
 *        access point's address. Built with ESP_PLATFORM, or on a POSIX host with
 *        OWLINK_SOCKET_HOST_TEST (N03).
 *
 * Every call comes from the handler's polling task. No DHCP service (the platforms bring their
 * own). A slot reads as ended at once (ended NULL). docs/provisioning.md#sockets
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_SOCKETS_H
#define OWLINK_PROV_SOCKETS_H

#include <stdint.h>

#include "extensions/provisioning/owlink_prov.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The ports it binds (0: 80 and 53): a host test gives high ones. */
typedef struct
{
  uint16_t http_port;
  uint16_t dns_port;
} owlink_prov_sockets_config_t;

/** The interface (static, the application's or the port's). */
typedef struct
{
  owlink_prov_sockets_config_t cfg;
  int listen;
  int udp;
  int conn[OWLINK_PROV_WEB_SLOTS];
} owlink_prov_sockets_t;

/** Fill @p net with the interface @p s (@p cfg NULL: the default ports): OWLINK_OK,
 *  OWLINK_ERR_NULL, or OWLINK_ERR_UNSUPPORTED where sockets aren't built. */
owlink_result_t owlink_prov_sockets_init(owlink_prov_sockets_t *s, owlink_prov_net_t *net,
                                         const owlink_prov_sockets_config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PROV_SOCKETS_H */
