/**
 * @file owlink_esp_idf_http.c
 * @brief An HTTP GET over non-blocking sockets, a name resolved first (see owlink_esp_idf_http.h).
 *
 * Both sockets are opened at the start, so a shortage is a skip, never a mid-probe failure. The
 * stages: resolving (UDP), connecting (connect() gave EINPROGRESS; done when select() reports
 * the socket writable, then SO_ERROR tells), sending (from an offset: a partial send goes on,
 * EAGAIN means not yet), receiving (until the status line decides). The sockets are closed at
 * the result, the deadline, on abandon and on the next start.
 *
 * SPDX-License-Identifier: MIT
 */

#if !defined(ESP_PLATFORM) && defined(OWLINK_SOCKET_HOST_TEST)
#define _POSIX_C_SOURCE 200809L /* the host test: the BSD calls in C99 */
#endif

#include "owlink_esp_idf_http.h"

#if defined(ESP_PLATFORM) || defined(OWLINK_SOCKET_HOST_TEST)

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include "owlink_map.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define HTTP_IDLE       0U
#define HTTP_RESOLVING  1U
#define HTTP_CONNECTING 2U
#define HTTP_SENDING    3U
#define HTTP_RECEIVING  4U
#define HTTP_DONE       5U
/* The DNS datagrams one read takes at most. */
#define HTTP_DRAIN_MAX 4U

/* The polling task's own. */
static int s_udp = -1;
static int s_tcp = -1;
static uint8_t s_state = HTTP_IDLE;
static uint16_t s_dns_id = 0U;
static const char *s_host = NULL;
static uint16_t s_port = 0U;
static uint32_t s_start_ms = 0U;
static uint32_t s_timeout_ms = 0U;
static owlink_probe_read_t s_result = OWLINK_PROBE_RUNNING;
static int32_t s_code = 0;
static char s_request[OWLINK_HTTP_REQUEST_MAX];
static size_t s_request_len = 0U;
static size_t s_sent = 0U;
static uint8_t s_head[OWLINK_HTTP_STATUS_MAX];
static size_t s_head_len = 0U;
static uint8_t s_reply[OWLINK_DNS_REPLY_MAX];

static void http_close(int *sock)
{
  if (*sock >= 0)
  {
    (void)close(*sock);
    *sock = -1;
  }
}

static void http_end(owlink_probe_read_t result, int32_t code)
{
  s_state = HTTP_DONE;
  s_result = result;
  s_code = code;
  http_close(&s_udp);
  http_close(&s_tcp);
}

static bool http_nonblocking(int sock)
{
  int flags = fcntl(sock, F_GETFL, 0);

  return (flags >= 0) && (fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0);
}

/* The socket is ready (select() with a zero timeout): readable, or (@p write) writable. */
static bool http_ready(int sock, bool write)
{
  fd_set set;
  struct timeval zero;

  FD_ZERO(&set);
  FD_SET(sock, &set);
  zero.tv_sec = 0;
  zero.tv_usec = 0;

  return select(sock + 1, write ? NULL : &set, write ? &set : NULL, NULL, &zero) > 0;
}

static void http_addr(struct sockaddr_in *to, const uint8_t ip[4], uint16_t port)
{
  (void)memset(to, 0, sizeof(*to));
  to->sin_family = AF_INET;
  to->sin_port = htons(port);
  (void)memcpy(&to->sin_addr.s_addr, ip, 4U);
}

/* The TCP connect to @p ip: done at once, in progress, or failed (-1). */
static void http_connect(const uint8_t ip[4])
{
  struct sockaddr_in to;

  http_addr(&to, ip, s_port);
  if (connect(s_tcp, (const struct sockaddr *)&to, sizeof(to)) == 0)
  {
    s_state = HTTP_SENDING;
  }
  else if (errno == EINPROGRESS)
  {
    s_state = HTTP_CONNECTING;
  }
  else
  {
    http_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER); /* no route, refused at once */
  }
}

void owlink_esp_idf_http_abandon(void)
{
  s_state = HTTP_IDLE;
  http_close(&s_udp);
  http_close(&s_tcp);
}

bool owlink_esp_idf_http_start(const uint8_t server[4], uint16_t dns_port, const char *host,
                               const char *path, uint16_t port, uint32_t timeout_ms,
                               uint32_t now_ms)
{
  uint8_t query[OWLINK_DNS_QUERY_MAX];
  uint8_t ip[4];
  bool v4 = owlink_inet_ipv4_parse(host, ip);
  uint16_t id = (uint16_t)((uint32_t)s_dns_id + 0x9E37U + (now_ms & 0xFFFFU)); /* a new id */
  size_t qlen = v4 ? 1U : owlink_dns_query_build(query, sizeof(query), id, host);
  size_t rlen = owlink_http_request_build(s_request, sizeof(s_request), host, port, path);
  bool ok = (qlen != 0U) && (rlen != 0U);

  owlink_esp_idf_http_abandon();
  if (ok)
  {
    s_tcp = socket(AF_INET, SOCK_STREAM, 0);
    ok = (s_tcp >= 0);
  }
  if (ok && !v4)
  {
    s_udp = socket(AF_INET, SOCK_DGRAM, 0);
    ok = (s_udp >= 0);
  }
  if (!ok)
  {
    owlink_esp_idf_http_abandon(); /* no socket: skipped */
  }
  else
  {
    s_dns_id = id;
    s_host = host;
    s_port = port;
    s_start_ms = now_ms;
    s_timeout_ms = timeout_ms;
    s_result = OWLINK_PROBE_RUNNING;
    s_code = 0;
    s_request_len = rlen;
    s_sent = 0U;
    s_head_len = 0U;
    if (!http_nonblocking(s_tcp) || (!v4 && !http_nonblocking(s_udp)))
    {
      http_end(OWLINK_PROBE_FAILED, v4 ? OWLINK_INET_NO_ANSWER : OWLINK_INET_NO_ADDRESS);
    }
    else if (v4)
    {
      http_connect(ip);
    }
    else
    {
      struct sockaddr_in to;

      http_addr(&to, server, dns_port);
      s_state = HTTP_RESOLVING;
      if ((connect(s_udp, (const struct sockaddr *)&to, sizeof(to)) != 0) ||
          (send(s_udp, query, qlen, MSG_NOSIGNAL) != (ssize_t)qlen))
      {
        http_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ADDRESS);
      }
    }
  }

  return ok;
}

