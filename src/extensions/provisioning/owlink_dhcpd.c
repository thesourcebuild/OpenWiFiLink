/**
 * @file owlink_dhcpd.c
 * @brief The setup network's DHCP server: DISCOVER to OFFER, REQUEST to ACK or NAK, RELEASE.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/owlink_dhcpd.h"

#include <string.h>

#define DHCP_FIXED 236U /* op to file */
#define DHCP_OPTIONS 240U
#define DHCP_DISCOVER 1U
#define DHCP_OFFER 2U
#define DHCP_REQUEST 3U
#define DHCP_DECLINE 4U
#define DHCP_ACK 5U
#define DHCP_NAK 6U
#define DHCP_RELEASE 7U

static const uint8_t owlink_dhcpd_cookie[4] = {99U, 130U, 83U, 99U};

void owlink_dhcpd_init(owlink_dhcpd_t *d, const uint8_t ip[4])
{
  (void)memset(d, 0, sizeof(*d));
  (void)memcpy(d->ip, ip, 4U);
}

/* A lease that is held: used and not past its hour. */
static bool owlink_dhcpd_held(const owlink_dhcpd_lease_t *l, uint32_t now_ms)
{
  return l->used && ((uint32_t)(now_ms - l->start_ms) < (OWLINK_DHCPD_LEASE_S * 1000U));
}

/* The lease held by @p mac, or OWLINK_DHCPD_LEASES. */
static size_t owlink_dhcpd_find(const owlink_dhcpd_t *d, const uint8_t mac[6], uint32_t now_ms)
{
  size_t found = OWLINK_DHCPD_LEASES;
  size_t i;

  for (i = 0U; i < OWLINK_DHCPD_LEASES; i++)
  {
    if ((found == OWLINK_DHCPD_LEASES) && owlink_dhcpd_held(&d->leases[i], now_ms) &&
        (memcmp(d->leases[i].mac, mac, 6U) == 0))
    {
      found = i;
    }
  }

  return found;
}

/* A free lease (never used or past its hour), or OWLINK_DHCPD_LEASES. */
static size_t owlink_dhcpd_free(const owlink_dhcpd_t *d, uint32_t now_ms)
{
  size_t found = OWLINK_DHCPD_LEASES;
  size_t i;

  for (i = 0U; i < OWLINK_DHCPD_LEASES; i++)
  {
    if ((found == OWLINK_DHCPD_LEASES) && !owlink_dhcpd_held(&d->leases[i], now_ms))
    {
      found = i;
    }
  }

  return found;
}

static void owlink_dhcpd_take(owlink_dhcpd_t *d, size_t i, const uint8_t mac[6], uint32_t now_ms)
{
  d->leases[i].used = true;
  (void)memcpy(d->leases[i].mac, mac, 6U);
  d->leases[i].start_ms = now_ms;
}

/* An option: code, length, value. */
static void owlink_dhcpd_opt(uint8_t *out, size_t *at, uint8_t code, const uint8_t *v, uint8_t n)
{
  out[*at] = code;
  out[*at + 1U] = n;
  (void)memcpy(&out[*at + 2U], v, n);
  *at += 2U + (size_t)n;
}

/* The reply of @p type for the request @p msg, the lease @p i (OFFER, ACK) or none (NAK). */
static size_t owlink_dhcpd_reply(const owlink_dhcpd_t *d, const uint8_t *msg, uint8_t type,
                                 size_t i, uint8_t *out)
{
  static const uint8_t mask[4] = {255U, 255U, 255U, 0U};
  static const uint8_t lease_s[4] = {(uint8_t)((OWLINK_DHCPD_LEASE_S >> 24) & 0xFFU),
                                     (uint8_t)((OWLINK_DHCPD_LEASE_S >> 16) & 0xFFU),
                                     (uint8_t)((OWLINK_DHCPD_LEASE_S >> 8) & 0xFFU),
                                     (uint8_t)(OWLINK_DHCPD_LEASE_S & 0xFFU)};
  size_t at = DHCP_OPTIONS;

  (void)memset(out, 0, OWLINK_DHCPD_REPLY_SIZE);
  out[0] = 2U; /* BOOTREPLY */
  out[1] = 1U;
  out[2] = 6U;
  (void)memcpy(&out[4], &msg[4], 4U);    /* xid */
  (void)memcpy(&out[10], &msg[10], 2U);  /* flags */
  (void)memcpy(&out[24], &msg[24], 4U);  /* giaddr */
  (void)memcpy(&out[28], &msg[28], 16U); /* chaddr */
  if (type != DHCP_NAK)
  {
    (void)memcpy(&out[16], d->ip, 3U); /* yiaddr */
    out[19] = (uint8_t)(OWLINK_DHCPD_FIRST + (uint8_t)i);
  }
  (void)memcpy(&out[DHCP_FIXED], owlink_dhcpd_cookie, 4U);
  owlink_dhcpd_opt(out, &at, 53U, &type, 1U);
  owlink_dhcpd_opt(out, &at, 54U, d->ip, 4U);
  if (type != DHCP_NAK)
  {
    owlink_dhcpd_opt(out, &at, 51U, lease_s, 4U);
    owlink_dhcpd_opt(out, &at, 1U, mask, 4U);
    owlink_dhcpd_opt(out, &at, 3U, d->ip, 4U);
    owlink_dhcpd_opt(out, &at, 6U, d->ip, 4U);
  }
  out[at] = 255U;

  return OWLINK_DHCPD_REPLY_SIZE;
}

