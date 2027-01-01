/**
 * @file owlink_prov_unor4.cpp
 * @brief Provisioning's port for the UNO R4 WiFi (see owlink_prov_arduino.h): the access point
 *        through WiFi.beginAP(), one mode at a time, ended with WiFi.end(); the setup page over
 *        WiFiS3's WiFiServer, WiFiClient and WiFiUDP; the module's DHCP server.
 *
 * Every WiFiS3 call is a serial round trip to the WiFi module, and a UART write waits while it
 * is sent: both bounded waits inside the poll. docs/provisioning.md#uno-r4
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_UNOWIFIR4)

#include <Arduino.h>
#include <WiFiS3.h>

#include "extensions/provisioning/arduino/owlink_prov_arduino.h"

static WiFiServer s_server(80);
static WiFiUDP s_udp;
static WiFiClient s_slots[OWLINK_PROV_WEB_SLOTS];
static bool s_used[OWLINK_PROV_WEB_SLOTS];
static bool s_open = false;
static owlink_prov_net_t s_net;

static bool r4_slot_ok(int32_t slot)
{
  return (slot >= 0) && (slot < (int32_t)OWLINK_PROV_WEB_SLOTS) && s_used[slot];
}

static void net_close(void *ctx)
{
  (void)ctx;
  for (uint8_t i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
  {
    if (s_used[i])
    {
      s_slots[i].stop();
      s_used[i] = false;
    }
  }
  if (s_open)
  {
    s_server.end();
    s_udp.stop();
    s_open = false;
  }
}

static bool net_open(void *ctx, const uint8_t ip[4], bool dhcp)
{
  bool ok = !dhcp; /* the module has its own DHCP server */

  (void)ip; /* one mode at a time: the access point's is the only address */
  net_close(ctx);
  if (ok)
  {
    s_server.begin();
    ok = (s_udp.begin(53) == 1U);
    s_open = true;
  }
  if (!ok)
  {
    net_close(ctx);
  }

  return ok;
}

static int32_t net_accept(void *ctx)
{
  int32_t slot = -1;
  WiFiClient c = s_server.accept();

  (void)ctx;
  if (c)
  {
    for (uint8_t i = 0U; (i < OWLINK_PROV_WEB_SLOTS) && (slot < 0); i++)
    {
      if (!s_used[i])
      {
        s_slots[i] = c;
        s_used[i] = true;
        slot = (int32_t)i;
      }
    }
    if (slot < 0)
    {
      c.stop(); /* all 3 busy: refused */
    }
  }

  return slot;
}

static int32_t net_recv(void *ctx, int32_t slot, uint8_t *buf, size_t len)
{
  int32_t result = -1;

  (void)ctx;
  if (r4_slot_ok(slot))
  {
    int n = s_slots[slot].available();

    if (n > 0)
    {
      size_t k = ((size_t)n < len) ? (size_t)n : len;

      result = (int32_t)s_slots[slot].read(buf, k);
    }
    else
    {
      result = (s_slots[slot].connected() != 0U) ? 0 : -1;
    }
  }

  return result;
}

static int32_t net_send(void *ctx, int32_t slot, const uint8_t *data, size_t len)
{
  int32_t result = -1;

  (void)ctx;
  if (r4_slot_ok(slot))
  {
    size_t n = s_slots[slot].write(data, len);

    result = ((n > 0U) || (s_slots[slot].connected() != 0U)) ? (int32_t)n : -1;
  }

  return result;
}

static void net_end(void *ctx, int32_t slot)
{
  (void)ctx;
  if (r4_slot_ok(slot))
  {
    s_slots[slot].stop();
    s_used[slot] = false;
  }
}

static int32_t net_udp_recv(void *ctx, uint16_t service, uint8_t *buf, size_t len,
                            uint8_t from[4], uint16_t *from_port)
{
  int32_t result = 0;

  (void)ctx;
  if ((service == 53U) && s_open)
  {
    int n = s_udp.parsePacket();

    if ((n > 0) && ((size_t)n > len))
    {
      result = -1; /* didn't fit: dropped (the next parsePacket() discards it) */
    }
    else if (n > 0)
    {
      IPAddress a = s_udp.remoteIP();

      for (uint8_t i = 0U; i < 4U; i++)
      {
        from[i] = a[i];
      }
      *from_port = s_udp.remotePort();
      result = (int32_t)s_udp.read(buf, (size_t)n);
    }
    else
    {
      /* Nothing waiting. */
    }
  }

  return result;
}

static bool net_udp_send(void *ctx, uint16_t service, const uint8_t to[4], uint16_t to_port,
                         const uint8_t *data, size_t len)
{
  bool ok = false;

  (void)ctx;
  if ((service == 53U) && s_open)
  {
    ok = (s_udp.beginPacket(IPAddress(to[0], to[1], to[2], to[3]), to_port) == 1) &&
         (s_udp.write(data, len) == len) && (s_udp.endPacket() == 1);
  }

  return ok;
}

static bool r4_ap_start(void *ctx, const char *ssid, const char *password, uint8_t channel)
{
  uint8_t status;

  (void)ctx;
  if (password != NULL)
  {
    status = (channel != 0U) ? WiFi.beginAP(ssid, password, channel) : WiFi.beginAP(ssid, password);
  }
  else
  {
    status = (channel != 0U) ? WiFi.beginAP(ssid, channel) : WiFi.beginAP(ssid);
  }

  return status == WL_AP_LISTENING;
}

static void r4_ap_stop(void *ctx)
{
  (void)ctx;
  WiFi.end();
}

static void r4_ap_address(void *ctx, uint8_t ip[4])
{
  IPAddress a = WiFi.localIP();

  (void)ctx;
  for (uint8_t i = 0U; i < 4U; i++)
  {
    ip[i] = a[i];
  }
}

static void r4_mac(void *ctx, uint8_t mac[6])
{
  (void)ctx;
  (void)WiFi.macAddress(mac);
}

owlink_result_t owlink_prov_arduino_port(owlink_prov_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    (void)memset(&s_net, 0, sizeof(s_net));
    s_net.http_port = 80U;
    s_net.open = net_open;
    s_net.close = net_close;
    s_net.accept = net_accept;
    s_net.recv = net_recv;
    s_net.send = net_send;
    s_net.end = net_end;
    s_net.ended = NULL; /* WiFiS3 can't tell the client's close: free at end() */
    s_net.udp_recv = net_udp_recv;
    s_net.udp_send = net_udp_send;
    (void)memset(port, 0, sizeof(*port));
    port->ap_start = r4_ap_start;
    port->ap_stop = r4_ap_stop;
    port->ap_address = r4_ap_address;
    port->mac = r4_mac;
    port->chip = "RA4M1";
    port->ap_with_sta = false; /* one mode at a time */
    port->dhcp = false;
    port->net = &s_net;
    result = OWLINK_OK;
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

/* The core's UART::write() waits until the transfer ends (about 18 ms for a whole packet at
 * 115200): no room to check, so the packet always goes. */
static bool stream_write(void *ctx, const uint8_t *data, size_t len)
{
  Stream *s = static_cast<Stream *>(ctx);

  return s->write(data, len) == len;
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

#endif /* ARDUINO_UNOWIFIR4 */
