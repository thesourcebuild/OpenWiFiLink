/**
 * @file example_store.h
 * @brief The storage example's store, shared by its two targets: what the manager starts with,
 *        and the serial console's commands.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef EXAMPLE_STORE_H
#define EXAMPLE_STORE_H

#include <stddef.h>

#include "owlink.h"

/* The networks, their pins and the configuration the manager starts with. */
typedef struct
{
  const owlink_network_t *networks;
  const owlink_bssid_t *bssids;
  size_t count;
  const owlink_config_t *config;
} example_setup_t;

/* Open the store (which loads it), or run on app_owlink_store_load_default()'s defaults. Reads
 * only, so it never stalls. */
void example_store_setup(example_setup_t *out);

/* A key from the serial console: 's' saves what the manager runs with (about 35 ms with
 * interrupts off while a flash sector is erased), 'e' erases. Other keys are ignored. */
void example_store_command(int key);

#endif /* EXAMPLE_STORE_H */
