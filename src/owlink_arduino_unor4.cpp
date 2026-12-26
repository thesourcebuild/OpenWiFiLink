/**
 * @file owlink_arduino_unor4.cpp
 * @brief OpenWiFiLink port for the Arduino UNO R4 WiFi (WiFiS3; see owlink_arduino.h).
 *
 * Every WiFiS3 call is a serial exchange with the board's ESP32-S3 module, which runs
 * Arduino's bridge firmware. Its status is a value cached by the firmware's own event
 * callback: 3 on association (not on getting an address), 0 after any disconnect whatever
 * the reason, so a failed join can't be classified (it ends as JOIN_TIMEOUT). The health
 * probe is the one synchronous probe of all ports: docs/ports.md#uno-r4-wifi.
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_UNOWIFIR4)

#include <cstdio>
#include <cstdlib>
#include <string>
#include <Arduino.h>
#include <WiFiS3.h>
#include <Modem.h>
#include "owlink_map.h"
#include "owlink_arduino.h"

/* owlink_map.c uses these numbers: a library that renumbers fails the build here. */
static_assert(WL_IDLE_STATUS == OWLINK_WL_IDLE_STATUS, "WiFiS3 statuses changed");
static_assert(WL_NO_SSID_AVAIL == OWLINK_WL_NO_SSID_AVAIL, "WiFiS3 statuses changed");
static_assert(WL_SCAN_COMPLETED == OWLINK_WL_SCAN_COMPLETED, "WiFiS3 statuses changed");
static_assert(WL_CONNECTED == OWLINK_WL_CONNECTED, "WiFiS3 statuses changed");
static_assert(WL_CONNECT_FAILED == OWLINK_WL_CONNECT_FAILED, "WiFiS3 statuses changed");
static_assert(WL_CONNECTION_LOST == OWLINK_WL_CONNECTION_LOST, "WiFiS3 statuses changed");
static_assert(WL_DISCONNECTED == OWLINK_WL_DISCONNECTED, "WiFiS3 statuses changed");
static_assert(WL_NO_MODULE == OWLINK_WL_NO_MODULE, "WiFiS3 statuses changed");

/* Turn off the module's own reconnect (its Arduino-ESP32 core's auto-reconnect, on by
 * default), so the manager is the only owner. The firmware's +RECONNECT command calls
 * WiFi.setAutoReconnect() on the module; WiFiS3 defines it (WiFiCommands.h) but has no call
 * that sends it, so it goes through WiFiS3's modem transport, written the way WiFiS3's own
 * methods write their commands. Sent before every join: the module may have restarted on
 * its own since, which brings the default back. False when the module doesn't answer. */
static bool unor4_reconnect_off(void)
{
  std::string res;

  modem.begin();

  return modem.write(std::string(PROMPT(_RECONNECT)), res, "%s%d\r\n", CMD_WRITE(_RECONNECT), 0);
}

/* The health probe: +PING as WiFi.ping() sends it, through the modem transport (bridge firmware
 * 0.5.0 on, asked first and cached; it holds loop() about 1 s). docs/ports.md#uno-r4-wifi */
#ifndef _PING
#define _PING "+PING"
#endif
static owlink_unor4_fw_t s_fw = OWLINK_UNOR4_FW_UNKNOWN;
static owlink_probe_read_t s_ping_result = OWLINK_PROBE_RUNNING;

/* The firmware's +PING support; a failed exchange or an unreadable answer stays unknown. */
static owlink_unor4_fw_t unor4_firmware(void)
{
  std::string res;

  if (s_fw == OWLINK_UNOR4_FW_UNKNOWN)
  {
    modem.begin();
    if (modem.write(std::string(PROMPT(_FWVERSION)), res, CMD_READ(_FWVERSION)))
    {
      s_fw = owlink_unor4_fw_has_ping(res.c_str());
    }
  }

  return s_fw;
}

/* One +PING to @p target, or (0.0.0.0) to the gateway, answered before it returns; false
 * (skipped) without +PING or a gateway. The firmware times it (@p timeout_ms unused). */
