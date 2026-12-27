/**
 * @file owlink_store_pico_flash.h
 * @brief The store's backend on the Pico SDK: two 4 KB sectors of the board's flash, written
 *        through flash_safe_execute(), so interrupts are off only around each erase and page.
 *
 * Link the INTERFACE library owlink_store_pico (ports/pico_w/CMakeLists.txt). The region, the
 * stall, and the FreeRTOS and multicore settings: docs/storage.md#pico-sdk
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_STORE_PICO_FLASH_H
#define OWLINK_STORE_PICO_FLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pico.h"
#include "extensions/storage/owlink_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Kept free at the end of the flash: BTstack's bank (8 KB, used or not), and on RP2350 the
 *  sector the SDK reserves after it. */
#ifndef OWLINK_STORE_PICO_FLASH_RESERVED
#if defined(PICO_RP2350) && PICO_RP2350 && defined(PICO_RP2350_A2_SUPPORTED) && \
    PICO_RP2350_A2_SUPPORTED
#define OWLINK_STORE_PICO_FLASH_RESERVED (3U * 4096U)
#else
#define OWLINK_STORE_PICO_FLASH_RESERVED (2U * 4096U)
#endif
#endif

/** The default region: the two sectors below the reserved end of the flash. */
#define OWLINK_STORE_PICO_FLASH_OFFSET                                                        \
  ((uint32_t)PICO_FLASH_SIZE_BYTES - OWLINK_STORE_PICO_FLASH_RESERVED - (2U * 4096U))

/** How long a flash call waits for the other core to pause (interrupts on meanwhile). */
#define OWLINK_STORE_PICO_FLASH_LOCKOUT_MS 500U

/** The backend's context (static, the application's). */
typedef struct
{
  uint32_t offset;             /**< the first slot's sector, from the start of the flash */
  uint32_t lockout_timeout_ms; /**< OWLINK_STORE_PICO_FLASH_LOCKOUT_MS unless changed */
  bool latched;                /**< FreeRTOS SMP: a lockout timed out; flash calls refused */
  bool ran;                    /* set by the flash call, to tell an entry timeout */
  bool op_erase;
  uint32_t op_offset;
  const uint8_t *op_data;
  uint8_t page[256];           /* the last, padded page of a write */
} owlink_store_pico_flash_t;

/** Fill @p backend for two sectors at @p offset (sector-aligned, after the program, inside the
 *  flash, else OWLINK_ERR_CONFIG); no flash access. docs/storage.md#pico-sdk */
owlink_result_t owlink_store_pico_flash(owlink_store_backend_t *backend,
                                        owlink_store_pico_flash_t *ctx, uint32_t offset);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_STORE_PICO_FLASH_H */
