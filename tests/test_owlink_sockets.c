/**
 * @file test_owlink_sockets.c
 * @brief Host test of the ESP32 ports' socket probe modules (SCENARIOS.md: N01, N02), built on
 *        a POSIX host with OWLINK_SOCKET_HOST_TEST. C only, Linux.
 *
 * The test plays the DNS server (UDP) and the HTTP server (TCP) on 127.0.0.1 itself, between
 * the modules' reads, on a fake clock passed in. The HTTP module is built with send renamed to
 * owlink_test_send, so a partial send, an EAGAIN and a failed send can be forced. Every case
 * also checks that the module closed its sockets: the open descriptors are counted.
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "owlink.h"
#include "owlink_map.h"
#include "probes/esp_idf/owlink_esp_idf_dns.h"
#include "probes/esp_idf/owlink_esp_idf_http.h"

static int s_checks = 0;
static int s_failures = 0;

#define CHECK(cond)                                                                        \
  do                                                                                       \
  {                                                                                        \
    s_checks++;                                                                            \
    if (!(cond))                                                                           \
    {                                                                                      \
      s_failures++;                                                                        \
      printf("  FAIL line %d: %s\n", (int)__LINE__, #cond);                                \
    }                                                                                      \
  } while (0)

static const uint8_t s_loop[4] = {127U, 0U, 0U, 1U};

/* ---- The send wrapper of the HTTP module (-Dsend=owlink_test_send on its file) ---------- */

ssize_t owlink_test_send(int sock, const void *buf, size_t len, int flags);

static size_t s_send_short; /* the next TCP send sends at most this (0: no limit) */
static int s_send_eagain;   /* the next sends fail with EAGAIN */
static int s_send_error;    /* the next send fails with this errno (0: none) */
static int s_sends;         /* calls */

ssize_t owlink_test_send(int sock, const void *buf, size_t len, int flags)
{
  ssize_t n;

  s_sends++;
  if (s_send_eagain > 0)
  {
    s_send_eagain--;
    errno = EAGAIN;
    n = -1;
  }
  else if (s_send_error != 0)
  {
    errno = s_send_error;
    s_send_error = 0;
    n = -1;
  }
  else
  {
    size_t take = ((s_send_short != 0U) && (len > s_send_short)) ? s_send_short : len;

    s_send_short = 0U;
    n = send(sock, buf, take, flags);
  }

  return n;
}

/* ---- Helpers --------------------------------------------------------------------------- */

static int open_fds(void)
{
  DIR *d = opendir("/proc/self/fd");
  int n = 0;

  if (d != NULL)
  {
    while (readdir(d) != NULL)
    {
      n++;
    }
    (void)closedir(d);
  }
  return n;
}

static void sleep_ms(long ms)
{
  struct timespec t;

  t.tv_sec = ms / 1000;
  t.tv_nsec = (ms % 1000) * 1000000L;
  (void)nanosleep(&t, NULL);
}

