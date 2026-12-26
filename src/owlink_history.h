/**
 * @file owlink_history.h
 * @brief Internal to owlink.c: the event history's recording. owlink_set_history() and
 *        owlink_get_history(), the public calls, are defined in owlink_history.c.
 *
 * Every event is numbered and kept by owlink_transition(), under the lock, before any
 * callback; the readers take the lock (docs/api.md#owlink_get_history).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_HISTORY_H
#define OWLINK_HISTORY_H

#include <stdint.h>
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Number event @p ev and, with a history, keep it at clock @p now. Under the lock. */
void owlink_history_record_locked(owlink_t *m, owlink_event_t *ev, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_HISTORY_H */
