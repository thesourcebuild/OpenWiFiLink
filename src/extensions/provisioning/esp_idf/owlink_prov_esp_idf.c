/**
 * @file owlink_prov_esp_idf.c
 * @brief ESP-IDF's provisioning port (see owlink_prov_esp_idf.h).
 *
 * A UART write goes ahead only with room for twice the packet and its 32-byte descriptor in
 * the driver's ring, so the packet fits one segment of it and uart_write_bytes() doesn't wait
 * for the handler's own packets. Built with ESP_PLATFORM, never under Arduino (its core has
 * owlink_prov_esp32.cpp).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ESP_PLATFORM) && !defined(ARDUINO)

#include "extensions/provisioning/esp_idf/owlink_prov_esp_idf.h"

#include <string.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#if SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#include "driver/usb_serial_jtag_vfs.h"
#endif
#endif

#if CONFIG_IDF_TARGET_ESP32
#define OWLINK_PROV_ESP_CHIP "ESP32"
#elif CONFIG_IDF_TARGET_ESP32S2
#define OWLINK_PROV_ESP_CHIP "ESP32-S2"
#elif CONFIG_IDF_TARGET_ESP32S3
#define OWLINK_PROV_ESP_CHIP "ESP32-S3"
#elif CONFIG_IDF_TARGET_ESP32C2
#define OWLINK_PROV_ESP_CHIP "ESP32-C2"
#elif CONFIG_IDF_TARGET_ESP32C3
#define OWLINK_PROV_ESP_CHIP "ESP32-C3"
#elif CONFIG_IDF_TARGET_ESP32C5
#define OWLINK_PROV_ESP_CHIP "ESP32-C5"
#elif CONFIG_IDF_TARGET_ESP32C6
#define OWLINK_PROV_ESP_CHIP "ESP32-C6"
#elif CONFIG_IDF_TARGET_ESP32C61
#define OWLINK_PROV_ESP_CHIP "ESP32-C61"
#else
#define OWLINK_PROV_ESP_CHIP CONFIG_IDF_TARGET
#endif

#ifdef SOC_UART_HP_NUM
#define OWLINK_PROV_UART_COUNT SOC_UART_HP_NUM
#else
#define OWLINK_PROV_UART_COUNT SOC_UART_NUM
#endif

#define UART_RX_RING 512
#define UART_TX_RING 1024
#define UART_TX_NEEDED 486U /* 2 x (the largest packet, 211 bytes, + 32) */
#define UART_DESCRIPTOR 32U

esp_netif_t *owlink_prov_esp_idf_create_ap_netif(void)
{
  esp_netif_t *n = NULL;

  /* The station's first: its port's disconnect handler must run before ESP-IDF's defaults. */
  if (esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") != NULL)
  {
    n = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (n == NULL)
    {
      n = esp_netif_create_default_wifi_ap();
    }
  }

  return n;
}

static bool esp_ap_start(void *ctx, const char *ssid, const char *password, uint8_t channel)
{
  wifi_config_t cfg;
  size_t n = strlen(ssid);
  esp_err_t err;

  (void)ctx;
  (void)memset(&cfg, 0, sizeof(cfg));
  (void)memcpy(cfg.ap.ssid, ssid, n);
  cfg.ap.ssid_len = (uint8_t)n;
  if (password != NULL)
  {
    (void)memcpy(cfg.ap.password, password, strlen(password));
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
  }
  else
  {
    cfg.ap.authmode = WIFI_AUTH_OPEN;
  }
  cfg.ap.channel = channel; /* 0: auto (it follows the station's channel anyway) */
  cfg.ap.max_connection = 4U;
  err = esp_wifi_set_mode(WIFI_MODE_APSTA);
  if (err == ESP_OK)
  {
    err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
  }
  if (err == ESP_OK)
  {
    /* 20 MHz: with the access point's default 40 MHz a classic ESP32's station got no answer to
     * its authentication from a router on the same channel; at 20 MHz it joins at once. */
    err = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW20);
  }

  return err == ESP_OK;
}

static void esp_ap_stop(void *ctx)
{
  (void)ctx;
  (void)esp_wifi_set_mode(WIFI_MODE_STA);
}

static void esp_ap_address(void *ctx, uint8_t ip[4])
{
  owlink_prov_esp_idf_t *p = (owlink_prov_esp_idf_t *)ctx;
  esp_netif_ip_info_t info;

  (void)memset(&info, 0, sizeof(info));
  (void)esp_netif_get_ip_info(p->ap_netif, &info);
  (void)memcpy(ip, &info.ip.addr, 4U); /* network order: a.b.c.d */
}

static void esp_mac(void *ctx, uint8_t mac[6])
{
  (void)ctx;
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK)
  {
    (void)memset(mac, 0, 6U);
  }
}

owlink_result_t owlink_prov_esp_idf_port(owlink_prov_esp_idf_t *ctx, owlink_prov_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((ctx != NULL) && (port != NULL))
  {
    ctx->ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    result = (ctx->ap_netif != NULL) ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    result = owlink_prov_sockets_init(&ctx->sockets, &ctx->net, NULL);
  }
  if (result == OWLINK_OK)
  {
    (void)memset(port, 0, sizeof(*port));
    port->ctx = ctx;
    port->ap_start = esp_ap_start;
    port->ap_stop = esp_ap_stop;
    port->ap_address = esp_ap_address;
    port->mac = esp_mac;
    port->chip = OWLINK_PROV_ESP_CHIP;
    port->ap_with_sta = true;
    port->dhcp = false; /* the access point netif's own server */
    port->net = &ctx->net;
  }

  return result;
}

