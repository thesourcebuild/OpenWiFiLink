/**
 * @file owlink_roam.h
 * @brief Internal to owlink.c: roaming in CONNECTED (roam_rssi_dbm or roam_scan_ms not 0): the
 *        weak-signal and periodic triggers, the roam scan and the choice of a stronger AP.
 *
 * Only the polling task calls these, outside the lock (a scan and info() are port calls): the
 * fields they use are its own, and counters.roam_scans' delta is stored at its next good take.
 * The move itself and a failed roam's fallback are owlink.c's. docs/api.md#roaming
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_ROAM_H
#define OWLINK_ROAM_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Roaming is on: roam_rssi_dbm or roam_scan_ms not 0. */
bool owlink_roam_on(const owlink_t *m);

/** CONNECTED entered at clock @p now: each trigger's first due, no scan asked for. */
void owlink_roam_enter(owlink_t *m, uint64_t now);

/** CONNECTED left: a roam scan forgotten (the port abandons it on leave() or join()). */
void owlink_roam_leave(owlink_t *m);

/** Roaming's check at clock @p now, on a poll that reads UP and makes no other transition:
 *  true when a move is chosen (owlink_select_roam() has set the join's target). */
bool owlink_roam_step(owlink_t *m, uint64_t now);

/** A roam scan runs: no health or internet probe starts meanwhile. */
bool owlink_roam_scanning(const owlink_t *m);

/** The clock of roaming's next deadline, for owlink_poll()'s wait; false when none. */
bool owlink_roam_due(const owlink_t *m, uint64_t *due);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_ROAM_H */
