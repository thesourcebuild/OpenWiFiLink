/**
 * @file owlink_ring.c
 * @brief The ring buffer: free-running 32-bit indices, the data written before the index that
 *        publishes it and read after the index that reveals it.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/serial/owlink_ring.h"

#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define OWLINK_RING_LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define OWLINK_RING_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#elif defined(_MSC_VER)
#include <intrin.h>
#if defined(_M_ARM64)
#define OWLINK_RING_FENCE() __dmb(_ARM64_BARRIER_ISH)
#else
#define OWLINK_RING_FENCE() _ReadWriteBarrier() /* x86 and x64 keep stores and loads in order */
#endif
static uint32_t owlink_ring_load(const uint32_t *p)
{
  uint32_t v = *(const volatile uint32_t *)p;

  OWLINK_RING_FENCE();
  return v;
}

static void owlink_ring_store(uint32_t *p, uint32_t v)
{
  OWLINK_RING_FENCE();
  *(volatile uint32_t *)p = v;
}
#define OWLINK_RING_LOAD(p) owlink_ring_load(p)
#define OWLINK_RING_STORE(p, v) owlink_ring_store((p), (v))
#else
#error "owlink_ring: needs GCC or Clang atomics, or MSVC"
#endif

owlink_result_t owlink_ring_init(owlink_ring_t *r, uint8_t *storage, uint32_t size)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((r != NULL) && (storage != NULL))
  {
    result = ((size >= 2U) && ((size & (size - 1U)) == 0U)) ? OWLINK_OK : OWLINK_ERR_CONFIG;
  }
  if (result == OWLINK_OK)
  {
    r->buf = storage;
    r->size = size;
    r->head = 0U;
    r->tail = 0U;
  }

  return result;
}

size_t owlink_ring_used(const owlink_ring_t *r)
{
  uint32_t head = OWLINK_RING_LOAD(&r->head);
  uint32_t tail = OWLINK_RING_LOAD(&r->tail);

  return (size_t)(head - tail);
}

size_t owlink_ring_free(const owlink_ring_t *r)
{
  return (size_t)r->size - owlink_ring_used(r);
}

bool owlink_ring_put(owlink_ring_t *r, const uint8_t *data, size_t len)
{
  uint32_t head = OWLINK_RING_LOAD(&r->head); /* the writer's own index */
  uint32_t tail = OWLINK_RING_LOAD(&r->tail);
  bool fits = (len <= (size_t)(r->size - (head - tail)));

  if (fits && (len > 0U))
  {
    uint32_t at = head & (r->size - 1U);
    size_t first = (size_t)(r->size - at);

    if (first > len)
    {
      first = len;
    }
    (void)memcpy(&r->buf[at], data, first);
    (void)memcpy(r->buf, &data[first], len - first);
    OWLINK_RING_STORE(&r->head, head + (uint32_t)len);
  }

  return fits;
}

size_t owlink_ring_get(owlink_ring_t *r, uint8_t *buf, size_t len)
{
  uint32_t tail = OWLINK_RING_LOAD(&r->tail); /* the reader's own index */
  uint32_t head = OWLINK_RING_LOAD(&r->head);
  size_t n = (size_t)(head - tail);

  if (n > len)
  {
    n = len;
  }
  if (n > 0U)
  {
    uint32_t at = tail & (r->size - 1U);
    size_t first = (size_t)(r->size - at);

    if (first > n)
    {
      first = n;
    }
    (void)memcpy(buf, &r->buf[at], first);
    (void)memcpy(&buf[first], r->buf, n - first);
    OWLINK_RING_STORE(&r->tail, tail + (uint32_t)n);
  }

  return n;
}
