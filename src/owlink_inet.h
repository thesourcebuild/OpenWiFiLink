/**
 * @file owlink_inet.h
 * @brief Internal to owlink.c: the internet probe in CONNECTED (inet_period_ms not 0), a DNS
 *        query or an HTTP GET through the port, its failure count and the state it calls for.
 *
 * Only the polling task calls these, outside the lock (a probe is a port call): the fields
 * they use are its own, and the counters' deltas and the latest code are stored at its next
 * good take. The state is written in a notice's commit (owlink.c). docs/api.md#internet-probe
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_INET_H
#define OWLINK_INET_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** owlink_inet_read(): no result at this poll, or a failure below the limit (or reported). */
#define OWLINK_INET_READ_NONE 0U
/** owlink_inet_read(): the probe passed (traffic proven). */
#define OWLINK_INET_READ_PASS 1U
/** owlink_inet_read(): inet_failures in a row with inet_rejoin: a NO_TRAFFIC rejoin. */
#define OWLINK_INET_READ_LIMIT 2U

/** The longest wait while an internet probe is in flight: the port advances it at each read. */
#define OWLINK_INET_POLL_MS 20U

/** The internet probe is on: inet_period_ms not 0 (owlink_init() checked the port). */
bool owlink_inet_on(const owlink_t *m);

/** CONNECTED entered at clock @p now: the first probe due now, no result, the count at 0. */
void owlink_inet_enter(owlink_t *m, uint64_t now);

/** CONNECTED left: the probe forgotten (the port abandons it), no result, the count reset. */
void owlink_inet_leave(owlink_t *m);

/** The probe's result at clock @p now, read before its timeout applies. */
uint8_t owlink_inet_read(owlink_t *m, uint64_t now);

/** A probe when one is due (call on a poll that reads UP and makes no transition). */
void owlink_inet_start(owlink_t *m, uint64_t now);

/** A probe is in flight. */
bool owlink_inet_probing(const owlink_t *m);

/** The clock of the next probe deadline (its timeout, or the next start); false when off. */
bool owlink_inet_due(const owlink_t *m, uint64_t *due);

/** A notice is due (the results call for a state the status doesn't show): its id in @p id. */
bool owlink_inet_notice(const owlink_t *m, owlink_event_id_t *id);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_INET_H */
