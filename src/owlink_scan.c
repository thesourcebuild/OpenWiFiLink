/**
 * @file owlink_scan.c
 * @brief The port's scan (owlink_scan.h), and owlink_get_scan_entry().
 *
 * The port is asked before the timeout is applied, so a scan that ended keeps its results
 * however late the poll that reads it (the Arduino ESP32 port copies them in that call).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "owlink_internal.h"
#include "owlink_scan.h"

bool owlink_scan_start(const owlink_t *m)
{
  return m->port.scan_start(m->port.ctx);
}

owlink_scan_poll_t owlink_scan_poll(const owlink_t *m, uint64_t elapsed_ms, uint32_t timeout_ms)
{
  owlink_scan_poll_t scan = m->port.scan_poll(m->port.ctx);

  if (scan == OWLINK_SCAN_DONE)
  {
    /* Its results count, even past the timeout. */
  }
  else if ((scan == OWLINK_SCAN_FAILED) || (elapsed_ms >= timeout_ms))
  {
    scan = OWLINK_SCAN_FAILED;
  }
  else
  {
    scan = OWLINK_SCAN_RUNNING;
  }

  return scan;
}

owlink_result_t owlink_get_scan_entry(const owlink_t *m, uint16_t index, owlink_scan_entry_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
    result = owlink_check_manager(m);
    if (result != OWLINK_OK)
    {
      /* NULL or not initialised. */
    }
    else if (m->port.scan_entry == NULL)
    {
      result = OWLINK_ERR_UNSUPPORTED;
    }
    else if (!m->port.scan_entry(m->port.ctx, index, out))
    {
      (void)memset(out, 0, sizeof(*out));
      result = OWLINK_ERR_NO_ENTRY;
    }
    else
    {
      out->ssid[OWLINK_SSID_MAX_LEN] = '\0'; /* terminated, whatever the port wrote */
    }
  }

  return result;
}
