/**
 * @file owlink_status.h
 * @brief The manager's status as text lines, for a console, a log or a CLI command: the
 *        state, SSID, address, signal, the last failure with a hint, the counters and the
 *        time to the next retry.
 *
 * Kept apart from the core: it formats with snprintf(), which a firmware that doesn't call
 * it doesn't link. The password is never part of the text.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_STATUS_H
#define OWLINK_STATUS_H

#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Receives one status line: no line ending, valid only during the call. */
typedef void (*owlink_line_fn)(void *ctx, const char *line);

/**
 * Pass the status of @p m to @p emit, one line per call, with @p ctx:
 *
 *     State       : BACKOFF for 3 s
 *     SSID        : MyNetwork
 *     IP          : none
 *     Last failure: AUTH_FAILED (code 202), 3 s ago
 *     Hint        : check the password (a weak signal can cause this too)
 *     Joins       : 2 attempts, 1 connected, 1 failures
 *     Disconnects : 1
 *     Restarts    : 0 radio restarts
 *     Next retry  : in 1.4 s
 *
 * RSSI and Channel follow IP where the port reports them; Hint comes only with a failure
 * that has one (owlink_reason_hint()); Next retry only in BACKOFF. The status is
 * read with owlink_get_status() and owlink_get_info(), so this can run in any
 * task the port's info() allows; @p emit runs without the manager's lock. Nothing happens
 * for a NULL @p m or @p emit.
 */
void owlink_status_lines(const owlink_t *m, owlink_line_fn emit,
                         void *ctx);

/**
 * What to check after a failure that needs the user, or NULL: AUTH_FAILED, AP_NOT_FOUND,
 * CONNECT_FAILED, JOIN_TIMEOUT and NO_TRAFFIC have one. A timeout gets one too: a platform
 * that can't classify failures (the UNO R4) reports them all as timeouts.
 */
const char *owlink_reason_hint(owlink_reason_t reason);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_STATUS_H */
