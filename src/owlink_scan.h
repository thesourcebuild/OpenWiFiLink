/**
 * @file owlink_scan.h
 * @brief Internal to owlink.c: the port's scan as the core uses it, before a choice of network
 *        (SCANNING). owlink_get_scan_entry(), the public reader, is defined in owlink_scan.c.
 *
 * Only the polling task calls these, outside the lock (each is a port call).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_SCAN_H
#define OWLINK_SCAN_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start the port's scan: true when it started. */
bool owlink_scan_start(const owlink_t *m);

/** The scan @p elapsed_ms after its start: the port's DONE or FAILED, else RUNNING, which
 *  becomes FAILED at @p timeout_ms. The port is always asked first. */
owlink_scan_poll_t owlink_scan_poll(const owlink_t *m, uint64_t elapsed_ms, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_SCAN_H */
