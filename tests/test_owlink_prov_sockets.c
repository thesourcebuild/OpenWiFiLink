/**
 * @file test_owlink_prov_sockets.c
 * @brief Host test of the setup page's sockets interface on real sockets (SCENARIOS.md: N03),
 *        POSIX only, as a user: high ports, bound to 127.0.0.1 as the access point's address.
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "extensions/provisioning/esp_idf/owlink_prov_sockets.h"

#define HTTP_PORT 18080U
#define DNS_PORT 15353U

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

static owlink_prov_sockets_t s_s;
static owlink_prov_net_t s_net;
static const uint8_t s_ap[4] = {127U, 0U, 0U, 1U};

static void pause_ms(long ms)
{
  struct timespec t = {0, ms * 1000000L};

  (void)nanosleep(&t, NULL);
}

static struct sockaddr_in addr(const char *ip, uint16_t port)
{
  struct sockaddr_in a;

  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  (void)inet_pton(AF_INET, ip, &a.sin_addr);
  return a;
}

/* A blocking client with a 2 s receive timeout, connected to @p ip:@p port, or -1. */
static int client(const char *ip, uint16_t port)
{
  struct sockaddr_in a = addr(ip, port);
  struct timeval tv = {2, 0};
  int fd = socket(AF_INET, SOCK_STREAM, 0);

  (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0)
  {
    (void)close(fd);
    fd = -1;
  }
  return fd;
}

/* accept() polled until a slot comes (the connection may take a moment), or -1. */
static int32_t accept_wait(void)
{
  int32_t slot = -1;
  int i;

  for (i = 0; (i < 100) && (slot < 0); i++)
  {
    slot = s_net.accept(s_net.ctx);
    if (slot < 0)
    {
      pause_ms(5);
    }
  }
  return slot;
}

/* recv() polled until it gives bytes or ends. */
static int32_t recv_wait(int32_t slot, uint8_t *buf, size_t len)
{
  int32_t n = 0;
  int i;

  for (i = 0; (i < 100) && (n == 0); i++)
  {
    n = s_net.recv(s_net.ctx, slot, buf, len);
    if (n == 0)
    {
      pause_ms(5);
    }
  }
  return n;
}

/* What the client reads until the server's close (EOF). */
static size_t read_all(int fd, char *buf, size_t cap)
{
  size_t at = 0U;
  ssize_t n = 1;

  while ((n > 0) && (at < cap))
  {
    n = recv(fd, &buf[at], cap - at, 0);
    at += (n > 0) ? (size_t)n : 0U;
  }
  return at;
}

static void setup(void)
{
  owlink_prov_sockets_config_t cfg = {HTTP_PORT, DNS_PORT};

  CHECK(owlink_prov_sockets_init(&s_s, &s_net, &cfg) == OWLINK_OK);
  CHECK((s_net.http_port == HTTP_PORT) && (s_net.ended == NULL));
}

static void serve_one(void)
{
  static const char req[] = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
  static const char resp[] = "HTTP/1.0 200 OK\r\nContent-Length: 2\r\n\r\nhi";
  uint8_t buf[256];
  char got[256];
  int fd = client("127.0.0.1", HTTP_PORT);
  int32_t slot;
  size_t n;

  CHECK(fd >= 0);
  /* The request in two pieces, the response whole, then the server's close: the client reads
   * all of it, then EOF */
  CHECK(send(fd, req, 10U, 0) == 10);
  slot = accept_wait();
  CHECK(slot == 0);
  CHECK(recv_wait(slot, buf, sizeof(buf)) == 10);
  CHECK(send(fd, &req[10], sizeof(req) - 11U, 0) == (ssize_t)(sizeof(req) - 11U));
  CHECK(recv_wait(slot, buf, sizeof(buf)) == (int32_t)(sizeof(req) - 11U));
  CHECK(s_net.recv(s_net.ctx, slot, buf, sizeof(buf)) == 0);
  CHECK(s_net.send(s_net.ctx, slot, (const uint8_t *)resp, sizeof(resp) - 1U) ==
        (int32_t)(sizeof(resp) - 1U));
  s_net.end(s_net.ctx, slot);
  n = read_all(fd, got, sizeof(got));
  CHECK((n == sizeof(resp) - 1U) && (memcmp(got, resp, n) == 0));
  (void)close(fd);
  CHECK(s_net.recv(s_net.ctx, slot, buf, sizeof(buf)) == -1); /* the slot is free again */
}

static void test_serve_close_reopen(void)
{
  setup();
  CHECK(s_net.open(s_net.ctx, s_ap, false));
  serve_one();
  /* Close and reopen at once after serving a request: the bind succeeds (SO_REUSEADDR) */
  s_net.close(s_net.ctx);
  CHECK(s_net.open(s_net.ctx, s_ap, false));
  serve_one();
  s_net.close(s_net.ctx);
  /* No DHCP service: refused */
  CHECK(!s_net.open(s_net.ctx, s_ap, true));
  CHECK(owlink_prov_sockets_init(NULL, &s_net, NULL) == OWLINK_ERR_NULL);
}

