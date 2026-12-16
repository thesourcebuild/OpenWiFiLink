/**
 * @file owlink_arduino.h
 * @brief OpenWiFiLink port for Arduino: the ESP32 core (3.0 or later), arduino-pico (Pico
 *        W / Pico 2 W) and the UNO R4 WiFi (WiFiS3). One file per core, each built only on
 *        its own board, so all of them sit in the library's one src/ folder.
 *
 * No lock: poll the manager and read its status from loop(). The UNO R4's status is a serial
 * round trip to its WiFi module: give it a poll period of 250 ms. See README.md for each
 * core's calls, what they block on, and its limits.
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

/**
 * Initialise the port for this board's core and fill @p port. Call in setup(), before
 * WiFi.mode(WIFI_STA) (the UNO R4 has no mode(): its begin() selects station mode).
 * Returns false when a step failed.
 */
bool owlink_arduino_port(owlink_port_t *port);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ARDUINO_H */
