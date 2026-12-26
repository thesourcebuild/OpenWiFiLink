/**
 * @file owlink_esp_idf_ping.h
 * @brief The ESP32 ports' health probe: one ICMP echo per esp_ping session. Built with
 *        ESP_PLATFORM (ESP-IDF and the Arduino ESP32 core); the ESP-IDF port and the Arduino
 *        ESP32 port share it.
 *
 * The module's own spinlock guards its session, result and session count; it is never held
 * across a call that allocates, nor while the notify hook runs. docs/ports.md#probes
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ESP_IDF_PING_H
#define OWLINK_ESP_IDF_PING_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A hook of the caller's, given @p arg from owlink_esp_idf_ping_setup(). */
typedef void (*owlink_esp_idf_ping_hook_t)(void *arg);

/** Set the hook before any other call: @p notify (NULL: none) runs when a probe ends. */
void owlink_esp_idf_ping_setup(owlink_esp_idf_ping_hook_t notify, void *arg);
/** One echo to @p target in a new session, waited for @p timeout_ms. False (skipped) for
 *  0.0.0.0 (the port resolves the gateway), at the session cap, or with no session made. */
bool owlink_esp_idf_ping_start(const uint8_t target[4], uint32_t timeout_ms);
/** The latest probe: RUNNING (also once abandoned), OK or FAILED. */
owlink_probe_read_t owlink_esp_idf_ping_read(void);
/** Abandon the probe in flight: its session is stopped, and its result no longer counts. */
void owlink_esp_idf_ping_abandon(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ESP_IDF_PING_H */
