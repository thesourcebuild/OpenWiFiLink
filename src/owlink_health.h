/**
 * @file owlink_health.h
 * @brief Internal to owlink.c: the health probes in CONNECTED (health_period_ms not 0).
 *
 * Only the polling task calls these, outside the lock (a probe is a port call): the fields
 * they use are its own, and the counters' deltas are stored at its next good take. The rules,
 * row by row: README.md (Health checks) and SCENARIOS.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_HEALTH_H
#define OWLINK_HEALTH_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** owlink_health_read(): no result at this poll. */
#define OWLINK_HEALTH_NONE 0U
/** owlink_health_read(): the probe passed. */
#define OWLINK_HEALTH_OK 1U
/** owlink_health_read(): health_failures probes failed in a row: a NO_TRAFFIC rejoin. */
#define OWLINK_HEALTH_LIMIT 2U

/** CONNECTED entered at clock @p now: the first probe a period later, the count at 0. */
void owlink_health_enter(owlink_t *m, uint64_t now);

/** CONNECTED left: the probe is abandoned (no longer read) and the count reset. */
void owlink_health_leave(owlink_t *m);

/** The latest probe's result at clock @p now (the timeout counts only while it runs). */
uint8_t owlink_health_read(owlink_t *m, uint64_t now);

/** A probe when one is due (call on a poll that reads UP and makes no transition). */
void owlink_health_start(owlink_t *m, uint64_t now);

/** The clock of the next probe deadline (its timeout, or the next start); false when off. */
bool owlink_health_due(const owlink_t *m, uint64_t *due);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_HEALTH_H */
