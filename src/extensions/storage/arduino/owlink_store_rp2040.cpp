/**
 * @file owlink_store_rp2040.cpp
 * @brief The store's arduino-pico backend: the two 4 KB flash sectors below the file system
 *        (below the EEPROM sector without one), erased and programmed as the core's own
 *        EEPROM.commit() does, read through the uncached XIP alias.
 *
 * docs/storage.md#arduino
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)

#include <Arduino.h>
#include <string.h>

#include "extensions/storage/arduino/owlink_store_arduino.h"

extern "C" {
#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
}

/* From arduino-pico's linker script: the file system's start and the program's end. */
extern "C" uint8_t _FS_start;
extern "C" uint8_t __flash_binary_end;

#if defined(PICO_RP2350) && PICO_RP2350
#define OWLINK_STORE_RP2040_UNCACHED XIP_NOCACHE_NOALLOC_NOTRANSLATE_BASE
#else
#define OWLINK_STORE_RP2040_UNCACHED XIP_NOCACHE_NOALLOC_BASE
#endif

namespace
{
uint32_t s_offset;                /* the first slot's sector, from the start of the flash */
uint8_t s_page[FLASH_PAGE_SIZE];  /* the last, padded page of a write */

/* One erase (data NULL) or one page program, with the other core idle and interrupts off. */
void owlink_store_rp2040_flash(uint32_t offset, const uint8_t *data)
{
#ifndef __FREERTOS
  noInterrupts();
#endif
  rp2040.idleOtherCore();
  if (data == NULL)
  {
    flash_range_erase(offset, FLASH_SECTOR_SIZE);
  }
  else
  {
    flash_range_program(offset, data, FLASH_PAGE_SIZE);
  }
  rp2040.resumeOtherCore();
#ifndef __FREERTOS
  interrupts();
#endif
}

bool owlink_store_rp2040_init(void *c)
{
  (void)c;
  return true;
}

bool owlink_store_rp2040_read(void *c, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len)
{
  bool ok = (slot < 2U) && (offset <= FLASH_SECTOR_SIZE) &&
            (len <= ((size_t)FLASH_SECTOR_SIZE - offset));

  (void)c;
  if (ok)
  {
    uintptr_t at = (uintptr_t)OWLINK_STORE_RP2040_UNCACHED + s_offset +
                   ((uintptr_t)slot * FLASH_SECTOR_SIZE) + offset;

    (void)memcpy(buf, (const void *)at, len);
  }
  return ok;
}

bool owlink_store_rp2040_write(void *c, uint8_t slot, const uint8_t *data, size_t len)
{
  bool ok = (slot < 2U) && (len <= FLASH_SECTOR_SIZE);
  uint32_t base = s_offset + ((uint32_t)slot * FLASH_SECTOR_SIZE);
  size_t done = 0U;

  (void)c;
  /* Whole pages from the buffer, the last through a page padded with 0xFF, each on its own. */
  while (ok && (done < len))
  {
    size_t n = len - done;
    const uint8_t *page = &data[done];

    if (n < FLASH_PAGE_SIZE)
    {
      (void)memset(s_page, 0xFF, sizeof(s_page));
      (void)memcpy(s_page, &data[done], n);
      page = s_page;
    }
    else
    {
      n = FLASH_PAGE_SIZE;
    }
    owlink_store_rp2040_flash(base + (uint32_t)done, page);
    done += n;
  }
  return ok;
}

bool owlink_store_rp2040_erase(void *c, uint8_t slot)
{
  bool ok = (slot < 2U);

  (void)c;
  if (ok)
  {
    owlink_store_rp2040_flash(s_offset + ((uint32_t)slot * FLASH_SECTOR_SIZE), NULL);
  }
  return ok;
}
} // namespace

owlink_result_t owlink_store_arduino(owlink_store_backend_t *backend)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (backend != NULL)
  {
    uint32_t fs_start = (uint32_t)((uintptr_t)&_FS_start - (uintptr_t)XIP_BASE);
    uint32_t image_end = (uint32_t)((uintptr_t)&__flash_binary_end - (uintptr_t)XIP_BASE);

    if ((fs_start < (2U * FLASH_SECTOR_SIZE)) ||
        ((fs_start - (2U * FLASH_SECTOR_SIZE)) < image_end) ||
        ((fs_start % FLASH_SECTOR_SIZE) != 0U))
    {
      result = OWLINK_ERR_CONFIG; /* the sketch reaches the two sectors */
    }
    else
    {
      s_offset = fs_start - (2U * FLASH_SECTOR_SIZE);
      backend->ctx = NULL;
      backend->init = owlink_store_rp2040_init;
      backend->read = owlink_store_rp2040_read;
      backend->write = owlink_store_rp2040_write;
      backend->erase = owlink_store_rp2040_erase;
      backend->slot_size = FLASH_SECTOR_SIZE;
      result = OWLINK_OK;
    }
  }
  return result;
}

#endif /* ARDUINO_ARCH_RP2040 && !ARDUINO_ARCH_MBED */