/* RESOLVING: what has arrived; the address starts the connect, any other answer is -2. */
static void http_step_resolving(void)
{
  uint8_t n = 0U;

  while ((s_state == HTTP_RESOLVING) && (n < HTTP_DRAIN_MAX))
  {
    ssize_t got = recv(s_udp, s_reply, sizeof(s_reply), 0);

    n++;
    if (got < 0)
    {
      if ((errno != EAGAIN) && (errno != EWOULDBLOCK))
      {
        http_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ADDRESS); /* refused */
      }
      n = HTTP_DRAIN_MAX;
    }
    else
    {
      owlink_dns_answer_t ans;
      owlink_dns_parse_t outcome =
          owlink_dns_answer_parse(s_reply, (size_t)got, s_dns_id, s_host, &ans);

      if ((outcome == OWLINK_DNS_ANSWER) && (ans.rcode == 0U) && ans.has_addr)
      {
        http_close(&s_udp);
        http_connect(ans.addr);
      }
      else if (outcome != OWLINK_DNS_FOREIGN)
      {
        http_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ADDRESS);
      }
      else
      {
        /* Not ours: the next. */
      }
    }
  }
}

/* CONNECTING: done once writable; SO_ERROR tells whether it connected. */
static void http_step_connecting(void)
{
  if (http_ready(s_tcp, true))
  {
    int err = 0;
    socklen_t len = sizeof(err);

    if ((getsockopt(s_tcp, SOL_SOCKET, SO_ERROR, &err, &len) == 0) && (err == 0))
    {
      s_state = HTTP_SENDING;
    }
    else
    {
      http_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER); /* refused, unreachable */
    }
  }
}

/* SENDING: the rest of the request when writable; EAGAIN is not yet, other errors -1. */
static void http_step_sending(void)
{
  if (http_ready(s_tcp, true))
  {
    ssize_t n = send(s_tcp, &s_request[s_sent], s_request_len - s_sent, MSG_NOSIGNAL);

    if (n > 0)
    {
      s_sent += (size_t)n;
      if (s_sent >= s_request_len)
      {
        s_state = HTTP_RECEIVING;
      }
    }
    else if ((n < 0) && ((errno == EAGAIN) || (errno == EWOULDBLOCK)))
    {
      /* Not yet: the next read. */
    }
    else
    {
      http_end(OWLINK_PROBE_FAILED, OWLINK_INET_NO_ANSWER);
    }
  }
}

/* RECEIVING: the response's first bytes until the status line decides; the peer's close
 * before that: -1 with no byte, else -3. */
static void http_step_receiving(void)
{
  if (http_ready(s_tcp, false))
  {
    ssize_t n = recv(s_tcp, &s_head[s_head_len], sizeof(s_head) - s_head_len, 0);
    int32_t status = 0;

    if (n > 0)
    {
      s_head_len += (size_t)n;
      if (owlink_http_status_parse(s_head, s_head_len, &status))
      {
        http_end((status > 0) ? OWLINK_PROBE_OK : OWLINK_PROBE_FAILED, status);
      }
    }
    else if (n == 0)
    {
      http_end(OWLINK_PROBE_FAILED,
               (s_head_len == 0U) ? OWLINK_INET_NO_ANSWER : OWLINK_INET_BAD_RESPONSE);
    }
    else if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
    {
      /* Not yet. */
    }
    else
    {
      http_end(OWLINK_PROBE_FAILED,
               (s_head_len == 0U) ? OWLINK_INET_NO_ANSWER : OWLINK_INET_BAD_RESPONSE); /* reset */
    }
  }
}

/* Every stage that is ready, in order, then the deadline at @p now_ms. */
static void http_advance(uint32_t now_ms)
{
  if (s_state == HTTP_RESOLVING)
  {
    http_step_resolving();
  }
  if (s_state == HTTP_CONNECTING)
  {
    http_step_connecting();
  }
  if (s_state == HTTP_SENDING)
  {
    http_step_sending();
  }
  if (s_state == HTTP_RECEIVING)
  {
    http_step_receiving();
  }
  owlink_esp_idf_http_check(now_ms);
}

owlink_probe_read_t owlink_esp_idf_http_read(int32_t *code, uint32_t now_ms)
{
  owlink_probe_read_t result = OWLINK_PROBE_RUNNING;

  http_advance(now_ms);
  if (s_state == HTTP_DONE)
  {
    result = s_result;
    *code = s_code;
  }

  return result;
}

void owlink_esp_idf_http_check(uint32_t now_ms)
{
  if ((s_state != HTTP_IDLE) && (s_state != HTTP_DONE) &&
      ((uint32_t)(now_ms - s_start_ms) >= s_timeout_ms))
  {
    http_end(OWLINK_PROBE_FAILED,
             (s_state == HTTP_RESOLVING) ? OWLINK_INET_NO_ADDRESS : OWLINK_INET_NO_ANSWER);
  }
}

#else

/* ISO C forbids an empty translation unit. */
typedef int owlink_esp_idf_http_unused_t;

#endif /* ESP_PLATFORM || OWLINK_SOCKET_HOST_TEST */
