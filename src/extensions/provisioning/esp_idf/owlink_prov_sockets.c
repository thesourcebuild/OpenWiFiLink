/**
 * @file owlink_prov_sockets.c
 * @brief The setup page's network interface over non-blocking sockets (see
 *        owlink_prov_sockets.h).
 *
 * A connection is drained of what it sent and closed at end(), so the close is a FIN, not a
 * reset that could cost the client the response. The listening socket sets SO_REUSEADDR, so a
 * reopen binds at once. recvmsg()'s MSG_TRUNC tells a datagram that didn't fit.
 *
 * SPDX-License-Identifier: MIT
 */

#if !defined(ESP_PLATFORM) && defined(OWLINK_SOCKET_HOST_TEST)
#define _POSIX_C_SOURCE 200809L /* the host test: the BSD calls in C99 */
#define _DEFAULT_SOURCE         /* struct msghdr's msg_flags, MSG_TRUNC */
#endif

#include "extensions/provisioning/esp_idf/owlink_prov_sockets.h"

#include <string.h>

#if defined(ESP_PLATFORM) || defined(OWLINK_SOCKET_HOST_TEST)

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/uio.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* At end(), what the client sent after its request is read away, at most this much. */
#define SOCK_DRAIN_MAX 2048U

static bool sock_again(void)
{
  return (errno == EAGAIN) || (errno == EWOULDBLOCK);
}

static void sock_close(int *fd)
{
  if (*fd >= 0)
  {
    (void)close(*fd);
    *fd = -1;
  }
}

static bool sock_nonblock(int fd)
{
  int flags = fcntl(fd, F_GETFL, 0);

  return (flags >= 0) && (fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0);
}

static void sock_addr(struct sockaddr_in *a, const uint8_t ip[4], uint16_t port)
{
  uint32_t v = ((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) | ((uint32_t)ip[2] << 8) |
               (uint32_t)ip[3];

  (void)memset(a, 0, sizeof(*a));
  a->sin_family = AF_INET;
  a->sin_port = htons(port);
  a->sin_addr.s_addr = htonl(v);
}

/* A non-blocking socket of @p type bound to @p ip:@p port, or -1. */
static int sock_open(int type, const uint8_t ip[4], uint16_t port)
{
  struct sockaddr_in a;
  int fd = socket(AF_INET, type, 0);
  int one = 1;
  bool ok = (fd >= 0);

  if (ok && (type == SOCK_STREAM))
  {
    ok = (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0);
  }
  if (ok)
  {
    sock_addr(&a, ip, port);
    ok = sock_nonblock(fd) && (bind(fd, (const struct sockaddr *)&a, sizeof(a)) == 0);
  }
  if (ok && (type == SOCK_STREAM))
  {
    ok = (listen(fd, (int)OWLINK_PROV_WEB_SLOTS) == 0);
  }
  if (!ok)
  {
    sock_close(&fd);
  }

  return fd;
}

static bool sock_slot_ok(const owlink_prov_sockets_t *s, int32_t slot)
{
  return (slot >= 0) && (slot < (int32_t)OWLINK_PROV_WEB_SLOTS) && (s->conn[slot] >= 0);
}

static void net_close(void *ctx)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  uint8_t i;

  for (i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
  {
    sock_close(&s->conn[i]);
  }
  sock_close(&s->listen);
  sock_close(&s->udp);
}

static bool net_open(void *ctx, const uint8_t ip[4], bool dhcp)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  bool ok = !dhcp; /* the platform's access point brings its own DHCP server */

  net_close(s);
  if (ok)
  {
    s->listen = sock_open(SOCK_STREAM, ip, s->cfg.http_port);
    s->udp = sock_open(SOCK_DGRAM, ip, s->cfg.dns_port);
    ok = (s->listen >= 0) && (s->udp >= 0);
  }
  if (!ok)
  {
    net_close(s);
  }

  return ok;
}

static int32_t net_accept(void *ctx)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  int32_t slot = -1;
  int fd = (s->listen >= 0) ? accept(s->listen, NULL, NULL) : -1;

  if (fd >= 0)
  {
    int32_t i = 0;

    while ((i < (int32_t)OWLINK_PROV_WEB_SLOTS) && (s->conn[i] >= 0))
    {
      i++;
    }
    if ((i < (int32_t)OWLINK_PROV_WEB_SLOTS) && sock_nonblock(fd))
    {
      s->conn[i] = fd;
      slot = i;
    }
    else
    {
      (void)close(fd); /* all 3 busy: refused */
    }
  }

  return slot;
}

