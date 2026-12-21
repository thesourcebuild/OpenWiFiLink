/**
 * @file owlink_arduino.h
 * @brief OpenWiFiLink port for Arduino: the ESP32 core (3.0 or later), arduino-pico (Pico
 *        W / Pico 2 W) and the UNO R4 WiFi (WiFiS3). One file per core, each built only on
 *        its own board, so all of them sit in the library's one src/ folder.
 *
 * No lock: poll the manager and read its status from loop(). The UNO R4's status is a serial
 * round trip to its WiFi module: give it a poll period of 250 ms. Each core's calls, what
 * they block on and its limits: docs/ports.md#arduino.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ARDUINO_H
#define OWLINK_ARDUINO_H

#include <stdbool.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Set this board's core up and fill @p port, in setup() before WiFi.mode(WIFI_STA): OWLINK_OK,
 *  OWLINK_ERR_NULL, or (ESP32) OWLINK_ERR_PLATFORM. docs/ports.md#owlink_arduino_port */
owlink_result_t owlink_arduino_port(owlink_port_t *port);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ARDUINO_H */
