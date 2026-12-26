/**
 * @file owlink_internal.h
 * @brief Internal to the core: the helpers owlink.c shares with its modules, the link side
 *        (owlink_radio.c), the scan (owlink_scan.c), the event history (owlink_history.c),
 *        the choice of network (owlink_select.c), roaming (owlink_roam.c) and the internet
 *        probe (owlink_inet.c).
 *
 * owlink.c's rules hold in every module: only the polling task changes the state, and the
 * lock is never held across a port call or the event callback.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_INTERNAL_H
#define OWLINK_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A manager (else OWLINK_ERR_NULL) that owlink_init() prepared (else OWLINK_ERR_NOT_INIT). */
owlink_result_t owlink_check_manager(const owlink_t *m);

/** A public call's take: OWLINK_OK when held (or when there is none), else OWLINK_ERR_LOCK. */
owlink_result_t owlink_take(const owlink_t *m);

/** A public call's give after its work ended with @p result: OWLINK_ERR_UNLOCK on failure. */
owlink_result_t owlink_give(const owlink_t *m, owlink_result_t result);

/** The poller's take: a failure is counted; a success stores the deltas counted since. */
bool owlink_poller_lock(owlink_t *m);

/** The poller's give: a failure is counted (the change made under the lock stands). */
void owlink_poller_unlock(owlink_t *m);

/** The port's now_ms(). */
uint32_t owlink_now(const owlink_t *m);

/** Milliseconds from the now_ms() reading @p then to @p now, across the 2^32 wrap. */
uint32_t owlink_since(uint32_t now, uint32_t then);

/** The manager's clock at the now_ms() reading @p tick, not stored (the poller's own). */
uint64_t owlink_clock_now(const owlink_t *m, uint32_t tick);

/** Milliseconds in the current state at clock @p now. */
uint64_t owlink_in_state(const owlink_t *m, uint64_t now);

/** Copy @p ssid (at most OWLINK_SSID_MAX_LEN bytes, as validated) into @p out, terminated. */
void owlink_copy_ssid(char *out, const char *ssid);

/** Network @p index of the list (owlink_init()'s single network when there is no list). */
const owlink_network_t *owlink_network(const owlink_t *m, uint8_t index);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_INTERNAL_H */
