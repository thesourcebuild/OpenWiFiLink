/**
 * @file owlink_status.h
 * @brief The manager's status as text lines, for a console, a log or a CLI command: the
 *        state, SSID, address, signal, the last failure with a hint, the counters and the
 *        time to the next retry; and the event history, one line per event.
 *
 * Kept apart from the core: it formats with snprintf(), which a firmware that doesn't call
 * it doesn't link. The password is never part of the text. Details: docs/api.md.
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

/** Pass the status of @p m to @p emit, one line per call, with @p ctx; @p emit runs unlocked.
 *  The result: OWLINK_ERR_NULL, or owlink_get_status()'s. docs/api.md#owlink_status_lines */
owlink_result_t owlink_status_lines(const owlink_t *m, owlink_line_fn emit,
                                    void *ctx);

/** Pass the event history of @p m to @p emit, a header then one line per event, oldest first;
 *  @p emit runs unlocked. docs/api.md#owlink_history_lines */
owlink_result_t owlink_history_lines(const owlink_t *m, owlink_line_fn emit, void *ctx);

/** What to check after a failure that needs the user, or NULL (AUTH_FAILED, AP_NOT_FOUND,
 *  CONNECT_FAILED, JOIN_TIMEOUT and NO_TRAFFIC have one). docs/api.md#owlink_reason_hint */
const char *owlink_reason_hint(owlink_reason_t reason);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_STATUS_H */
