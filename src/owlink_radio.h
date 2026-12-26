/**
 * @file owlink_radio.h
 * @brief Internal to owlink.c: the link side: reading the port's link and naming its failure,
 *        the failures a radio restart can help with, the backoff delay and the escalation.
 *
 * Only the polling task calls these, outside the lock: owlink_radio_read() is a port call,
 * the rest read the poller's own fields. The rules, row by row: README.md and SCENARIOS.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RADIO_H
#define OWLINK_RADIO_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The port's link reading, from DOWN with no reason (what a port leaves unwritten). */
void owlink_radio_read(const owlink_t *m, owlink_link_status_t *link);

/** The reason a FAILED reading stands for (a usable one, by @p joining). */
owlink_reason_t owlink_radio_failed_reason(const owlink_link_status_t *link, bool joining);

/** The reason a join that timed out ends with, from the reading at the timeout. */
owlink_reason_t owlink_radio_timeout_reason(const owlink_link_status_t *link);

/** A LEAVING reading where no join is due: DOWN. */
void owlink_radio_leaving_is_down(owlink_link_status_t *link);

/** The join waits for a LEAVING link: at most leave_timeout_ms from @p since. */
bool owlink_radio_join_waits(const owlink_t *m, const owlink_link_status_t *link, uint64_t since);

/** Failures a radio restart can help with; the others never escalate. */
bool owlink_radio_restartable(owlink_reason_t reason);

/** The next backoff delay: min(max, base << n), drawn from it +/- jitter. */
uint32_t owlink_radio_backoff_delay(const owlink_t *m);

/** The backoff ends in a radio restart: restart_after_failures restartable failures in a row. */
bool owlink_radio_restart_due(const owlink_t *m);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RADIO_H */
