/**
 * @file owlink_ring.h
 * @brief A byte ring buffer in the caller's storage: one writer and one reader, no lock, whole
 *        writes or none. Safe across an interrupt and a task, or across two cores.
 *
 * The head is written only by the writer and the tail only by the reader: acquire/release
 * atomics with GCC and Clang, volatile with a barrier with MSVC. docs/provisioning.md#the-ring
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RING_H
#define OWLINK_RING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "owlink_result.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A ring (the caller's, static): its storage and two free-running indices. */
typedef struct
{
  uint8_t *buf;
  uint32_t size; /**< a power of two, 2 or more */
  uint32_t head; /**< bytes ever put; written by the writer only */
  uint32_t tail; /**< bytes ever got; written by the reader only */
} owlink_ring_t;

/** Set up @p r over @p storage of @p size bytes (a power of two, at least 2), empty. */
owlink_result_t owlink_ring_init(owlink_ring_t *r, uint8_t *storage, uint32_t size);

/** The writer: put all @p len bytes, or none when they don't fit (false). */
bool owlink_ring_put(owlink_ring_t *r, const uint8_t *data, size_t len);

/** The reader: get up to @p len bytes into @p buf; the bytes got. */
size_t owlink_ring_get(owlink_ring_t *r, uint8_t *buf, size_t len);

/** Bytes waiting (either side). */
size_t owlink_ring_used(const owlink_ring_t *r);

/** Room for the writer (either side). */
size_t owlink_ring_free(const owlink_ring_t *r);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RING_H */