/*---------------------------------------------------------------------------------------
 * Improv's serial port
 *-------------------------------------------------------------------------------------*/

static bool uart_port_write(void *ctx, const uint8_t *data, size_t len)
{
  owlink_prov_esp_idf_serial_t *s = (owlink_prov_esp_idf_serial_t *)ctx;
  size_t room = 0U;
  bool ok = (uart_get_tx_buffer_free_size((uart_port_t)s->uart_num, &room) == ESP_OK) &&
            (room >= (2U * (len + UART_DESCRIPTOR)));

  if (ok)
  {
    ok = (uart_write_bytes((uart_port_t)s->uart_num, data, len) == (int)len);
  }

  return ok;
}

static size_t uart_port_read(void *ctx, uint8_t *buf, size_t len)
{
  owlink_prov_esp_idf_serial_t *s = (owlink_prov_esp_idf_serial_t *)ctx;
  int n = uart_read_bytes((uart_port_t)s->uart_num, buf, (uint32_t)len, 0U);

  return (n > 0) ? (size_t)n : 0U;
}

static owlink_result_t uart_port_open(owlink_prov_esp_idf_serial_t *s)
{
  owlink_result_t result = OWLINK_OK;
  uart_port_t n = (uart_port_t)s->uart_num;

  if ((s->uart_num < 0) || (s->uart_num >= OWLINK_PROV_UART_COUNT))
  {
    result = OWLINK_ERR_CONFIG;
  }
  else if (!uart_is_driver_installed(n))
  {
    result = (uart_driver_install(n, UART_RX_RING, UART_TX_RING, 0, NULL, 0) == ESP_OK)
                 ? OWLINK_OK
                 : OWLINK_ERR_PLATFORM;
  }
  else
  {
    size_t room = 0U;

    /* Installed by someone else: it must have a transmit ring that can take a packet. */
    (void)uart_get_tx_buffer_free_size(n, &room);
    if (room < UART_TX_NEEDED)
    {
      (void)uart_wait_tx_done(n, pdMS_TO_TICKS(100)); /* setup, once, outside any poll */
      (void)uart_get_tx_buffer_free_size(n, &room);
    }
    result = (room >= UART_TX_NEEDED) ? OWLINK_OK : OWLINK_ERR_CONFIG;
  }
#if defined(CONFIG_ESP_CONSOLE_UART) && CONFIG_ESP_CONSOLE_UART
  if ((result == OWLINK_OK) && (s->uart_num == CONFIG_ESP_CONSOLE_UART_NUM))
  {
    uart_vfs_dev_use_driver(s->uart_num); /* stdio through the ring, never into a packet */
  }
#endif

  return result;
}

#if SOC_USB_SERIAL_JTAG_SUPPORTED

static bool usj_write(void *ctx, const uint8_t *data, size_t len)
{
  (void)ctx;
  return usb_serial_jtag_write_bytes(data, len, 0U) == (int)len; /* all or nothing */
}

static size_t usj_read(void *ctx, uint8_t *buf, size_t len)
{
  int n = usb_serial_jtag_read_bytes(buf, (uint32_t)len, 0U);

  (void)ctx;
  return (n > 0) ? (size_t)n : 0U;
}

static owlink_result_t usj_open(void)
{
  owlink_result_t result = OWLINK_ERR_CONFIG; /* installed by another: its ring is unknown */

  if (!usb_serial_jtag_is_driver_installed())
  {
    usb_serial_jtag_driver_config_t cfg = {UART_TX_RING, UART_RX_RING};

    result = (usb_serial_jtag_driver_install(&cfg) == ESP_OK) ? OWLINK_OK : OWLINK_ERR_PLATFORM;
  }
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
  if (result == OWLINK_OK)
  {
    usb_serial_jtag_vfs_use_driver(); /* the console (primary or secondary) through the ring */
  }
#endif

  return result;
}

#endif /* SOC_USB_SERIAL_JTAG_SUPPORTED */

owlink_result_t owlink_prov_serial_esp_idf(owlink_prov_esp_idf_serial_t *s,
                                           owlink_prov_serial_t *serial,
                                           owlink_prov_esp_idf_kind_t kind, int uart_num)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((s != NULL) && (serial != NULL))
  {
    s->kind = kind;
    s->uart_num = uart_num;
    serial->ctx = s;
    if (kind == OWLINK_PROV_ESP_IDF_UART)
    {
      result = uart_port_open(s);
      serial->write = uart_port_write;
      serial->read = uart_port_read;
    }
    else
    {
#if SOC_USB_SERIAL_JTAG_SUPPORTED
      result = usj_open();
      serial->write = usj_write;
      serial->read = usj_read;
#else
      result = OWLINK_ERR_UNSUPPORTED;
#endif
    }
  }

  return result;
}

#endif /* ESP_PLATFORM && !ARDUINO */
