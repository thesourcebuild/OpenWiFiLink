/**
 * @file owlink_prov_pico.h
 * @brief The provisioning port for the Pico SDK on the Pico W / Pico 2 W: the access point
 *        through cyw43_arch (kept while the station joins), the setup page over lwIP
 *        (owlink_prov_lwip), the handler's DHCP server, and Improv over USB stdio.
 *
 * Link owlink_prov_pico (ports/pico_w/CMakeLists.txt) beside owlink_pico_w; call
 * owlink_prov_pico_port() after cyw43_arch_init(). A hardware UART for Improv:
 * serial/owlink_prov_uart_rp2.h. docs/provisioning.md#pico-sdk
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_PICO_H
#define OWLINK_PROV_PICO_H

#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/lwip/owlink_prov_lwip.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The port's context (static, the application's). */
typedef struct
{
  owlink_prov_lwip_t lwip;
  owlink_prov_net_t net;
} owlink_prov_pico_t;

/** Fill @p port (its interface in @p ctx): OWLINK_OK, OWLINK_ERR_NULL. */
owlink_result_t owlink_prov_pico_port(owlink_prov_pico_t *ctx, owlink_prov_port_t *port);

/** Improv over USB stdio alone: OWLINK_OK, OWLINK_ERR_NULL, OWLINK_ERR_CONFIG below a 256-byte
 *  CFG_TUD_CDC_TX_BUFSIZE, OWLINK_ERR_UNSUPPORTED without USB stdio. */
owlink_result_t owlink_prov_serial_pico_usb(owlink_prov_serial_t *serial);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PROV_PICO_H */