static void test_bound_to_the_address(void)
{
  int fd;

  setup();
  CHECK(s_net.open(s_net.ctx, s_ap, false));
  /* Another local address: nothing listens there */
  fd = client("127.0.0.2", HTTP_PORT);
  CHECK(fd < 0);
  s_net.close(s_net.ctx);
}

static void test_slots_and_ends(void)
{
  uint8_t buf[64];
  char got[64];
  int fd[4];
  int32_t slot;
  int i;

  setup();
  CHECK(s_net.open(s_net.ctx, s_ap, false));
  /* 3 at once, a fourth refused (closed at once: the client reads EOF) */
  for (i = 0; i < 4; i++)
  {
    fd[i] = client("127.0.0.1", HTTP_PORT);
    CHECK(fd[i] >= 0);
  }
  for (i = 0; i < 3; i++)
  {
    CHECK(accept_wait() == i);
  }
  CHECK(accept_wait() == -1);
  CHECK(read_all(fd[3], got, sizeof(got)) == 0U);
  /* The client closes: -1 */
  (void)close(fd[0]);
  CHECK(recv_wait(0, buf, sizeof(buf)) == -1);
  s_net.end(s_net.ctx, 0);
  /* A send to a closed client ends in -1 (EPIPE suppressed) */
  (void)close(fd[1]);
  pause_ms(20);
  slot = 0;
  for (i = 0; (i < 50) && (slot != -1); i++)
  {
    slot = s_net.send(s_net.ctx, 1, (const uint8_t *)"x", 1U);
    pause_ms(5);
  }
  CHECK(slot == -1);
  s_net.end(s_net.ctx, 1);
  /* close() with a connection open */
  s_net.close(s_net.ctx);
  CHECK(read_all(fd[2], got, sizeof(got)) == 0U);
  for (i = 2; i < 4; i++)
  {
    (void)close(fd[i]);
  }
  CHECK(s_net.recv(s_net.ctx, 2, buf, sizeof(buf)) == -1);
}

static void test_udp(void)
{
  static const uint8_t query[12] = {0x12U, 0x34U, 1U, 0U, 0U, 1U};
  struct sockaddr_in to = addr("127.0.0.1", DNS_PORT);
  struct sockaddr_in me;
  socklen_t me_len = sizeof(me);
  struct timeval tv = {2, 0};
  uint8_t big[700];
  uint8_t buf[600];
  uint8_t from[4];
  uint16_t port = 0U;
  int32_t n = 0;
  int u = socket(AF_INET, SOCK_DGRAM, 0);
  int i;

  setup();
  CHECK(s_net.open(s_net.ctx, s_ap, false));
  (void)setsockopt(u, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  CHECK(s_net.udp_recv(s_net.ctx, 53U, buf, sizeof(buf), from, &port) == 0);
  /* One too big for the buffer, then a query: -1, then the query with its sender */
  memset(big, 7, sizeof(big));
  CHECK(sendto(u, big, sizeof(big), 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)sizeof(big));
  CHECK(sendto(u, query, sizeof(query), 0, (struct sockaddr *)&to, sizeof(to)) == 12);
  (void)getsockname(u, (struct sockaddr *)&me, &me_len);
  for (i = 0; (i < 100) && (n == 0); i++)
  {
    n = s_net.udp_recv(s_net.ctx, 53U, buf, sizeof(buf), from, &port);
    pause_ms((n == 0) ? 5 : 0);
  }
  CHECK(n == -1);
  n = s_net.udp_recv(s_net.ctx, 53U, buf, sizeof(buf), from, &port);
  CHECK((n == 12) && (buf[0] == 0x12U));
  CHECK((from[0] == 127U) && (from[3] == 1U) && (port == ntohs(me.sin_port)));
  /* The reply to the sender */
  CHECK(s_net.udp_send(s_net.ctx, 53U, from, port, query, sizeof(query)));
  CHECK(recv(u, buf, sizeof(buf), 0) == 12);
  CHECK(!s_net.udp_send(s_net.ctx, 67U, from, port, query, sizeof(query)));
  CHECK(s_net.udp_recv(s_net.ctx, 67U, buf, sizeof(buf), from, &port) == 0);
  s_net.close(s_net.ctx);
  CHECK(!s_net.udp_send(s_net.ctx, 53U, from, port, query, sizeof(query)));
  (void)close(u);
}

int main(void)
{
  printf("OpenWiFiLink provisioning: the sockets interface (N03)\n");
  test_serve_close_reopen();
  test_bound_to_the_address();
  test_slots_and_ends();
  test_udp();
  printf("N03 ran: %d checks, %d failures\n", s_checks, s_failures);
  return (s_failures == 0) ? 0 : 1;
}
