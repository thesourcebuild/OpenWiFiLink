/**
 * @file owlink_store_arduino.h
 * @brief The store's backend on the board's own storage, one call for each Arduino core
 *        OpenWiFiLink supports: NVS on the ESP32, flash on arduino-pico, data flash on the UNO R4.
 *
 * A sketch includes <owlink_arduino.h> first (the IDE finds the library by a header in its
 * src/), then this one. Each board's region and its limits: docs/storage.md#arduino
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_STORE_ARDUINO_H
#define OWLINK_STORE_ARDUINO_H

#include "extensions/storage/owlink_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fill @p backend for the board's own storage (its context static; a second call gives the
 *  same); OWLINK_ERR_CONFIG when the sketch reaches the region. docs/storage.md#arduino */
owlink_result_t owlink_store_arduino(owlink_store_backend_t *backend);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_STORE_ARDUINO_H */
