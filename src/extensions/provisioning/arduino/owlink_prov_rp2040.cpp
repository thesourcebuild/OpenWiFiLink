/**
 * @file owlink_prov_rp2040.cpp
 * @brief Provisioning's port for arduino-pico on the Pico W / Pico 2 W (see
 *        owlink_prov_arduino.h): the access point through WiFi.softAP(), stopped for each try
 *        with softAPdisconnect(true); the setup page over lwIP; the core's DHCP server.
 *
 * The core keeps the access point's netif to itself, so the port finds it in lwIP's list by
 * its address. Each lwIP operation runs as one unit: in an LWIPMutex scope, or in the lwIP task
 * under FreeRTOS. docs/provisioning.md#arduino-pico
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)

#include <Arduino.h>
#include <WiFi.h>
#include <lwip_wrap.h>
#include "lwip/netif.h"
#if defined(__FREERTOS)
#include <functional>
void __lwip(std::function<void(void)> *cb);
extern "C" bool __isLWIPThread();
#endif

#include "extensions/provisioning/arduino/owlink_prov_arduino.h"
#include "extensions/provisioning/lwip/owlink_prov_lwip.h"

#if defined(PICO_RP2350) && PICO_RP2350
#define OWLINK_PROV_RP_CHIP "RP2350"
#else
#define OWLINK_PROV_RP_CHIP "RP2040"
#endif

static owlink_prov_lwip_t s_lwip;
static owlink_prov_net_t s_net;

static void rp_run(void *ctx, owlink_prov_lwip_fn_t fn, void *arg)
{
  (void)ctx;
#if defined(__FREERTOS)
  if (__isLWIPThread())
  {
    fn(arg);
  }
  else
  {
    std::function<void(void)> f = [fn, arg]() { fn(arg); };

    __lwip(&f); /* runs in the lwIP task, the wrapped calls going straight through */
  }
#else
  LWIPMutex m;

  fn(arg);
#endif
}

static uint32_t rp_now(void *ctx)
{
  (void)ctx;
  return millis();
}

/* The netif with the access point's address (lwIP's context). */
typedef struct
{
  uint8_t ip[4];
  struct netif *found;
} rp_find_t;

static void rp_find(void *arg)
{
  rp_find_t *f = static_cast<rp_find_t *>(arg);
  struct netif *n;

  NETIF_FOREACH(n)
  {
    const ip4_addr_t *a = netif_ip4_addr(n);

    if ((f->found == NULL) && (ip4_addr1(a) == f->ip[0]) && (ip4_addr2(a) == f->ip[1]) &&
        (ip4_addr3(a) == f->ip[2]) && (ip4_addr4(a) == f->ip[3]))
    {
      f->found = n;
    }
  }
}

static bool rp_ap_start(void *ctx, const char *ssid, const char *password, uint8_t channel)
{
  rp_find_t f = {{0U, 0U, 0U, 0U}, NULL};
  bool ok = WiFi.softAP(ssid, password, (int)channel); /* 0: the core's channel */

  (void)ctx;
  if (ok)
  {
    IPAddress a = WiFi.softAPIP();

    for (uint8_t i = 0U; i < 4U; i++)
    {
      f.ip[i] = a[i];
    }
    rp_run(NULL, rp_find, &f);
  }
  owlink_prov_lwip_set_netif(&s_lwip, f.found);

  return ok && (f.found != NULL);
}

static void rp_ap_stop(void *ctx)
{
  (void)ctx;
  owlink_prov_lwip_set_netif(&s_lwip, NULL);
  (void)WiFi.softAPdisconnect(true); /* both AP flags cleared: no AP named as the router */
}

static void rp_ap_address(void *ctx, uint8_t ip[4])
{
  IPAddress a = WiFi.softAPIP();

  (void)ctx;
  for (uint8_t i = 0U; i < 4U; i++)
  {
    ip[i] = a[i];
  }
}

static void rp_mac(void *ctx, uint8_t mac[6])
{
  (void)ctx;
  (void)WiFi.macAddress(mac);
}

owlink_result_t owlink_prov_arduino_port(owlink_prov_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    owlink_prov_lwip_config_t cfg;

    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.run = rp_run;
    cfg.now_ms = rp_now;
    result = owlink_prov_lwip_init(&s_lwip, &s_net, &cfg);
  }
  if (result == OWLINK_OK)
  {
    (void)memset(port, 0, sizeof(*port));
    port->ap_start = rp_ap_start;
    port->ap_stop = rp_ap_stop;
    port->ap_address = rp_ap_address;
    port->mac = rp_mac;
    port->chip = OWLINK_PROV_RP_CHIP;
    port->ap_with_sta = false; /* a join with the access point up can start one named as it */
    port->dhcp = false;        /* the core's own server */
    port->net = &s_net;
  }

  return result;
}

static size_t stream_read(void *ctx, uint8_t *buf, size_t len)
{
  Stream *s = static_cast<Stream *>(ctx);
  size_t n = 0U;

  while ((n < len) && (s->available() > 0))
  {
    int c = s->read();

    if (c < 0)
    {
      break;
    }
    buf[n] = (uint8_t)c;
    n++;
  }

  return n;
}

/* USB Serial: TinyUSB's FIFO takes the packet whole, or it waits for a later poll. */
static bool stream_write(void *ctx, const uint8_t *data, size_t len)
{
  Stream *s = static_cast<Stream *>(ctx);
  int room = s->availableForWrite();

  return (room >= 0) && ((size_t)room >= len) && (s->write(data, len) == len);
}

owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, Stream &s)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (serial != NULL)
  {
    serial->ctx = &s;
    serial->write = stream_write;
    serial->read = stream_read;
    result = OWLINK_OK;
  }

  return result;
}

#endif /* ARDUINO_ARCH_RP2040 && !ARDUINO_ARCH_MBED */