static int32_t net_recv(void *ctx, int32_t slot, uint8_t *buf, size_t len)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  int32_t result = -1;

  if (sock_slot_ok(s, slot))
  {
    ssize_t n = recv(s->conn[slot], buf, len, 0);

    if (n > 0)
    {
      result = (int32_t)n;
    }
    else if ((n < 0) && sock_again())
    {
      result = 0;
    }
    else
    {
      /* 0: the client closed; another error: ended. */
    }
  }

  return result;
}

static int32_t net_send(void *ctx, int32_t slot, const uint8_t *data, size_t len)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  int32_t result = -1;

  if (sock_slot_ok(s, slot))
  {
    ssize_t n = send(s->conn[slot], data, len, MSG_NOSIGNAL);

    if (n >= 0)
    {
      result = (int32_t)n;
    }
    else if (sock_again())
    {
      result = 0;
    }
    else
    {
      /* The connection ended. */
    }
  }

  return result;
}

static void net_end(void *ctx, int32_t slot)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;

  if (sock_slot_ok(s, slot))
  {
    uint8_t scrap[256];
    size_t drained = 0U;
    ssize_t n = 1;

    while ((n > 0) && (drained < SOCK_DRAIN_MAX))
    {
      n = recv(s->conn[slot], scrap, sizeof(scrap), 0);
      drained += (n > 0) ? (size_t)n : 0U;
    }
    sock_close(&s->conn[slot]);
  }
}

static int32_t net_udp_recv(void *ctx, uint16_t service, uint8_t *buf, size_t len,
                            uint8_t from[4], uint16_t *from_port)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  int32_t result = 0;

  if ((service == 53U) && (s->udp >= 0))
  {
    struct sockaddr_in a;
    struct iovec iov;
    struct msghdr msg;
    ssize_t n;

    (void)memset(&a, 0, sizeof(a));
    (void)memset(&msg, 0, sizeof(msg));
    iov.iov_base = buf;
    iov.iov_len = len;
    msg.msg_name = &a;
    msg.msg_namelen = (socklen_t)sizeof(a);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    n = recvmsg(s->udp, &msg, 0);
    if (n < 0)
    {
      result = sock_again() ? 0 : -1;
    }
    else if ((msg.msg_flags & MSG_TRUNC) != 0)
    {
      result = -1; /* didn't fit: dropped */
    }
    else
    {
      uint32_t v = ntohl(a.sin_addr.s_addr);

      from[0] = (uint8_t)(v >> 24);
      from[1] = (uint8_t)(v >> 16);
      from[2] = (uint8_t)(v >> 8);
      from[3] = (uint8_t)v;
      *from_port = ntohs(a.sin_port);
      result = (int32_t)n;
    }
  }

  return result;
}

static bool net_udp_send(void *ctx, uint16_t service, const uint8_t to[4], uint16_t to_port,
                         const uint8_t *data, size_t len)
{
  owlink_prov_sockets_t *s = (owlink_prov_sockets_t *)ctx;
  bool ok = false;

  if ((service == 53U) && (s->udp >= 0))
  {
    struct sockaddr_in a;

    sock_addr(&a, to, to_port);
    ok = (sendto(s->udp, data, len, 0, (const struct sockaddr *)&a, sizeof(a)) == (ssize_t)len);
  }

  return ok;
}

owlink_result_t owlink_prov_sockets_init(owlink_prov_sockets_t *s, owlink_prov_net_t *net,
                                         const owlink_prov_sockets_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if ((s != NULL) && (net != NULL))
  {
    uint8_t i;

    s->cfg.http_port = ((cfg != NULL) && (cfg->http_port != 0U)) ? cfg->http_port : 80U;
    s->cfg.dns_port = ((cfg != NULL) && (cfg->dns_port != 0U)) ? cfg->dns_port : 53U;
    s->listen = -1;
    s->udp = -1;
    for (i = 0U; i < OWLINK_PROV_WEB_SLOTS; i++)
    {
      s->conn[i] = -1;
    }
    (void)memset(net, 0, sizeof(*net));
    net->ctx = s;
    net->http_port = s->cfg.http_port;
    net->open = net_open;
    net->close = net_close;
    net->accept = net_accept;
    net->recv = net_recv;
    net->send = net_send;
    net->end = net_end;
    net->ended = NULL; /* can't see the client's close: a slot is free again at end() */
    net->udp_recv = net_udp_recv;
    net->udp_send = net_udp_send;
    result = OWLINK_OK;
  }

  return result;
}

#else

owlink_result_t owlink_prov_sockets_init(owlink_prov_sockets_t *s, owlink_prov_net_t *net,
                                         const owlink_prov_sockets_config_t *cfg)
{
  (void)s;
  (void)net;
  (void)cfg;
  return OWLINK_ERR_UNSUPPORTED;
}

#endif /* ESP_PLATFORM || OWLINK_SOCKET_HOST_TEST */
