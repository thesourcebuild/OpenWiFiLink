/**
 * @file owlink_prov_arduino.h
 * @brief Provisioning's port for Arduino, one per core: the ESP32 core (the access point beside
 *        the station, the page over sockets), arduino-pico (the access point stopped for each
 *        try, the page over lwIP) and the UNO R4 WiFi (one mode at a time, the page over
 *        WiFiS3). Improv on a serial port the sketch begins first.
 *
 * A sketch includes <owlink_arduino.h> first, then this one. Each core's rules (the serial
 * buffers, the console, what blocks): docs/provisioning.md#arduino
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_ARDUINO_H
#define OWLINK_PROV_ARDUINO_H

#include "extensions/provisioning/owlink_prov.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fill @p port for this board's core (its context static; a second call gives the same):
 *  OWLINK_OK or OWLINK_ERR_NULL. */
owlink_result_t owlink_prov_arduino_port(owlink_prov_port_t *port);

#ifdef __cplusplus
}

#include <Arduino.h>

/** Improv on @p s, begun by the sketch first (binary; each core's write rule). */
owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, Stream &s);

#if defined(ARDUINO_ARCH_ESP32)
#include "soc/soc_caps.h"

/** A UART given setTxBufferSize(1024) and setRxBufferSize(512) before begin(): OWLINK_ERR_CONFIG
 *  without that ring, OWLINK_ERR_UNSUPPORTED before core 4.0. */
owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, HardwareSerial &uart);

#if SOC_USB_SERIAL_JTAG_SUPPORTED
/** USB-Serial-JTAG, given setTxBufferSize(1024) and setRxBufferSize(512) before begin(). */
owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, HWCDC &usb);
#endif
#endif /* ARDUINO_ARCH_ESP32 */

#endif /* __cplusplus */

#endif /* OWLINK_PROV_ARDUINO_H */
