/**
 * @file owlink_select.h
 * @brief Internal to owlink.c: the choice of the next network with a policy (OWLINK_SELECT_*)
 *        or prefer_last, in rounds that try each network once.
 *
 * Only the polling task calls these, outside the lock: the fields they use are its own. The
 * rules, row by row: README.md (Which network gets tried next?) and SCENARIOS.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_SELECT_H
#define OWLINK_SELECT_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** owlink_t.round_scan: no scan yet in this round. */
#define OWLINK_ROUND_SCAN_NONE 0U
/** owlink_t.round_scan: this round's scan reported DONE, so its results count. */
#define OWLINK_ROUND_SCAN_DONE 1U
/** owlink_t.round_scan: this round's scan failed, timed out or couldn't start: list order. */
#define OWLINK_ROUND_SCAN_UNUSED 2U

/** True when joins go in rounds: a policy other than ORDER, or prefer_last. */
bool owlink_select_rounds(const owlink_t *m);

/** A new round: nothing tried, no scan yet, no plain retry pending. */
void owlink_select_new_round(owlink_t *m);

/** Mark network @p index tried in this round. */
void owlink_select_mark(owlink_t *m, uint8_t index);

/** Before a choice: a new round when every network has been tried (and no plain retry). */
void owlink_select_prepare(owlink_t *m);

/** True when the next choice needs a scan first (owlink_select_prepare() called before). */
bool owlink_select_wants_scan(const owlink_t *m);

/** The network to join next (owlink_select_prepare() called before), and its target in
 *  join_has_bssid / join_bssid / join_channel (a pin, or with scan_bssid the scan's). */
uint8_t owlink_select_next(owlink_t *m);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_SELECT_H */
