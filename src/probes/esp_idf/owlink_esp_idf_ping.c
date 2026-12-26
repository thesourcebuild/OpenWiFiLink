/**
 * @file owlink_esp_idf_ping.c
 * @brief One ICMP echo per esp_ping session (see owlink_esp_idf_ping.h): results only from
 *        the stored session.
 *
 * Each session deletes itself in its end callback; a stopped one still ends, so at most
 * OWLINK_ESP_IDF_PING_LIVE_MAX are alive at once (docs/ports.md#probes).
 *
 * SPDX-License-Identifier: MIT
 */

#include "owlink_esp_idf_ping.h"

#if defined(ESP_PLATFORM)

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "ping/ping_sock.h"

#define OWLINK_ESP_IDF_PING_LIVE_MAX 2U

/* Under s_mux: the stored session, its result, the sessions alive and the notify hook. The
 * callbacks run in each session's own task, the calls in the manager's. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_ping_handle_t s_ping = NULL;
static owlink_probe_read_t s_ping_result = OWLINK_PROBE_RUNNING;
static uint8_t s_ping_live = 0U;
static owlink_esp_idf_ping_hook_t s_notify = NULL;
static void *s_notify_arg = NULL;

/* esp_ping's callbacks, in the session's own task, before its end: the stored session's
 * result only. */
static void ping_on_success(esp_ping_handle_t hdl, void *args)
{
  (void)args;
  portENTER_CRITICAL(&s_mux);
  if ((s_ping != NULL) && (hdl == s_ping))
  {
    s_ping_result = OWLINK_PROBE_OK;
  }
  portEXIT_CRITICAL(&s_mux);
}

static void ping_on_timeout(esp_ping_handle_t hdl, void *args)
{
  (void)args;
  portENTER_CRITICAL(&s_mux);
  if ((s_ping != NULL) && (hdl == s_ping))
  {
    s_ping_result = OWLINK_PROBE_FAILED;
  }
  portEXIT_CRITICAL(&s_mux);
}

/* The session's end: deleted here, under s_mux (esp_ping_stop() writes the same flags); its
 * task frees it later. The stored one's end calls the notify hook, after the lock. */
static void ping_on_end(esp_ping_handle_t hdl, void *args)
{
  owlink_esp_idf_ping_hook_t notify = NULL;
  void *notify_arg = NULL;
  bool current;

  (void)args;
  portENTER_CRITICAL(&s_mux);
  current = (s_ping != NULL) && (hdl == s_ping);
  if (current)
  {
    s_ping = NULL;
    if (s_ping_result == OWLINK_PROBE_RUNNING)
    {
      s_ping_result = OWLINK_PROBE_FAILED;
    }
    notify = s_notify;
    notify_arg = s_notify_arg;
  }
  if (s_ping_live > 0U)
  {
    s_ping_live--;
  }
  (void)esp_ping_delete_session(hdl);
  portEXIT_CRITICAL(&s_mux);
  if (notify != NULL)
  {
    notify(notify_arg);
  }
}

/* Under s_mux: the stored session (if any) is stopped and forgotten; its end still comes. */
static void ping_abandon_locked(void)
{
  if (s_ping != NULL)
  {
    (void)esp_ping_stop(s_ping);
    s_ping = NULL;
  }
  s_ping_result = OWLINK_PROBE_RUNNING;
}

void owlink_esp_idf_ping_setup(owlink_esp_idf_ping_hook_t notify, void *arg)
{
  portENTER_CRITICAL(&s_mux);
  s_notify = notify;
  s_notify_arg = (notify != NULL) ? arg : NULL;
  portEXIT_CRITICAL(&s_mux);
}

bool owlink_esp_idf_ping_start(const uint8_t target[4], uint32_t timeout_ms)
{
  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  esp_ping_callbacks_t cbs;
  esp_ping_handle_t hdl = NULL;
  bool room;
  bool sent = false;

  portENTER_CRITICAL(&s_mux);
  room = (s_ping_live < OWLINK_ESP_IDF_PING_LIVE_MAX);
  portEXIT_CRITICAL(&s_mux);
  if (room && ((target[0] != 0U) || (target[1] != 0U) || (target[2] != 0U) || (target[3] != 0U)))
  {
    config.count = 1U;
    config.interval_ms = 0U;
    config.timeout_ms = timeout_ms;
    IP_ADDR4(&config.target_addr, target[0], target[1], target[2], target[3]);
    (void)memset(&cbs, 0, sizeof(cbs));
    cbs.on_ping_success = ping_on_success;
    cbs.on_ping_timeout = ping_on_timeout;
    cbs.on_ping_end = ping_on_end;
    /* Made outside s_mux (it allocates and creates a task); stored before the start, since
     * the session's task may end it before esp_ping_start() returns. */
    if (esp_ping_new_session(&config, &cbs, &hdl) == ESP_OK)
    {
      portENTER_CRITICAL(&s_mux);
      ping_abandon_locked();
      s_ping = hdl;
      s_ping_live++;
      portEXIT_CRITICAL(&s_mux);
      sent = (esp_ping_start(hdl) == ESP_OK);
      if (!sent)
      {
        /* Never started, so no end callback: forgotten and deleted here. */
        portENTER_CRITICAL(&s_mux);
        if (s_ping == hdl)
        {
          s_ping = NULL;
        }
        s_ping_live--;
        (void)esp_ping_delete_session(hdl);
        portEXIT_CRITICAL(&s_mux);
      }
    }
  }

  return sent;
}

owlink_probe_read_t owlink_esp_idf_ping_read(void)
{
  owlink_probe_read_t result;

  portENTER_CRITICAL(&s_mux);
  result = s_ping_result;
  portEXIT_CRITICAL(&s_mux);

  return result;
}

void owlink_esp_idf_ping_abandon(void)
{
  portENTER_CRITICAL(&s_mux);
  ping_abandon_locked();
  portEXIT_CRITICAL(&s_mux);
}

#else

/* ISO C forbids an empty translation unit. */
typedef int owlink_esp_idf_ping_unused_t;

#endif /* ESP_PLATFORM */