/* A socket bound to 127.0.0.1 on a port of the system's, and that port. */
static int bound(int type, uint16_t *port)
{
  struct sockaddr_in a;
  socklen_t len = sizeof(a);
  int s = socket(AF_INET, type, 0);
  int one = 1;

  (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  (void)bind(s, (struct sockaddr *)&a, sizeof(a));
  (void)getsockname(s, (struct sockaddr *)&a, &len);
  *port = ntohs(a.sin_port);
  if (type == SOCK_STREAM)
  {
    (void)listen(s, 4);
  }
  return s;
}

static bool readable(int s, int ms)
{
  struct pollfd p;

  p.fd = s;
  p.events = POLLIN;
  p.revents = 0;
  return poll(&p, 1, ms) > 0;
}

/* The DNS server: the next query (its bytes in @p q, its sender in @p from); its length. */
static ssize_t dns_take(int srv, uint8_t *q, struct sockaddr_in *from)
{
  socklen_t len = sizeof(*from);

  if (!readable(srv, 1000))
  {
    return -1;
  }
  return recvfrom(srv, q, 512U, 0, (struct sockaddr *)from, &len);
}

/* The reply to query @p q (@p qlen bytes): its id (+ @p id_delta), QR set, @p rcode, and an A
 * record of @p addr when @p with_a; @p cut bytes dropped from the end. */
static void dns_answer(int srv, const uint8_t *q, ssize_t qlen, const struct sockaddr_in *to,
                       uint8_t rcode, bool with_a, const uint8_t addr[4], int id_delta,
                       size_t cut)
{
  static const uint8_t rr[12] = {0xC0U, 0x0CU, 0x00U, 0x01U, 0x00U, 0x01U,
                                 0x00U, 0x00U, 0x00U, 0x3CU, 0x00U, 0x04U};
  uint8_t r[600];
  size_t n = (size_t)qlen;
  uint16_t id = (uint16_t)(((uint32_t)q[0] << 8U) | q[1]);

  memcpy(r, q, n);
  id = (uint16_t)(id + id_delta);
  r[0] = (uint8_t)(id >> 8U);
  r[1] = (uint8_t)(id & 0xFFU);
  r[2] = 0x81U;
  r[3] = (uint8_t)(0x80U | rcode);
  r[7] = with_a ? 1U : 0U;
  if (with_a)
  {
    memcpy(&r[n], rr, sizeof(rr));
    n += sizeof(rr);
    memcpy(&r[n], addr, 4U);
    n += 4U;
  }
  (void)sendto(srv, r, n - cut, 0, (const struct sockaddr *)to, sizeof(*to));
}

/* Read the DNS module (its fake clock @p now) up to 200 times, 1 ms apart, until it ends. */
static owlink_probe_read_t dns_wait(int32_t *code, uint32_t now)
{
  owlink_probe_read_t r = OWLINK_PROBE_RUNNING;
  int i;

  for (i = 0; (i < 200) && (r == OWLINK_PROBE_RUNNING); i++)
  {
    r = owlink_esp_idf_dns_read(code, now);
    if (r == OWLINK_PROBE_RUNNING)
    {
      sleep_ms(1);
    }
  }
  return r;
}

static owlink_probe_read_t http_wait(int32_t *code, uint32_t now, int tries)
{
  owlink_probe_read_t r = OWLINK_PROBE_RUNNING;
  int i;

  for (i = 0; (i < tries) && (r == OWLINK_PROBE_RUNNING); i++)
  {
    r = owlink_esp_idf_http_read(code, now);
    if (r == OWLINK_PROBE_RUNNING)
    {
      sleep_ms(1);
    }
  }
  return r;
}

/* ---- N01: the DNS module ---------------------------------------------------------------- */

/* One query for example.com answered with @p rcode / an A record / a foreign reply first /
 * @p cut bytes short: the result and its code; the socket closed. */
static void n01_case(uint8_t rcode, bool with_a, bool foreign_first, size_t cut,
                     owlink_probe_read_t want, int32_t want_code)
{
  static const uint8_t addr[4] = {10U, 0U, 0U, 7U};
  uint8_t q[512];
  struct sockaddr_in from;
  uint16_t port;
  int srv = bound(SOCK_DGRAM, &port);
  int fds = open_fds();
  int32_t code = 99;
  ssize_t qlen;

  CHECK(owlink_esp_idf_dns_start(s_loop, port, "example.com", 300U, 1000U));
  qlen = dns_take(srv, q, &from);
  CHECK(qlen == 29);
  if (qlen > 0)
  {
    if (foreign_first)
    {
      dns_answer(srv, q, qlen, &from, 0U, true, addr, 1, 0U); /* another id */
      CHECK(dns_wait(&code, 1010U) == OWLINK_PROBE_RUNNING);
    }
    dns_answer(srv, q, qlen, &from, rcode, with_a, addr, 0, cut);
  }
  CHECK(dns_wait(&code, 1020U) == want);
  CHECK(code == want_code);
  CHECK(open_fds() == fds); /* the module's socket closed */
  (void)close(srv);
}

static void test_N01_dns(void)
{
  uint8_t q[512];
  struct sockaddr_in from;
  uint16_t port;
  int srv;
  int fds;
  int32_t code = 99;

  printf("N01 the DNS socket module\n");
  n01_case(0U, true, false, 0U, OWLINK_PROBE_OK, 0);      /* a pass */
  n01_case(3U, false, false, 0U, OWLINK_PROBE_OK, 3);     /* NXDOMAIN */
  n01_case(0U, false, false, 0U, OWLINK_PROBE_FAILED, -2); /* NODATA */
  n01_case(0U, true, true, 0U, OWLINK_PROBE_OK, 0);       /* a foreign id first */
  n01_case(0U, true, false, 2U, OWLINK_PROBE_FAILED, -3); /* cut short: malformed */

  /* No answer: RUNNING before the deadline, -1 at it, the socket closed. */
  srv = bound(SOCK_DGRAM, &port);
  fds = open_fds();
  CHECK(owlink_esp_idf_dns_start(s_loop, port, "example.com", 300U, 1000U));
  CHECK(open_fds() == fds + 1);
  CHECK(dns_take(srv, q, &from) == 29);
  CHECK(owlink_esp_idf_dns_read(&code, 1299U) == OWLINK_PROBE_RUNNING);
  CHECK(owlink_esp_idf_dns_read(&code, 1300U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  CHECK(open_fds() == fds);

  /* The deadline from check() alone (link_status()); abandon closes too, then RUNNING. */
  CHECK(owlink_esp_idf_dns_start(s_loop, port, "example.com", 300U, 2000U));
  owlink_esp_idf_dns_check(2299U);
  CHECK(open_fds() == fds + 1);
  owlink_esp_idf_dns_check(2300U);
  CHECK(open_fds() == fds);
  CHECK(owlink_esp_idf_dns_start(s_loop, port, "example.com", 300U, 3000U));
  owlink_esp_idf_dns_abandon();
  CHECK(open_fds() == fds);
  CHECK(owlink_esp_idf_dns_read(&code, 3001U) == OWLINK_PROBE_RUNNING);
  /* A start replaces the last query: one socket open. */
  CHECK(owlink_esp_idf_dns_start(s_loop, port, "example.com", 300U, 4000U));
  CHECK(owlink_esp_idf_dns_start(s_loop, port, "example.com", 300U, 4001U));
  CHECK(open_fds() == fds + 1);
  owlink_esp_idf_dns_abandon();
  (void)close(srv);
}

/* ---- N02: the HTTP module --------------------------------------------------------------- */

/* The HTTP server's side of one exchange: accept, take the request (checked against
 * @p want_request when not NULL), then send @p response (NULL: nothing) in two pieces split at
 * @p split (0: whole), then close (or, @p reset, reset). Polls the module between steps. */
typedef struct
{
  int listen_fd;
  int conn;
  char request[600];
  size_t request_len;
} server_t;

static bool server_accept(server_t *s, uint32_t now)
{
  int i;
  int32_t code = 0;

  s->conn = -1;
  for (i = 0; (i < 500) && (s->conn < 0); i++)
  {
    (void)owlink_esp_idf_http_read(&code, now);
    if (readable(s->listen_fd, 1))
    {
      s->conn = accept(s->listen_fd, NULL, NULL);
    }
  }
  return s->conn >= 0;
}

/* Take the whole request (up to its empty line), polling the module meanwhile. */
static void server_take(server_t *s, uint32_t now)
{
  int i;
  int32_t code = 0;

  s->request_len = 0U;
  s->request[0] = '\0';
  for (i = 0; (i < 500) && (strstr(s->request, "\r\n\r\n") == NULL); i++)
  {
    (void)owlink_esp_idf_http_read(&code, now);
    if (readable(s->conn, 1))
    {
      ssize_t n = recv(s->conn, &s->request[s->request_len],
                       sizeof(s->request) - 1U - s->request_len, 0);

      if (n <= 0)
      {
        break;
      }
      s->request_len += (size_t)n;
      s->request[s->request_len] = '\0';
    }
  }
}

static void server_reset(server_t *s)
{
  struct linger l;

  l.l_onoff = 1;
  l.l_linger = 0;
  (void)setsockopt(s->conn, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
  (void)close(s->conn);
  s->conn = -1;
}

static void server_send(server_t *s, const char *text)
{
  (void)send(s->conn, text, strlen(text), MSG_NOSIGNAL);
}

/* A GET of /generate_204 from 127.0.0.1:port answered by @p response (NULL: none, then the
 * peer's close), the result and its code; the request checked; the sockets closed. */
static void n02_answer(const char *response, owlink_probe_read_t want, int32_t want_code)
{
  char want_req[OWLINK_HTTP_REQUEST_MAX + 1U];
  server_t s;
  uint16_t port;
  int fds;
  int32_t code = 99;
  size_t n;

  memset(&s, 0, sizeof(s));
  s.listen_fd = bound(SOCK_STREAM, &port);
  fds = open_fds();
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/generate_204", port, 3000U,
                                  1000U));
  CHECK(server_accept(&s, 1000U));
  server_take(&s, 1000U);
  n = owlink_http_request_build(want_req, sizeof(want_req), "127.0.0.1", port, "/generate_204");
  want_req[n] = '\0';
  CHECK(strcmp(s.request, want_req) == 0);
  if (response != NULL)
  {
    server_send(&s, response);
  }
  (void)close(s.conn);
  CHECK(http_wait(&code, 1001U, 300) == want);
  CHECK(code == want_code);
  CHECK(open_fds() == fds); /* the server's connection gone, the module's closed */
  (void)close(s.listen_fd);
}

static void test_N02_http(void)
{
  static const uint8_t lo[4] = {127U, 0U, 0U, 1U};
  server_t s;
  uint8_t q[512];
  struct sockaddr_in from;
  uint16_t port;
  uint16_t dport;
  int dns;
  int fds;
  int32_t code = 99;
  ssize_t qlen;

  printf("N02 the HTTP socket module\n");
  n02_answer("HTTP/1.1 204 No Content\r\n\r\n", OWLINK_PROBE_OK, 204);
  n02_answer("HTTP/1.1 302 Found\r\nLocation: http://portal/\r\n\r\n", OWLINK_PROBE_OK, 302);
  n02_answer(NULL, OWLINK_PROBE_FAILED, -1);  /* closed before any byte */
  n02_answer("HTT", OWLINK_PROBE_FAILED, -3); /* closed after some bytes */
  n02_answer("<html>", OWLINK_PROBE_FAILED, -3);

  /* A name resolved by the DNS server, then the GET to the address it gave. */
  memset(&s, 0, sizeof(s));
  s.listen_fd = bound(SOCK_STREAM, &port);
  dns = bound(SOCK_DGRAM, &dport);
  fds = open_fds();
  CHECK(owlink_esp_idf_http_start(s_loop, dport, "probe.test", "/", port, 3000U, 1000U));
  CHECK(open_fds() == fds + 2); /* both sockets opened at the start */
  qlen = dns_take(dns, q, &from);
  CHECK(qlen > 12);
  if (qlen > 0)
  {
    dns_answer(dns, q, qlen, &from, 0U, true, lo, 1, 0U); /* a foreign id first: ignored */
    CHECK(http_wait(&code, 1000U, 20) == OWLINK_PROBE_RUNNING);
    dns_answer(dns, q, qlen, &from, 0U, true, lo, 0, 0U);
  }
  CHECK(server_accept(&s, 1000U));
  CHECK(open_fds() == fds + 2); /* the module's TCP socket and ours: its UDP one closed */
  server_take(&s, 1000U);
  CHECK(strstr(s.request, "Host: probe.test:") != NULL);
  server_send(&s, "HTTP/1.0 204\r\n\r\n");
  CHECK(http_wait(&code, 1001U, 300) == OWLINK_PROBE_OK);
  CHECK(code == 204);
  (void)close(s.conn);
  CHECK(open_fds() == fds);

  /* The name not resolved: NXDOMAIN gives -2 at once; no answer, -2 at the deadline. */
  CHECK(owlink_esp_idf_http_start(s_loop, dport, "probe.test", "/", port, 3000U, 2000U));
  qlen = dns_take(dns, q, &from);
  if (qlen > 0)
  {
    dns_answer(dns, q, qlen, &from, 3U, false, lo, 0, 0U);
  }
  CHECK(http_wait(&code, 2001U, 300) == OWLINK_PROBE_FAILED);
  CHECK(code == -2);
  CHECK(open_fds() == fds);
  CHECK(owlink_esp_idf_http_start(s_loop, dport, "probe.test", "/", port, 3000U, 3000U));
  CHECK(dns_take(dns, q, &from) > 12);
  CHECK(owlink_esp_idf_http_read(&code, 5999U) == OWLINK_PROBE_RUNNING);
  CHECK(owlink_esp_idf_http_read(&code, 6000U) == OWLINK_PROBE_FAILED);
  CHECK(code == -2);
  CHECK(open_fds() == fds);

  /* The status line in pieces: undecided after the first, the status after the second. */
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/", port, 3000U, 4000U));
  CHECK(server_accept(&s, 4000U));
  server_take(&s, 4000U);
  server_send(&s, "HTTP/1.");
  CHECK(http_wait(&code, 4001U, 50) == OWLINK_PROBE_RUNNING);
  server_send(&s, "1 200 OK\r\n");
  CHECK(http_wait(&code, 4002U, 300) == OWLINK_PROBE_OK);
  CHECK(code == 200);
  (void)close(s.conn);
  CHECK(open_fds() == fds);

  /* A server that never answers: -1 at the deadline, the socket closed. */
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/", port, 3000U, 5000U));
  CHECK(server_accept(&s, 5000U));
  server_take(&s, 5000U);
  CHECK(http_wait(&code, 7999U, 20) == OWLINK_PROBE_RUNNING);
  CHECK(owlink_esp_idf_http_read(&code, 8000U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  (void)close(s.conn);
  CHECK(open_fds() == fds);

  /* A server that resets after accepting (the request then can't go, or the reply never
   * comes): -1, and no SIGPIPE ends this test. */
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/", port, 3000U, 6000U));
  CHECK(server_accept(&s, 6000U));
  server_reset(&s);
  CHECK(http_wait(&code, 6001U, 300) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  CHECK(open_fds() == fds);

  /* A partial send, then an EAGAIN: the request arrives whole all the same. */
  s_send_short = 10U;
  s_send_eagain = 0;
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/generate_204", port, 3000U,
                                  7000U));
  CHECK(server_accept(&s, 7000U));
  s_send_eagain = 1; /* the send after the partial one */
  server_take(&s, 7000U);
  CHECK(strncmp(s.request, "GET /generate_204 HTTP/1.1\r\nHost: 127.0.0.1:", 44U) == 0);
  CHECK(strstr(s.request, "User-Agent: OpenWiFiLink\r\n\r\n") != NULL);
  server_send(&s, "HTTP/1.1 204 \r\n");
  CHECK(http_wait(&code, 7001U, 300) == OWLINK_PROBE_OK);
  CHECK(code == 204);
  (void)close(s.conn);
  CHECK(s_send_eagain == 0);

  /* The peer gone while the request is half sent (its RST in between): the next send fails
   * (ECONNRESET), -1. */
  s_send_short = 10U;
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/", port, 3000U, 7500U));
  CHECK(server_accept(&s, 7500U));
  (void)close(s.conn);
  sleep_ms(20);
  CHECK(http_wait(&code, 7501U, 300) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  CHECK(open_fds() == fds);

  /* A request that can't be sent (a send error other than EAGAIN): -1. */
  s_send_error = EPIPE;
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/", port, 3000U, 8000U));
  CHECK(server_accept(&s, 8000U));
  CHECK(http_wait(&code, 8001U, 300) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  (void)close(s.conn);
  CHECK(open_fds() == fds);
  (void)close(s.listen_fd);
  (void)close(dns);

  /* A refused connection (a port nobody listens on): -1 (SO_ERROR, or at once). */
  s.listen_fd = bound(SOCK_STREAM, &port);
  (void)close(s.listen_fd);
  fds = open_fds();
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "127.0.0.1", "/", port, 3000U, 9000U));
  CHECK(http_wait(&code, 9001U, 300) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  CHECK(open_fds() == fds);

  /* A connect that fails at once (no route): -1, at the start's first read. */
  CHECK(owlink_esp_idf_http_start(s_loop, 53U, "255.255.255.255", "/", 80U, 3000U, 9100U));
  CHECK(owlink_esp_idf_http_read(&code, 9100U) == OWLINK_PROBE_FAILED);
  CHECK(code == -1);
  CHECK(open_fds() == fds);

  /* Abandon closes both sockets; a read then is RUNNING. */
  dns = bound(SOCK_DGRAM, &dport);
  fds = open_fds();
  CHECK(owlink_esp_idf_http_start(s_loop, dport, "probe.test", "/", 80U, 3000U, 9200U));
  CHECK(open_fds() == fds + 2);
  owlink_esp_idf_http_abandon();
  CHECK(open_fds() == fds);
  CHECK(owlink_esp_idf_http_read(&code, 9201U) == OWLINK_PROBE_RUNNING);
  /* The deadline from check() alone. */
  CHECK(owlink_esp_idf_http_start(s_loop, dport, "probe.test", "/", 80U, 3000U, 9300U));
  owlink_esp_idf_http_check(12300U);
  CHECK(open_fds() == fds);
  (void)close(dns);
}

int main(void)
{
  printf("OpenWiFiLink socket probe tests\n");
  test_N01_dns();
  test_N02_http();
  printf("%d checks, %d failures\n", s_checks, s_failures);
  return (s_failures == 0) ? 0 : 1;
}
