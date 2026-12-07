/**
 * @file wifi_conn_mgr_arduino_rp2040.cpp
 * @brief wifi_conn_mgr port for arduino-pico on the Pico W / Pico 2 W (see
 *        wifi_conn_mgr_arduino.h).
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)

#include <Arduino.h>
#include <WiFi.h>
#include <pico/cyw43_arch.h>
#include "wifi_conn_mgr_map.h"
#include "wifi_conn_mgr_arduino.h"

/* wifi_conn_mgr_map.c uses these numbers: a driver that renumbers fails the build here. */
static_assert(CYW43_LINK_DOWN == WIFI_CONN_MGR_CYW43_LINK_DOWN, "cyw43 link codes changed");
static_assert(CYW43_LINK_JOIN == WIFI_CONN_MGR_CYW43_LINK_JOIN, "cyw43 link codes changed");
static_assert(CYW43_LINK_UP == WIFI_CONN_MGR_CYW43_LINK_UP, "cyw43 link codes changed");
static_assert(CYW43_LINK_FAIL == WIFI_CONN_MGR_CYW43_LINK_FAIL, "cyw43 link codes changed");
static_assert(CYW43_LINK_NONET == WIFI_CONN_MGR_CYW43_LINK_NONET, "cyw43 link codes changed");
static_assert(CYW43_LINK_BADAUTH == WIFI_CONN_MGR_CYW43_LINK_BADAUTH, "cyw43 link codes changed");

/* Armed by join(): a fall back to DOWN before UP means the attempt ended. */
static wifi_conn_mgr_cyw43_join_t s_join;

static int32_t rp2040_link_code(void)
{
  return (int32_t)cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
}

/* beginNoBlock() first tears the station interface down, then starts the join; with the
 * port's WiFi.setTimeout(0) the core's join code makes no retries of its own. It returns
 * WL_IDLE_STATUS when the core could not start the join (CYW43shim.cpp, WiFiClass.cpp):
 * cyw43_wifi_join() failed, and the chip's join state, so its link code, still shows the
 * previous attempt (cyw43_ctrl.c writes it only on success, and leave() doesn't reset it).
 * Otherwise it returns the status of the join it started.
 * - Secured network: the core returns as soon as the join has started, so WL_IDLE_STATUS
 *   always means it didn't.
 * - Open network (no password): the core waits for the attempt and returns WL_IDLE_STATUS
 *   also when it failed. A link code that changed during the call is that attempt's result;
 *   an unchanged one can't be told from a join that didn't start and is taken as one
 *   (DRIVER_ERROR), so a chip that can't start joins still escalates to a radio restart. */
static bool rp2040_join(void *ctx, const char *ssid, const char *password)
{
  int32_t before = rp2040_link_code();
  int32_t after;
  bool started;

  (void)ctx;
  started = (WiFi.beginNoBlock(ssid, password) != WL_IDLE_STATUS);
  if (!started && (password == NULL))
  {
    after = rp2040_link_code();
    started = (after != before) && ((after == CYW43_LINK_FAIL) || (after == CYW43_LINK_NONET) ||
                                    (after == CYW43_LINK_BADAUTH));
  }
  if (started)
  {
    wifi_conn_mgr_cyw43_arm(&s_join);
  }
  else
  {
    wifi_conn_mgr_cyw43_disarm(&s_join);
  }

  return started;
}

static void rp2040_leave(void *ctx)
{
  (void)ctx;
  wifi_conn_mgr_cyw43_disarm(&s_join);
  (void)WiFi.disconnect();
}

/* The core's WiFi.status() folds the three failure codes into one, so the port reads the
 * same two inputs it does: the chip's link code and the address. JOIN without an address is
 * JOINING (nothing public tells association from DHCP here). After a drop the core's
 * link-down hook clears the join state, so a drop is DOWN: LINK_LOST and a fresh join. */
static void rp2040_link_status(void *ctx, wifi_conn_mgr_link_status_t *out)
{
  int32_t code = rp2040_link_code();

  (void)ctx;
  if (code == CYW43_LINK_JOIN)
  {
    code = (WiFi.localIP() != IPAddress(0U, 0U, 0U, 0U)) ? (int32_t)CYW43_LINK_UP
                                                          : (int32_t)CYW43_LINK_JOIN;
  }
  wifi_conn_mgr_cyw43_link(&s_join, code, out);
}

/* Power-cycle the chip: powerOff() leaves and powers it off; powerOn(false) powers it up
 * and reloads its firmware without rejoining (the manager joins). lwIP stays up. */
static void rp2040_radio_restart(void *ctx)
{
  (void)ctx;
  wifi_conn_mgr_cyw43_disarm(&s_join);
  (void)WiFi.powerOff();
  (void)WiFi.powerOn(false);
}

static uint32_t rp2040_now_ms(void *ctx)
{
  (void)ctx;
  return (uint32_t)millis();
}

static uint32_t rp2040_rand32(void *ctx)
{
  (void)ctx;
  return rp2040.hwrand32();
}

static void rp2040_info(void *ctx, wifi_conn_mgr_info_t *out)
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
    out->has_channel = true;
    out->channel = (uint8_t)WiFi.channel();
  }
}

bool wifi_conn_mgr_arduino_port(wifi_conn_mgr_port_t *port)
{
  bool ok = false;

  if (port != NULL)
  {
    wifi_conn_mgr_cyw43_disarm(&s_join);
    /* No retries inside the core's join code: the manager is the only owner. */
    WiFi.setTimeout(0);

    memset(port, 0, sizeof(*port));
    port->ctx = NULL;
    port->join = rp2040_join;
    port->leave = rp2040_leave;
    port->link_status = rp2040_link_status;
    port->radio_restart = rp2040_radio_restart;
    port->now_ms = rp2040_now_ms;
    port->rand32 = rp2040_rand32;
    port->lock = NULL;
    port->unlock = NULL;
    port->info = rp2040_info;
    ok = true;
  }

  return ok;
}

#endif /* ARDUINO_ARCH_RP2040 && !ARDUINO_ARCH_MBED */
