/**
 * @file owlink_esp_idf_dns.c
 * @brief One DNS query at a time over a non-blocking UDP socket (see owlink_esp_idf_dns.h).
 *
 * Each query gets a socket of its own, connected to the server, and a new id, so a late answer
 * never counts. A read drains what has arrived (a few datagrams at most), then applies the
 * deadline; the socket is closed at the result, the deadline, on abandon and on the next start.
 *
 * SPDX-License-Identifier: MIT
 */

#if !defined(ESP_PLATFORM) && defined(OWLINK_SOCKET_HOST_TEST)
#define _POSIX_C_SOURCE 200809L /* the host test: the BSD calls in C99 */
#endif

#include "owlink_esp_idf_dns.h"

#if defined(ESP_PLATFORM) || defined(OWLINK_SOCKET_HOST_TEST)

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include "owlink_map.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define DNS_IDLE    0U
#define DNS_RUNNING 1U
#define DNS_DONE    2U
/* The datagrams one read takes at most. */
#define DNS_DRAIN_MAX 4U

/* The polling task's own. */
static int s_sock = -1;
static uint8_t s_state = DNS_IDLE;
static uint16_t s_id = 0U;
static const char *s_name = NULL;
static uint32_t s_start_ms = 0U;
static uint32_t s_timeout_ms = 0U;
static owlink_probe_read_t s_result = OWLINK_PROBE_RUNNING;
static int32_t s_code = 0;
static uint8_t s_reply[OWLINK_DNS_REPLY_MAX];

static void dns_close(void)
{
  if (s_sock >= 0)
  {
    (void)close(s_sock);
    s_sock = -1;
  }
}

static void dns_end(owlink_probe_read_t result, int32_t code)
{
  s_state = DNS_DONE;
  s_result = result;
  s_code = code;
  dns_close();
}

void owlink_esp_idf_dns_abandon(void)
{
  s_state = DNS_IDLE;
  dns_close();
}

bool owlink_esp_idf_dns_start(const uint8_t server[4], uint16_t dns_port, const char *name,
                              uint32_t timeout_ms, uint32_t now_ms)
{
  uint8_t query[OWLINK_DNS_QUERY_MAX];
  uint16_t id = (uint16_t)((uint32_t)s_id + 0x9E37U + (now_ms & 0xFFFFU)); /* a new id */
  size_t len = owlink_dns_query_build(query, sizeof(query), id, name);
  int sock;
  bool started = false;

  owlink_esp_idf_dns_abandon();
  sock = (len != 0U) ? socket(AF_INET, SOCK_DGRAM, 0) : -1;
  if (sock >= 0)
  {
    struct sockaddr_in to;
    int flags = fcntl(sock, F_GETFL, 0);

    (void)memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(dns_port);
    (void)memcpy(&to.sin_addr.s_addr, server, 4U);
    s_sock = sock;
    s_state = DNS_RUNNING;
    s_id = id;
    s_name = name;
    s_start_ms = now_ms;
    s_timeout_ms = timeout_ms;
    s_result = OWLINK_PROBE_RUNNING;
    s_code = 0;
    if ((flags < 0) || (fcntl(sock, F_SETFL, flags | O_NONBLOCK) < 0) ||
        (connect(sock, (const struct sockaddr *)&to, sizeof(to)) != 0) ||
        (send(sock, query, len, MSG_NOSIGNAL) != (ssize_t)len))
    {
      dns_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
    }
    started = true;
  }

  return started;
}

/* What has arrived, then the deadline, at @p now_ms. */
static void dns_advance(uint32_t now_ms)
{
  uint8_t n = 0U;

  while ((s_state == DNS_RUNNING) && (n < DNS_DRAIN_MAX))
  {
    ssize_t got = recv(s_sock, s_reply, sizeof(s_reply), 0);

    n++;
    if (got < 0)
    {
      if ((errno != EAGAIN) && (errno != EWOULDBLOCK))
      {
        dns_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER); /* refused */
      }
      n = DNS_DRAIN_MAX; /* nothing more now */
    }
    else
    {
      owlink_dns_answer_t ans;
      owlink_dns_parse_t outcome =
          owlink_dns_answer_parse(s_reply, (size_t)got, s_id, s_name, &ans);

      if (outcome == OWLINK_DNS_MALFORMED)
      {
        dns_end(OWLINK_PROBE_FAILED, OWLINK_INET_BAD_RESPONSE);
      }
      else if (outcome == OWLINK_DNS_ANSWER)
      {
        if ((ans.rcode == 0U) && !ans.has_addr)
        {
          dns_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ADDRESS); /* NODATA */
        }
        else
        {
          dns_end(OWLINK_PROBE_OK, (int32_t)ans.rcode); /* the server answered */
        }
      }
      else
      {
        /* Not ours: the next. */
      }
    }
  }
  if ((s_state == DNS_RUNNING) && ((uint32_t)(now_ms - s_start_ms) >= s_timeout_ms))
  {
    dns_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
  }
}

owlink_probe_read_t owlink_esp_idf_dns_read(int32_t *code, uint32_t now_ms)
{
  owlink_probe_read_t result = OWLINK_PROBE_RUNNING;

  dns_advance(now_ms);
  if (s_state == DNS_DONE)
  {
    result = s_result;
    *code = s_code;
  }

  return result;
}

void owlink_esp_idf_dns_check(uint32_t now_ms)
{
  if ((s_state == DNS_RUNNING) && ((uint32_t)(now_ms - s_start_ms) >= s_timeout_ms))
  {
    dns_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
  }
}

#else

/* ISO C forbids an empty translation unit. */
typedef int owlink_esp_idf_dns_unused_t;

#endif /* ESP_PLATFORM || OWLINK_SOCKET_HOST_TEST */
