/**
 * @file owlink_store_nvs.h
 * @brief The store's backend on ESP-IDF and the Arduino ESP32 core: one NVS blob per slot in the
 *        namespace "owlink", encrypted when the partition is.
 *
 * The application initialises the partition first (nvs_flash_init() for "nvs", as Wi-Fi needs;
 * the Arduino core does it). Encryption and the partition: docs/storage.md#esp-idf-nvs
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_STORE_NVS_H
#define OWLINK_STORE_NVS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "extensions/storage/owlink_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A slot's size: the longest blob the backend reads. */
#define OWLINK_STORE_NVS_SLOT 2048U

/** The backend's context (static, the application's). */
typedef struct
{
  const char *partition; /**< the NVS partition's label ("nvs" by default), kept */
  uint32_t handle;       /* nvs_handle_t, open once init() succeeded */
  bool opened;
  int8_t cached;         /* the slot in cache; -1: none */
  uint8_t cache[OWLINK_STORE_NVS_SLOT];
} owlink_store_nvs_t;

/** Fill @p backend for NVS on @p partition (NULL: "nvs", else kept as a pointer); no NVS call
 *  until open. docs/storage.md#esp-idf-nvs */
owlink_result_t owlink_store_nvs(owlink_store_backend_t *backend, owlink_store_nvs_t *ctx,
                                 const char *partition);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_STORE_NVS_H */
