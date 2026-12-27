/**
 * @file owlink_store_unor4.cpp
 * @brief The store's UNO R4 WiFi backend: the first 4 KB of the 8 KB data flash, two 2 KB slots
 *        of two 1 KB blocks, through the core's DataFlashBlockDevice.
 *
 * Never DataFlashBlockDevice::init(): it leaves the driver open, after which read() fails and
 * erase() erases nothing (renesas_uno 1.6.0); and erase() is called per 1 KB block, since its
 * loop doesn't advance. The EEPROM library uses the same data flash. docs/storage.md#arduino
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_UNOWIFIR4)

#include <Arduino.h>
#include <DataFlashBlockDevice.h>

#include "extensions/storage/arduino/owlink_store_arduino.h"

namespace
{
const uint32_t OWLINK_STORE_UNOR4_SLOT = 2048U;
const uint32_t OWLINK_STORE_UNOR4_BLOCK = 1024U;

bool owlink_store_unor4_init(void *c)
{
  (void)c;
  return true;
}

bool owlink_store_unor4_read(void *c, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len)
{
  bool ok = (slot < 2U) && (offset <= OWLINK_STORE_UNOR4_SLOT) &&
            (len <= (size_t)(OWLINK_STORE_UNOR4_SLOT - offset));

  (void)c;
  if (ok && (len > 0U))
  {
    ok = DataFlashBlockDevice::getInstance().read(buf, (slot * OWLINK_STORE_UNOR4_SLOT) + offset,
                                                  len) == 0;
  }
  return ok;
}

bool owlink_store_unor4_write(void *c, uint8_t slot, const uint8_t *data, size_t len)
{
  bool ok = (slot < 2U) && (len <= OWLINK_STORE_UNOR4_SLOT);

  (void)c;
  if (ok && (len > 0U))
  {
    ok = DataFlashBlockDevice::getInstance().program(data, slot * OWLINK_STORE_UNOR4_SLOT, len) ==
         0;
  }
  return ok;
}

bool owlink_store_unor4_erase(void *c, uint8_t slot)
{
  bool ok = (slot < 2U);
  uint32_t block = 0U;

  (void)c;
  while (ok && (block < (OWLINK_STORE_UNOR4_SLOT / OWLINK_STORE_UNOR4_BLOCK)))
  {
    ok = DataFlashBlockDevice::getInstance().erase(
             (slot * OWLINK_STORE_UNOR4_SLOT) + (block * OWLINK_STORE_UNOR4_BLOCK),
             OWLINK_STORE_UNOR4_BLOCK) == 0;
    block++;
  }
  return ok;
}
} // namespace

owlink_result_t owlink_store_arduino(owlink_store_backend_t *backend)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (backend != NULL)
  {
    backend->ctx = NULL;
    backend->init = owlink_store_unor4_init;
    backend->read = owlink_store_unor4_read;
    backend->write = owlink_store_unor4_write;
    backend->erase = owlink_store_unor4_erase;
    backend->slot_size = OWLINK_STORE_UNOR4_SLOT;
    result = OWLINK_OK;
  }
  return result;
}

#endif /* ARDUINO_UNOWIFIR4 */
