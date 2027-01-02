/**
 * @file owlink_result.h
 * @brief What every OpenWiFiLink function that can fail returns: OWLINK_OK, or the one
 *        OWLINK_ERR_* code that names the cause.
 *
 * OWLINK_OK is 0: compare a result with OWLINK_OK, never use it as a bool. The numbers are
 * fixed; a new code is added at the end. Which function returns which code, and in what
 * order it checks: docs/api.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_RESULT_H
#define OWLINK_RESULT_H

#ifdef __cplusplus
extern "C" {
#endif

/** A function's result: OWLINK_OK (0), or the cause of the failure. */
typedef enum
{
  OWLINK_OK = 0,            /**< done */
  OWLINK_ERR_NULL,          /**< a required pointer is NULL */
  OWLINK_ERR_NOT_INIT,      /**< the manager, or the port's setup step before this one, not done */
  OWLINK_ERR_SSID,          /**< an SSID NULL, empty or over OWLINK_SSID_MAX_LEN bytes */
  OWLINK_ERR_PASSWORD,      /**< a password over OWLINK_PASSWORD_MAX_LEN bytes */
  OWLINK_ERR_NETWORKS,      /**< a count of 0 or over the limit; an edit forgetting the last */
  OWLINK_ERR_CONFIG,        /**< an invalid configuration value */
  OWLINK_ERR_PORT,          /**< the port lacks a required function */
  OWLINK_ERR_LOCK,          /**< a failed take, or owlink_set_lock()'s trial: nothing changed */
  OWLINK_ERR_UNLOCK,        /**< the lock wasn't given back; the call itself ran */
  OWLINK_ERR_NOT_CONNECTED, /**< a traffic report outside CONNECTED */
  OWLINK_ERR_STALE,         /**< a traffic report for an old connection; an edit of an old record */
  OWLINK_ERR_UNSUPPORTED,   /**< not in this build or port (an open network, a pin it can't join) */
  OWLINK_ERR_PLATFORM,      /**< the SDK refused a step of the port's setup */
  OWLINK_ERR_NO_ENTRY,      /**< no entry at that index (owlink_get_scan_entry()), nothing stored */
  OWLINK_ERR_BSSID,         /**< a pinned BSSID that is a group (broadcast, multicast) address */
  OWLINK_ERR_STORAGE        /**< the storage refused a read, write or erase, or read back wrong */
} owlink_result_t;

/** The code's name without OWLINK_ ("OK", "ERR_LOCK", ...); "?" for a value out of range.
 *  Any context. */
const char *owlink_result_name(owlink_result_t result);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_RESULT_H */
