/**
 * @file owlink_store_nvs.c
 * @brief The store's NVS backend (ESP-IDF and the Arduino ESP32 core): blobs "slot0" and
 *        "slot1" in the namespace "owlink", read whole into a cache.
 *
 * With ARDUINO it also defines owlink_store_arduino(). docs/storage.md#esp-idf-nvs
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ESP_PLATFORM)

#include "extensions/storage/esp_idf/owlink_store_nvs.h"

#include <string.h>

#include "nvs.h"

#if defined(ARDUINO)
#include "extensions/storage/arduino/owlink_store_arduino.h"
#endif

#define OWLINK_STORE_NVS_NAMESPACE "owlink"

static const char *const owlink_store_nvs_keys[2] = {"slot0", "slot1"};

/* Open the namespace once: a reopen of the store keeps the handle. */
static bool owlink_store_nvs_init(void *c)
{
  owlink_store_nvs_t *ctx = (owlink_store_nvs_t *)c;

  if (!ctx->opened)
  {
    nvs_handle_t handle = 0U;

    if (nvs_open_from_partition(ctx->partition, OWLINK_STORE_NVS_NAMESPACE, NVS_READWRITE,
                                &handle) == ESP_OK)
    {
      ctx->handle = (uint32_t)handle;
      ctx->opened = true;
    }
  }

  return ctx->opened;
}

/* The slot's blob into the cache (NVS reads a blob only whole). A missing key, or a blob
 * longer than the cache (never valid here), reads as erased: 0xFF. */
static bool owlink_store_nvs_fill(owlink_store_nvs_t *ctx, uint8_t slot)
{
  bool ok = true;

  if (ctx->cached != (int8_t)slot)
  {
    size_t len = 0U;
    esp_err_t err = nvs_get_blob((nvs_handle_t)ctx->handle, owlink_store_nvs_keys[slot], NULL,
                                 &len);

    (void)memset(ctx->cache, 0xFF, sizeof(ctx->cache));
    if ((err == ESP_OK) && (len <= sizeof(ctx->cache)))
    {
      ok = (nvs_get_blob((nvs_handle_t)ctx->handle, owlink_store_nvs_keys[slot], ctx->cache,
                         &len) == ESP_OK);
      if (ok && (len < sizeof(ctx->cache)))
      {
        (void)memset(&ctx->cache[len], 0xFF, sizeof(ctx->cache) - len);
      }
    }
    else if ((err == ESP_ERR_NVS_NOT_FOUND) || (err == ESP_OK))
    {
      /* Erased, or too long to be a record of ours. */
    }
    else
    {
      ok = false;
    }
    ctx->cached = ok ? (int8_t)slot : (int8_t)-1;
  }

  return ok;
}

static bool owlink_store_nvs_read(void *c, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len)
{
  owlink_store_nvs_t *ctx = (owlink_store_nvs_t *)c;
  bool ok = ctx->opened && (slot < 2U) && (offset <= OWLINK_STORE_NVS_SLOT) &&
            (len <= ((size_t)OWLINK_STORE_NVS_SLOT - offset));

  if (ok)
  {
    ok = owlink_store_nvs_fill(ctx, slot);
  }
  if (ok)
  {
    (void)memcpy(buf, &ctx->cache[offset], len);
  }

  return ok;
}

/* Set and commit; the cache emptied, so a save's read-back reads NVS again. */
static bool owlink_store_nvs_write(void *c, uint8_t slot, const uint8_t *data, size_t len)
{
  owlink_store_nvs_t *ctx = (owlink_store_nvs_t *)c;
  bool ok = ctx->opened && (slot < 2U) && (len <= OWLINK_STORE_NVS_SLOT);

  ctx->cached = -1;
  if (ok)
  {
    ok = (nvs_set_blob((nvs_handle_t)ctx->handle, owlink_store_nvs_keys[slot], data, len) ==
          ESP_OK) &&
         (nvs_commit((nvs_handle_t)ctx->handle) == ESP_OK);
  }

  return ok;
}

/* Erase the key (absent is fine) and commit; the cache emptied. */
static bool owlink_store_nvs_erase(void *c, uint8_t slot)
{
  owlink_store_nvs_t *ctx = (owlink_store_nvs_t *)c;
  bool ok = ctx->opened && (slot < 2U);

  ctx->cached = -1;
  if (ok)
  {
    esp_err_t err = nvs_erase_key((nvs_handle_t)ctx->handle, owlink_store_nvs_keys[slot]);

    ok = ((err == ESP_OK) || (err == ESP_ERR_NVS_NOT_FOUND)) &&
         (nvs_commit((nvs_handle_t)ctx->handle) == ESP_OK);
  }

  return ok;
}

owlink_result_t owlink_store_nvs(owlink_store_backend_t *backend, owlink_store_nvs_t *ctx,
                                 const char *partition)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((backend != NULL) && (ctx != NULL))
  {
    (void)memset(ctx, 0, sizeof(*ctx));
    ctx->partition = (partition != NULL) ? partition : NVS_DEFAULT_PART_NAME;
    ctx->cached = -1;
    backend->ctx = ctx;
    backend->init = owlink_store_nvs_init;
    backend->read = owlink_store_nvs_read;
    backend->write = owlink_store_nvs_write;
    backend->erase = owlink_store_nvs_erase;
    backend->slot_size = OWLINK_STORE_NVS_SLOT;
    result = OWLINK_OK;
  }

  return result;
}

#if defined(ARDUINO)
/* The Arduino ESP32 core: NVS's default partition, which the core initialises. Set up once, so a
 * second call keeps the open handle. */
owlink_result_t owlink_store_arduino(owlink_store_backend_t *backend)
{
  static owlink_store_nvs_t s_ctx;
  static owlink_store_backend_t s_backend;
  static bool s_ready = false;
  owlink_result_t result = OWLINK_ERR_NULL;

  if (backend != NULL)
  {
    if (!s_ready)
    {
      (void)owlink_store_nvs(&s_backend, &s_ctx, NULL);
      s_ready = true;
    }
    *backend = s_backend;
    result = OWLINK_OK;
  }

  return result;
}
#endif

#endif /* ESP_PLATFORM */
