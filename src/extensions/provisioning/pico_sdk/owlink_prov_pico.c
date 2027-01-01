/**
 * @file owlink_prov_pico.c
 * @brief The Pico SDK's provisioning port (see owlink_prov_pico.h).
 *
 * Bringing a netif up makes it lwIP's default (cyw43_lwip.c), so after the access point starts
 * and after it stops the station's netif is made the default again. Built with OWLINK_PROV_PICO
 * (the owlink_prov_pico library), never under Arduino.
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(OWLINK_PROV_PICO) && !defined(ARDUINO)

#include "extensions/provisioning/pico_sdk/owlink_prov_pico.h"

#include <string.h>

#include "pico/cyw43_arch.h"
#include "pico/time.h"
#include "lwip/netif.h"

#if defined(LIB_PICO_STDIO_USB) && LIB_PICO_STDIO_USB
#include "pico/stdio/driver.h"
#include "pico/stdio_usb.h"
#include "tusb.h"
#define OWLINK_PROV_PICO_USB 1
#else
#define OWLINK_PROV_PICO_USB 0
#endif

#if defined(PICO_RP2350) && PICO_RP2350
#define OWLINK_PROV_PICO_CHIP "RP2350"
#else
#define OWLINK_PROV_PICO_CHIP "RP2040"
#endif

static void pico_run(void *ctx, owlink_prov_lwip_fn_t fn, void *arg)
{
  (void)ctx;
  cyw43_arch_lwip_begin();
  fn(arg);
  cyw43_arch_lwip_end();
}

static uint32_t pico_now(void *ctx)
{
  (void)ctx;
  return to_ms_since_boot(get_absolute_time());
}

static void pico_sta_default(void)
{
  cyw43_arch_lwip_begin();
  netif_set_default(&cyw43_state.netif[CYW43_ITF_STA]);
  cyw43_arch_lwip_end();
}

static bool pico_ap_start(void *ctx, const char *ssid, const char *password, uint8_t channel)
{
  owlink_prov_pico_t *p = (owlink_prov_pico_t *)ctx;
  bool ok;

  if (channel != 0U)
  {
    cyw43_wifi_ap_set_channel(&cyw43_state, channel);
  }
  cyw43_arch_enable_ap_mode(ssid, password, CYW43_AUTH_WPA2_AES_PSK);
  pico_sta_default();
  cyw43_arch_lwip_begin();
  ok = ((cyw43_state.itf_state & (1U << CYW43_ITF_AP)) != 0U) &&
       netif_is_up(&cyw43_state.netif[CYW43_ITF_AP]);
  cyw43_arch_lwip_end();
  owlink_prov_lwip_set_netif(&p->lwip, ok ? &cyw43_state.netif[CYW43_ITF_AP] : NULL);

  return ok;
}

static void pico_ap_stop(void *ctx)
{
  owlink_prov_pico_t *p = (owlink_prov_pico_t *)ctx;

  owlink_prov_lwip_set_netif(&p->lwip, NULL);
  cyw43_arch_disable_ap_mode();
  pico_sta_default();
}

static void pico_ap_address(void *ctx, uint8_t ip[4])
{
  uint32_t a;

  (void)ctx;
  cyw43_arch_lwip_begin();
  a = ip4_addr_get_u32(netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_AP]));
  cyw43_arch_lwip_end();
  (void)memcpy(ip, &a, 4U); /* network order: a.b.c.d */
}

static void pico_mac(void *ctx, uint8_t mac[6])
{
  (void)ctx;
  if (cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, mac) != 0)
  {
    (void)memset(mac, 0, 6U);
  }
}

owlink_result_t owlink_prov_pico_port(owlink_prov_pico_t *ctx, owlink_prov_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((ctx != NULL) && (port != NULL))
  {
    owlink_prov_lwip_config_t cfg;

    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.run = pico_run;
    cfg.now_ms = pico_now;
    result = owlink_prov_lwip_init(&ctx->lwip, &ctx->net, &cfg);
    (void)memset(port, 0, sizeof(*port));
    port->ctx = ctx;
    port->ap_start = pico_ap_start;
    port->ap_stop = pico_ap_stop;
    port->ap_address = pico_ap_address;
    port->mac = pico_mac;
    port->chip = OWLINK_PROV_PICO_CHIP;
    port->ap_with_sta = true;
    port->dhcp = true; /* the SDK has no DHCP server */
    port->net = &ctx->net;
  }

  return result;
}

#if OWLINK_PROV_PICO_USB

/* The packet whole into TinyUSB's FIFO, through the USB stdio driver alone, or refused: with
 * the room checked, the driver doesn't wait for the host. */
static bool usb_write(void *ctx, const uint8_t *data, size_t len)
{
  bool ok = stdio_usb_connected() && ((size_t)tud_cdc_write_available() >= len);

  (void)ctx;
  if (ok)
  {
    stdio_usb.out_chars((const char *)data, (int)len);
  }

  return ok;
}

static size_t usb_read(void *ctx, uint8_t *buf, size_t len)
{
  int n = stdio_usb.in_chars((char *)buf, (int)len);

  (void)ctx;
  return (n > 0) ? (size_t)n : 0U;
}

owlink_result_t owlink_prov_serial_pico_usb(owlink_prov_serial_t *serial)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  const uint32_t tx_fifo = (uint32_t)CFG_TUD_CDC_TX_BUFSIZE;

  if (serial != NULL)
  {
    result = (tx_fifo >= 256U) ? OWLINK_OK : OWLINK_ERR_CONFIG;
  }
  if (result == OWLINK_OK)
  {
    serial->ctx = NULL;
    serial->write = usb_write;
    serial->read = usb_read;
  }

  return result;
}

#else

owlink_result_t owlink_prov_serial_pico_usb(owlink_prov_serial_t *serial)
{
  (void)serial;
  return OWLINK_ERR_UNSUPPORTED;
}

#endif /* OWLINK_PROV_PICO_USB */

#endif /* OWLINK_PROV_PICO && !ARDUINO */
