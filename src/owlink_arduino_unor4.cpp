/**
 * @file wifi_conn_mgr_arduino_unor4.cpp
 * @brief wifi_conn_mgr port for the Arduino UNO R4 WiFi (WiFiS3; see
 *        wifi_conn_mgr_arduino.h).
 *
 * Every WiFiS3 call is a serial exchange with the board's ESP32-S3 module, which runs
 * Arduino's bridge firmware. Its status is a value cached by the firmware's own event
 * callback: 3 on association (not on getting an address), 0 after any disconnect whatever
 * the reason, so a failed join can't be classified (it ends as JOIN_TIMEOUT).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_UNOWIFIR4)

#include <string>
#include <Arduino.h>
#include <WiFiS3.h>
#include <Modem.h>
#include "wifi_conn_mgr_map.h"
#include "wifi_conn_mgr_arduino.h"

/* wifi_conn_mgr_map.c uses these numbers: a library that renumbers fails the build here. */
static_assert(WL_IDLE_STATUS == WIFI_CONN_MGR_WL_IDLE_STATUS, "WiFiS3 statuses changed");
static_assert(WL_NO_SSID_AVAIL == WIFI_CONN_MGR_WL_NO_SSID_AVAIL, "WiFiS3 statuses changed");
static_assert(WL_SCAN_COMPLETED == WIFI_CONN_MGR_WL_SCAN_COMPLETED, "WiFiS3 statuses changed");
static_assert(WL_CONNECTED == WIFI_CONN_MGR_WL_CONNECTED, "WiFiS3 statuses changed");
static_assert(WL_CONNECT_FAILED == WIFI_CONN_MGR_WL_CONNECT_FAILED, "WiFiS3 statuses changed");
static_assert(WL_CONNECTION_LOST == WIFI_CONN_MGR_WL_CONNECTION_LOST, "WiFiS3 statuses changed");
static_assert(WL_DISCONNECTED == WIFI_CONN_MGR_WL_DISCONNECTED, "WiFiS3 statuses changed");
static_assert(WL_NO_MODULE == WIFI_CONN_MGR_WL_NO_MODULE, "WiFiS3 statuses changed");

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
  (void)WiFi.disconnect();
}

static bool unor4_has_address(void)
{
  return WiFi.localIP() != IPAddress(0U, 0U, 0U, 0U);
}

/* A status read the module doesn't answer returns 0, the same as idle (WiFi.cpp:558-567).
 * The address (+IPSTA, the module's WiFi.localIP(), read live) costs two more exchanges,
 * so it is read only while the status is 3. */
static void unor4_link_status(void *ctx, wifi_conn_mgr_link_status_t *out)
{
  int32_t status = (int32_t)WiFi.status();

  (void)ctx;
  wifi_conn_mgr_wl_link(status, (status == WL_CONNECTED) ? unor4_has_address() : false, out);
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

static void unor4_info(void *ctx, wifi_conn_mgr_info_t *out)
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
  }
}

bool wifi_conn_mgr_arduino_port(wifi_conn_mgr_port_t *port)
{
  bool ok = false;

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
    port->lock = NULL;
    port->unlock = NULL;
    port->info = unor4_info;
    ok = true;
  }

  return ok;
}

#endif /* ARDUINO_UNOWIFIR4 */
