/**
 * @file owlink_history.c
 * @brief The event history (owlink_history.h): the latest events in the application's own
 *        array, numbered by counters.events, and the public calls that set and read it.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include "owlink_history.h"
#include "owlink_internal.h"

/* Number event @p ev (counters.events) and, with a history, keep a copy of it at clock @p now
 * in the next slot, the oldest overwritten when it is full. Under the lock. */
void owlink_history_record_locked(owlink_t *m, owlink_event_t *ev, uint64_t now)
{
  m->counters.events++;
  ev->number = m->counters.events;
  if (m->history_capacity != 0U)
  {
    owlink_history_entry_t *entry = &m->history[m->history_next];

    (void)memset(entry, 0, sizeof(*entry));
    entry->number = ev->number;
    entry->at_ms = now;
    entry->id = ev->id;
    entry->reason = ev->reason;
    entry->raw = ev->raw;
    entry->retry_ms = ev->retry_ms;
    entry->connection = ev->connection;
    owlink_copy_ssid(entry->ssid, ev->ssid);
    entry->has_bssid = ev->has_bssid;
    (void)memcpy(entry->bssid, ev->bssid, sizeof(entry->bssid));
    m->history_next =
        (uint16_t)(((uint32_t)m->history_next + 1U) % (uint32_t)m->history_capacity);
    if (m->history_count < m->history_capacity)
    {
      m->history_count++;
    }
  }
}

owlink_result_t owlink_set_history(owlink_t *m, owlink_history_entry_t *entries, size_t count)
{
  owlink_result_t result = owlink_check_manager(m);

  if (result != OWLINK_OK)
  {
    /* NULL or not initialised. */
  }
  else if ((count != 0U) && (entries == NULL))
  {
    result = OWLINK_ERR_NULL;
  }
  else if (count > OWLINK_HISTORY_MAX)
  {
    result = OWLINK_ERR_CONFIG;
  }
  else
  {
    result = owlink_take(m);
  }
  if (result == OWLINK_OK)
  {
    /* Emptied, from slot 0: a smaller buffer is never overrun. The numbering goes on. */
    m->history = (count != 0U) ? entries : NULL;
    m->history_capacity = (uint16_t)count;
    m->history_count = 0U;
    m->history_next = 0U;
    result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: set, the old buffer free */
  }

  return result;
}

owlink_result_t owlink_get_history(const owlink_t *m, uint32_t after, owlink_history_entry_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
    result = owlink_check_manager(m);
    if (result == OWLINK_OK)
    {
      result = owlink_take(m);
    }
    if (result == OWLINK_OK)
    {
      /* The oldest kept entry numbered after @p after, by modular differences: none newer,
       * after + 1, or (fallen behind, or from before an owlink_init()) the oldest kept. The
       * entry and the clock are copied here; the age is worked out after the give. */
      uint32_t newest = m->counters.events;
      uint32_t count = m->history_count;
      uint32_t d = newest - after;
      bool found = (count != 0U) && (d != 0U);
      uint32_t tick_ms = m->tick_ms;
      uint64_t clock_ms = m->clock_ms;

      if (found)
      {
        uint32_t number = (d > count) ? ((newest - count) + 1U) : (after + 1U);
        uint32_t back = newest - number; /* below count */
        uint32_t capacity = m->history_capacity;

        *out = m->history[(((uint32_t)m->history_next + capacity) - 1U - back) % capacity];
      }
      else
      {
        result = OWLINK_ERR_NO_ENTRY;
      }
      result = owlink_give(m, result); /* OWLINK_ERR_UNLOCK: filled when found */

      if (found)
      {
        uint64_t now = clock_ms + (uint64_t)owlink_since(owlink_now(m), tick_ms);

        out->age_ms = (now > out->at_ms) ? (now - out->at_ms) : 0U;
      }
    }
  }

  return result;
}
