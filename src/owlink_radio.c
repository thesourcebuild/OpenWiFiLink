/**
 * @file owlink_radio.c
 * @brief The link side of the state machine (owlink_radio.h): the port's link reading and
 *        the reason it stands for, the restartable failures, the backoff and the escalation.
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_radio.h"

/* The port's reading, from DOWN with no reason: a port that writes nothing reads DOWN. */
void owlink_radio_read(const owlink_t *m, owlink_link_status_t *link)
{
  link->link = OWLINK_LINK_DOWN;
  link->reason = OWLINK_REASON_NONE;
  link->raw = 0;
  m->port.link_status(m->port.ctx, link);
}

/* The reason a FAILED link reading stands for. A drop reported before a join finished is
 * an unclassified join failure (no link existed yet); a reading without a usable reason (also
 * ROAMING, the manager's own) is read the same way while joining, and as a lost link
 * otherwise. */
owlink_reason_t owlink_radio_failed_reason(const owlink_link_status_t *link,
                                           bool joining)
{
  owlink_reason_t reason = link->reason;

  /* Compared unsigned: a negative value from a port (MSVC's enums are signed) is out of
   * range too, so it never indexes counters.failures_by_reason. */
  if ((reason == OWLINK_REASON_NONE) || (reason == OWLINK_REASON_ROAMING) ||
      ((unsigned int)reason >= (unsigned int)OWLINK_REASON_COUNT))
  {
    reason = joining ? OWLINK_REASON_CONNECT_FAILED : OWLINK_REASON_LINK_LOST;
  }
  else if (joining && (reason == OWLINK_REASON_LINK_LOST))
  {
    reason = OWLINK_REASON_CONNECT_FAILED;
  }
  else
  {
    /* A reason as the port reported it. */
  }

  return reason;
}

/* The reason a join that timed out ends with: associated without an address is a DHCP
 * timeout; a failure this attempt met while the platform retries (a JOINING reading's
 * reason, not NONE or ROAMING) is the attempt's result; otherwise nothing associated in time. */
owlink_reason_t owlink_radio_timeout_reason(const owlink_link_status_t *link)
{
  owlink_reason_t reason = OWLINK_REASON_JOIN_TIMEOUT;

  if (link->link == OWLINK_LINK_NO_IP)
  {
    reason = OWLINK_REASON_DHCP_TIMEOUT;
  }
  else if ((link->reason != OWLINK_REASON_NONE) && (link->reason != OWLINK_REASON_ROAMING))
  {
    reason = owlink_radio_failed_reason(link, true);
  }
  else
  {
    /* Nothing associated in time. */
  }

  return reason;
}

/* A LEAVING reading where no join is due (JOINING, CONNECTED, RECOVERING): nothing is
 * associated, so it is DOWN. */
void owlink_radio_leaving_is_down(owlink_link_status_t *link)
{
  if (link->link == OWLINK_LINK_LEAVING)
  {
    link->link = OWLINK_LINK_DOWN;
  }
}

/* The port still leaves an association (LEAVING) and the join may wait for it: at most
 * leave_timeout_ms since @p since (ms in the state when the join became due). Never a delay:
 * the next due poll reads the link again. */
bool owlink_radio_join_waits(const owlink_t *m, const owlink_link_status_t *link, uint64_t since)
{
  return (link->link == OWLINK_LINK_LEAVING) && (since < (uint64_t)m->cfg.leave_timeout_ms);
}

/* Failures a radio restart can help with; the others never escalate. */
bool owlink_radio_restartable(owlink_reason_t reason)
{
  bool restartable;

  switch (reason)
  {
  case OWLINK_REASON_JOIN_TIMEOUT:
  case OWLINK_REASON_ASSOC_FAILED:
  case OWLINK_REASON_DHCP_TIMEOUT:
  case OWLINK_REASON_RECOVERY_TIMEOUT:
  case OWLINK_REASON_DRIVER_ERROR:
  case OWLINK_REASON_NO_TRAFFIC:
    restartable = true;
    break;
  default:
    restartable = false;
    break;
  }

  return restartable;
}

/* The next backoff delay: nominal = min(max, base << n), drawn from nominal +/- jitter. */
uint32_t owlink_radio_backoff_delay(const owlink_t *m)
{
  uint32_t nominal = m->cfg.backoff_base_ms;
  uint32_t half_max = m->cfg.backoff_max_ms / 2U;
  uint8_t i = 0U;
  uint32_t span;
  uint64_t delay;

  while ((i < m->backoff_n) && (nominal < m->cfg.backoff_max_ms))
  {
    nominal = (nominal > half_max) ? m->cfg.backoff_max_ms : (nominal * 2U);
    i++;
  }

  span = (uint32_t)(((uint64_t)nominal * (uint64_t)m->cfg.jitter_pct) / 100U);
  delay = ((uint64_t)nominal - (uint64_t)span) +
          ((uint64_t)m->port.rand32(m->port.ctx) % (((uint64_t)span * 2U) + 1U));
  if (delay > (uint64_t)UINT32_MAX)
  {
    delay = (uint64_t)UINT32_MAX;
  }

  return (uint32_t)delay;
}

/* The escalation: restart_after_failures (not 0) restartable failures in a row. */
bool owlink_radio_restart_due(const owlink_t *m)
{
  return (m->cfg.restart_after_failures != 0U) &&
         (m->restartable_failures >= m->cfg.restart_after_failures);
}