static bool unor4_probe_start(void *ctx, const uint8_t target[4], uint32_t timeout_ms)
{
  std::string res;
  char host[16];
  uint8_t to[4];
  int32_t answer = -4; /* WL_PING_ERROR */
  bool sent = false;

  (void)ctx;
  (void)timeout_ms;
  if (unor4_firmware() == OWLINK_UNOR4_FW_PING)
  {
    (void)memcpy(to, target, sizeof(to));
    if ((to[0] == 0U) && (to[1] == 0U) && (to[2] == 0U) && (to[3] == 0U))
    {
      IPAddress gw = WiFi.gatewayIP();

      to[0] = gw[0];
      to[1] = gw[1];
      to[2] = gw[2];
      to[3] = gw[3];
    }
    if ((to[0] != 0U) || (to[1] != 0U) || (to[2] != 0U) || (to[3] != 0U))
    {
      (void)snprintf(host, sizeof(host), "%u.%u.%u.%u", (unsigned int)to[0],
                     (unsigned int)to[1], (unsigned int)to[2], (unsigned int)to[3]);
      /* The firmware's handler takes the target from the second of four arguments. */
      modem.begin();
      modem.timeout(2000U + MODEM_TIMEOUT);
      if (modem.write(std::string(PROMPT(_PING)), res, "%s,%s,%d,%d\r\n", CMD_WRITE(_PING),
                      host, 128, 1))
      {
        answer = (int32_t)atoi(res.c_str());
      }
      modem.timeout(MODEM_TIMEOUT);
      s_ping_result = owlink_unor4_ping_ok(answer) ? OWLINK_PROBE_OK : OWLINK_PROBE_FAILED;
      sent = true;
    }
  }

  return sent;
}

static owlink_probe_read_t unor4_probe_read(void *ctx)
{
  (void)ctx;
  return s_ping_result;
}

/* With WiFi.setTimeout(0) begin() returns at once, and always WL_CONNECT_FAILED
 * (WiFi.cpp:62-69), so its return value says nothing: whether the module answers the
 * reconnect setting decides whether the join could start. */
static bool unor4_join(void *ctx, const char *ssid, const char *password)
{
  bool started;

  (void)ctx;
  started = unor4_reconnect_off();
  if (started)
  {
    (void)WiFi.begin(ssid, password);
  }

  return started;
}

static void unor4_leave(void *ctx)
{
  (void)ctx;
  s_ping_result = OWLINK_PROBE_RUNNING;
  (void)WiFi.disconnect();
}

static bool unor4_has_address(void)
{
  return WiFi.localIP() != IPAddress(0U, 0U, 0U, 0U);
}

/* A status read the module doesn't answer returns 0, the same as idle (WiFi.cpp:558-567).
 * The address (+IPSTA, the module's WiFi.localIP(), read live) costs two more exchanges,
 * so it is read only while the status is 3. */
static void unor4_link_status(void *ctx, owlink_link_status_t *out)
{
  int32_t status = (int32_t)WiFi.status();

  (void)ctx;
  owlink_wl_link(status, (status == WL_CONNECTED) ? unor4_has_address() : false, out);
}

/* +SOFTRESETWIFI: the module stops and deletes every socket (a server the sketch began
 * included) and disconnects. It powers nothing off, but it is the closest safe restart:
 * +RESET would restart the ESP32-S3, which also bridges the board's USB serial. */
static void unor4_radio_restart(void *ctx)
{
  (void)ctx;
  WiFi.end();
}

static uint32_t unor4_now_ms(void *ctx)
{
  (void)ctx;
  return (uint32_t)millis();
}

/* random(n) reads the RA4M1's hardware TRNG as long as nothing calls randomSeed(), which
 * would switch the whole sketch to the software rand(). Two 16-bit draws make 32 bits. */
static uint32_t unor4_rand32(void *ctx)
{
  (void)ctx;
  return ((uint32_t)random(0x10000L) << 16) | (uint32_t)random(0x10000L);
}

static void unor4_info(void *ctx, owlink_info_t *out)
{
  IPAddress ip = WiFi.localIP();

  (void)ctx;
  if (ip != IPAddress(0U, 0U, 0U, 0U))
  {
    out->has_ip = true;
    out->ip[0] = ip[0];
    out->ip[1] = ip[1];
    out->ip[2] = ip[2];
    out->ip[3] = ip[3];
    out->has_rssi = true;
    out->rssi_dbm = (int16_t)WiFi.RSSI();
    /* One more serial exchange. Zeroed first: the core returns the buffer even when it
     * couldn't read the answer. */
    uint8_t bssid[6] = {0U, 0U, 0U, 0U, 0U, 0U};
    (void)WiFi.BSSID(bssid);
    if (owlink_bssid_set(bssid))
    {
      out->has_bssid = true;
      (void)memcpy(out->bssid, bssid, sizeof(out->bssid));
    }
  }
}

owlink_result_t owlink_arduino_port(owlink_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    /* begin() returns at once instead of waiting up to 10 s for the join. */
    WiFi.setTimeout(0UL);

    memset(port, 0, sizeof(*port));
    port->ctx = NULL;
    port->join = unor4_join;
    port->leave = unor4_leave;
    port->link_status = unor4_link_status;
    port->radio_restart = unor4_radio_restart;
    port->now_ms = unor4_now_ms;
    port->rand32 = unor4_rand32;
    port->info = unor4_info;
    port->probe_start = unor4_probe_start;
    port->probe_read = unor4_probe_read;
    result = OWLINK_OK;
  }

  return result;
}

#endif /* ARDUINO_UNOWIFIR4 */
