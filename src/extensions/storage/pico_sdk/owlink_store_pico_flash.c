/**
 * @file owlink_store_pico_flash.c
 * @brief The store's Pico SDK backend: two flash sectors, erased and programmed through
 *        flash_safe_execute(), read through the uncached XIP alias.
 *
 * Built with OWLINK_STORE_PICO_FLASH (the owlink_store_pico library), never under Arduino.
 * docs/storage.md#pico-sdk
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(OWLINK_STORE_PICO_FLASH) && !defined(ARDUINO)

#include "extensions/storage/pico_sdk/owlink_store_pico_flash.h"

#include <string.h>

#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "pico/flash.h"

#if defined(LIB_FREERTOS_KERNEL) && LIB_FREERTOS_KERNEL
#include "FreeRTOS.h"
#include "task.h"
#if configNUMBER_OF_CORES == 2
#define OWLINK_STORE_PICO_SMP 1
/* With static allocation the SDK reuses one stack and TCB for every lockout task. */
#if configSUPPORT_DYNAMIC_ALLOCATION != 1
#error "owlink_store_pico_flash under FreeRTOS SMP needs configSUPPORT_DYNAMIC_ALLOCATION 1"
#endif
#endif
#endif
#ifndef OWLINK_STORE_PICO_SMP
#define OWLINK_STORE_PICO_SMP 0
#endif

/* Reads go around the 16 KB XIP cache, to the bytes the flash calls write. */
#if defined(PICO_RP2350) && PICO_RP2350
#define OWLINK_STORE_PICO_UNCACHED XIP_NOCACHE_NOALLOC_NOTRANSLATE_BASE
#else
#define OWLINK_STORE_PICO_UNCACHED XIP_NOCACHE_NOALLOC_BASE
#endif

/* The end of the program in flash, from the linker script. */
extern char __flash_binary_end;

/* Inside flash_safe_execute(): one erase or one page program, interrupts off. */
static void owlink_store_pico_flash_run(void *param)
{
  owlink_store_pico_flash_t *ctx = (owlink_store_pico_flash_t *)param;

  ctx->ran = true;
  if (ctx->op_erase)
  {
    flash_range_erase(ctx->op_offset, FLASH_SECTOR_SIZE);
  }
  else
  {
    flash_range_program(ctx->op_offset, ctx->op_data, FLASH_PAGE_SIZE);
  }
}

/* One flash operation (ctx->op_*): true when the SDK says PICO_OK. Refused once latched, and
 * under FreeRTOS before the scheduler runs. */
static bool owlink_store_pico_flash_call(owlink_store_pico_flash_t *ctx)
{
  bool ok = false;
#if defined(LIB_FREERTOS_KERNEL) && LIB_FREERTOS_KERNEL
  bool running = (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING);
#else
  bool running = true;
#endif

  if (!ctx->latched && running)
  {
    int rc;
#if OWLINK_STORE_PICO_SMP
    /* At the top priority until the other core is released: nothing preempts the handshake. */
#if configUSE_MUTEXES == 1
    UBaseType_t base = uxTaskBasePriorityGet(NULL);
#else
    UBaseType_t base = uxTaskPriorityGet(NULL);
#endif
    vTaskPrioritySet(NULL, (UBaseType_t)(configMAX_PRIORITIES - 1));
#endif
    ctx->ran = false;
    rc = flash_safe_execute(owlink_store_pico_flash_run, ctx, ctx->lockout_timeout_ms);
#if OWLINK_STORE_PICO_SMP
    vTaskPrioritySet(NULL, base);
    if ((rc == PICO_ERROR_TIMEOUT) && !ctx->ran)
    {
      /* An entry timeout leaves the SDK's lockout task spinning on the other core. */
      ctx->latched = true;
    }
#endif
    ok = (rc == PICO_OK);
  }

  return ok;
}

static bool owlink_store_pico_flash_init(void *c)
{
  (void)c;
  return true;
}

static bool owlink_store_pico_flash_read(void *c, uint8_t slot, uint32_t offset, uint8_t *buf,
                                         size_t len)
{
  const owlink_store_pico_flash_t *ctx = (const owlink_store_pico_flash_t *)c;
  bool ok = (slot < 2U) && (offset <= FLASH_SECTOR_SIZE) &&
            (len <= ((size_t)FLASH_SECTOR_SIZE - offset));

  if (ok)
  {
    uintptr_t at = (uintptr_t)OWLINK_STORE_PICO_UNCACHED + ctx->offset +
                   ((uintptr_t)slot * FLASH_SECTOR_SIZE) + offset;

    (void)memcpy(buf, (const void *)at, len);
  }

  return ok;
}

static bool owlink_store_pico_flash_write(void *c, uint8_t slot, const uint8_t *data, size_t len)
{
  owlink_store_pico_flash_t *ctx = (owlink_store_pico_flash_t *)c;
  bool ok = (slot < 2U) && (len <= FLASH_SECTOR_SIZE);
  uint32_t base = ctx->offset + ((uint32_t)slot * FLASH_SECTOR_SIZE);
  size_t done = 0U;

  /* Whole pages straight from the buffer, each in its own call; the last through a page
   * padded with 0xFF. */
  while (ok && (done < len))
  {
    size_t n = len - done;

    ctx->op_erase = false;
    ctx->op_offset = base + (uint32_t)done;
    if (n >= FLASH_PAGE_SIZE)
    {
      ctx->op_data = &data[done];
      n = FLASH_PAGE_SIZE;
    }
    else
    {
      (void)memset(ctx->page, 0xFF, sizeof(ctx->page));
      (void)memcpy(ctx->page, &data[done], n);
      ctx->op_data = ctx->page;
    }
    ok = owlink_store_pico_flash_call(ctx);
    done += n;
  }

  return ok;
}

static bool owlink_store_pico_flash_erase(void *c, uint8_t slot)
{
  owlink_store_pico_flash_t *ctx = (owlink_store_pico_flash_t *)c;
  bool ok = (slot < 2U);

  if (ok)
  {
    ctx->op_erase = true;
    ctx->op_offset = ctx->offset + ((uint32_t)slot * FLASH_SECTOR_SIZE);
    ctx->op_data = NULL;
    ok = owlink_store_pico_flash_call(ctx);
  }

  return ok;
}

owlink_result_t owlink_store_pico_flash(owlink_store_backend_t *backend,
                                        owlink_store_pico_flash_t *ctx, uint32_t offset)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((backend != NULL) && (ctx != NULL))
  {
    uint32_t image_end = (uint32_t)((uintptr_t)&__flash_binary_end - (uintptr_t)XIP_BASE);

    if (((offset % FLASH_SECTOR_SIZE) != 0U) || (offset < image_end) ||
        (offset > ((uint32_t)PICO_FLASH_SIZE_BYTES - (2U * FLASH_SECTOR_SIZE))))
    {
      result = OWLINK_ERR_CONFIG;
    }
    else
    {
      (void)memset(ctx, 0, sizeof(*ctx));
      ctx->offset = offset;
      ctx->lockout_timeout_ms = OWLINK_STORE_PICO_FLASH_LOCKOUT_MS;
      backend->ctx = ctx;
      backend->init = owlink_store_pico_flash_init;
      backend->read = owlink_store_pico_flash_read;
      backend->write = owlink_store_pico_flash_write;
      backend->erase = owlink_store_pico_flash_erase;
      backend->slot_size = FLASH_SECTOR_SIZE;
      result = OWLINK_OK;
    }
  }

  return result;
}

#endif /* OWLINK_STORE_PICO_FLASH && !ARDUINO */
