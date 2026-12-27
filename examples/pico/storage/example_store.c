/**
 * @file example_store.c
 * @brief The storage example's store, on the board's flash (owlink_store_pico). With nothing
 *        saved, the manager runs on the application's defaults, the networks of
 *        examples/pico/basic/wifi_credentials.h, which the store never saves by itself: type
 *        s on the serial console to save them, e to erase (a factory reset). A provisioning
 *        step would save what the user entered instead.
 *
 * SPDX-License-Identifier: MIT
 */

#include "example_store.h"

#include <stdbool.h>
#include <stdio.h>

#include "extensions/storage/owlink_store.h"
#include "extensions/storage/pico_sdk/owlink_store_pico_flash.h"

/* Your network, in a file git ignores: copy examples/pico/basic/wifi_credentials.example.h to
 * wifi_credentials.h there. */
#if defined(__has_include)
#if !__has_include("../basic/wifi_credentials.h")
#error "Copy examples/pico/basic/wifi_credentials.example.h to wifi_credentials.h"
#endif
#endif
#include "../basic/wifi_credentials.h"
/* The optional second network, which older wifi_credentials.h files don't have. */
#ifndef WIFI_SSID2
#define WIFI_SSID2 ""
#endif
#ifndef WIFI_PASSWORD2
#define WIFI_PASSWORD2 ""
#endif

static owlink_store_pico_flash_t s_flash;
static owlink_store_t s_store;
static owlink_store_data_t s_data; /* a record or the defaults: the manager borrows it */
static bool s_store_ok;            /* the store opened: s and e work */

static const owlink_network_t s_builtin[2] = {{WIFI_SSID, WIFI_PASSWORD},
                                              {WIFI_SSID2, WIFI_PASSWORD2}};

/* The application's defaults: your networks, with a scan first and the stronger one joined,
 * and a ping to the gateway every 30 s while connected. */
static owlink_result_t app_owlink_store_load_default(void *user, owlink_store_data_t *out)
{
  owlink_config_t cfg;

  (void)user;
  (void)owlink_config_defaults(&cfg);
  cfg.select = (uint8_t)OWLINK_SELECT_STRONGEST;
  cfg.health_period_ms = 30000U;
  return owlink_store_data_fill(out, s_builtin, NULL, (WIFI_SSID2[0] != '\0') ? 2U : 1U, &cfg);
}

void example_store_setup(example_setup_t *out)
{
  owlink_store_backend_t backend;
  owlink_result_t result;

  result = owlink_store_pico_flash(&backend, &s_flash, OWLINK_STORE_PICO_FLASH_OFFSET);
  if (result == OWLINK_OK)
  {
    result = owlink_store_open(&s_store, &backend, app_owlink_store_load_default, NULL, &s_data);
  }
  s_store_ok = (result == OWLINK_OK) || (result == OWLINK_ERR_NO_ENTRY);
  if (result == OWLINK_OK)
  {
    printf("STORE loaded record %lu: %u network(s) (e erases)\n",
           (unsigned long)s_data.sequence, (unsigned int)s_data.count);
  }
  else if (s_store_ok && (s_data.count > 0U))
  {
    printf("STORE empty: running on the defaults (s saves them, e erases)\n");
  }
  else
  {
    /* The store can't be used (or the defaults failed): the defaults, without the store. */
    printf("STORE unavailable: %s\n", owlink_result_name(result));
    (void)app_owlink_store_load_default(NULL, &s_data);
  }
  out->networks = s_data.networks;
  out->bssids = s_data.bssids;
  out->count = s_data.count;
  out->config = &s_data.config;
}

void example_store_command(int key)
{
  owlink_result_t result;

  if ((key == 's') || (key == 'e'))
  {
    if (!s_store_ok)
    {
      printf("STORE unavailable\n");
    }
    else if (key == 's')
    {
      result = owlink_store_save(&s_store, s_data.networks, s_data.bssids, s_data.count,
                                 s_data.has_config ? &s_data.config : NULL);
      printf("STORE save: %s (record %lu)\n", owlink_result_name(result),
             (unsigned long)s_store.highest);
    }
    else
    {
      result = owlink_store_erase(&s_store);
      printf("STORE erase: %s (the next boot runs on the defaults)\n",
             owlink_result_name(result));
    }
  }
}
