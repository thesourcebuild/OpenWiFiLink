/**
 * @file owlink_prov_esp_idf.h
 * @brief The provisioning port for ESP-IDF: the access point beside the station (WIFI_MODE_APSTA,
 *        back to WIFI_MODE_STA when it stops), the setup page over sockets (owlink_prov_sockets),
 *        ESP-IDF's DHCP server, and Improv on a UART or USB-Serial-JTAG.
 *
 * Setup: owlink_esp_idf_create_sta_netif(), then owlink_prov_esp_idf_create_ap_netif(), then
 * esp_wifi_init(), owlink_esp_idf_port() and owlink_prov_esp_idf_port(). The serial port's
 * rules (the console, the rings): docs/provisioning.md#esp-idf
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_ESP_IDF_H
#define OWLINK_PROV_ESP_IDF_H

#include "esp_netif.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/esp_idf/owlink_prov_sockets.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The port's context (static, the application's). */
typedef struct
{
  owlink_prov_sockets_t sockets;
  owlink_prov_net_t net;
  esp_netif_t *ap_netif;
} owlink_prov_esp_idf_t;

/** The default access point netif, after the station's (else NULL): call it instead of
 *  esp_netif_create_default_wifi_ap(), before esp_wifi_init(). */
esp_netif_t *owlink_prov_esp_idf_create_ap_netif(void);

/** Fill @p port: OWLINK_OK, OWLINK_ERR_NULL, OWLINK_ERR_NOT_INIT without the access point
 *  netif. */
owlink_result_t owlink_prov_esp_idf_port(owlink_prov_esp_idf_t *ctx, owlink_prov_port_t *port);

/** Improv's serial port kinds. */
typedef enum
{
  OWLINK_PROV_ESP_IDF_UART = 0,
  OWLINK_PROV_ESP_IDF_USB_SERIAL_JTAG
} owlink_prov_esp_idf_kind_t;

/** A serial port's context (static, the application's). */
typedef struct
{
  owlink_prov_esp_idf_kind_t kind;
  int uart_num;
} owlink_prov_esp_idf_serial_t;

/** Improv on UART @p uart_num (configured first) or on USB-Serial-JTAG, its driver installed
 *  when it isn't: OWLINK_OK, _ERR_NULL, _ERR_CONFIG, _ERR_PLATFORM, _ERR_UNSUPPORTED. */
owlink_result_t owlink_prov_serial_esp_idf(owlink_prov_esp_idf_serial_t *s,
                                           owlink_prov_serial_t *serial,
                                           owlink_prov_esp_idf_kind_t kind, int uart_num);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PROV_ESP_IDF_H */