size_t owlink_dhcpd_input(owlink_dhcpd_t *d, const uint8_t *msg, size_t len, uint32_t now_ms,
                          uint8_t *out, size_t cap)
{
  size_t result = 0U;
  uint8_t type = 0U;
  bool has_requested = false;
  uint8_t requested[4] = {0U, 0U, 0U, 0U};
  bool other_server = false;
  bool ok = (cap >= OWLINK_DHCPD_REPLY_SIZE) && (len > DHCP_OPTIONS) && (msg[0] == 1U) &&
            (msg[1] == 1U) && (msg[2] == 6U) &&
            (memcmp(&msg[DHCP_FIXED], owlink_dhcpd_cookie, 4U) == 0);
  size_t at = DHCP_OPTIONS;

  /* The options read: the message type, the address asked for, the server chosen. */
  while (ok && (at < len) && (msg[at] != 255U))
  {
    if (msg[at] == 0U)
    {
      at++;
    }
    else if ((at + 1U) < len)
    {
      uint8_t code = msg[at];
      size_t n = msg[at + 1U];

      ok = (at + 2U + n) <= len;
      if (ok && (code == 53U) && (n == 1U))
      {
        type = msg[at + 2U];
      }
      else if (ok && (code == 50U) && (n == 4U))
      {
        has_requested = true;
        (void)memcpy(requested, &msg[at + 2U], 4U);
      }
      else if (ok && (code == 54U) && (n == 4U))
      {
        other_server = (memcmp(&msg[at + 2U], d->ip, 4U) != 0);
      }
      else
      {
        /* Another option: not needed. */
      }
      at += 2U + n;
    }
    else
    {
      ok = false;
    }
  }

  if (ok && (type == DHCP_DISCOVER))
  {
    size_t i = owlink_dhcpd_find(d, &msg[28], now_ms);

    if (i == OWLINK_DHCPD_LEASES)
    {
      i = owlink_dhcpd_free(d, now_ms);
    }
    if (i < OWLINK_DHCPD_LEASES)
    {
      owlink_dhcpd_take(d, i, &msg[28], now_ms);
      result = owlink_dhcpd_reply(d, msg, DHCP_OFFER, i, out);
    }
  }
  else if (ok && (type == DHCP_REQUEST) && !other_server)
  {
    size_t i = owlink_dhcpd_find(d, &msg[28], now_ms);
    size_t asked = OWLINK_DHCPD_LEASES;

    if (!has_requested)
    {
      (void)memcpy(requested, &msg[12], 4U); /* ciaddr: a renewal */
    }
    if ((memcmp(requested, d->ip, 3U) == 0) && (requested[3] >= OWLINK_DHCPD_FIRST) &&
        (requested[3] < (OWLINK_DHCPD_FIRST + OWLINK_DHCPD_LEASES)))
    {
      asked = (size_t)requested[3] - OWLINK_DHCPD_FIRST;
    }
    if ((i == OWLINK_DHCPD_LEASES) && (asked < OWLINK_DHCPD_LEASES) &&
        !owlink_dhcpd_held(&d->leases[asked], now_ms))
    {
      i = asked; /* no lease yet, and the address asked for is free */
    }
    if ((i < OWLINK_DHCPD_LEASES) && (i == asked))
    {
      owlink_dhcpd_take(d, i, &msg[28], now_ms);
      result = owlink_dhcpd_reply(d, msg, DHCP_ACK, i, out);
    }
    else
    {
      result = owlink_dhcpd_reply(d, msg, DHCP_NAK, 0U, out);
    }
  }
  else if (ok && ((type == DHCP_RELEASE) || (type == DHCP_DECLINE)))
  {
    size_t i = owlink_dhcpd_find(d, &msg[28], now_ms);

    if (i < OWLINK_DHCPD_LEASES)
    {
      d->leases[i].used = false;
    }
  }
  else
  {
    /* Not ours, or nothing to answer. */
  }

  return result;
}
