/**
 * @file owlink_select.h
 * @brief Internal to owlink.c: the choice of the next network with a policy (OWLINK_SELECT_*),
 *        prefer_last or cooldowns, in rounds that try each network once; roaming's candidate.
 *
 * Only the polling task calls these. The choice runs outside the lock (its fields are the
 * poller's own); the cooldown slots are written only under the lock, read by the poller
 * without it and by other tasks under it. The rules: README.md and SCENARIOS.md.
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

/** True when joins go in rounds: a policy other than ORDER, prefer_last, or cooldowns. */
bool owlink_select_rounds(const owlink_t *m);

/** A new round: nothing tried, no scan yet, no plain retry pending. */
void owlink_select_new_round(owlink_t *m);

/** Mark network @p index tried in this round. */
void owlink_select_mark(owlink_t *m, uint8_t index);

/** Before a choice at clock @p now: a new round when no network is left to try. */
void owlink_select_prepare(owlink_t *m, uint64_t now);

/** True when the next choice needs a scan first (owlink_select_prepare() called before). */
bool owlink_select_wants_scan(const owlink_t *m, uint64_t now);

/** The network to join next (owlink_select_prepare() called before), and its target in
 *  join_has_bssid / join_bssid / join_channel (a pin, or with scan_bssid the scan's). */
uint8_t owlink_select_next(owlink_t *m, uint64_t now);

/** After a roam scan: the strongest candidate reading at least roam_margin_db above @p rssi_dbm
 *  (the current access point, @p bssid, never one) set as the join's target; false: none. */
bool owlink_select_roam(owlink_t *m, int16_t rssi_dbm, const uint8_t bssid[6], uint64_t now);

/** Free every cooldown slot. */
void owlink_select_slots_init(owlink_t *m);

/** Under the lock: a FAILED from @p from for @p reason, counted against network_index when it
 *  counts (cooldowns on); true when it started a cooldown. */
bool owlink_select_count_failure(owlink_t *m, owlink_state_t from, owlink_reason_t reason,
                                 bool restartable, uint64_t now);

/** Under the lock: network @p index connected (@p connected; not after NO_TRAFFIC) or proved
 *  traffic: its count and cooldown cleared. */
void owlink_select_reset(owlink_t *m, uint8_t index, bool connected);

/** Under the lock, at RADIO_RESTARTED: the slots whose latest counted failure was restartable
 *  cleared. */
void owlink_select_restart_clear(owlink_t *m);

/** Under the lock: every slot cleared (STOPPED, a change of networks). */
void owlink_select_clear(owlink_t *m);

/** The slot of network @p index in @p slots, or OWLINK_COOLDOWN_SLOTS when it has none. */
uint8_t owlink_select_slot_of(const owlink_cooldown_slot_t *slots, uint8_t index);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_SELECT_H */
