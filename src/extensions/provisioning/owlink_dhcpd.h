/**
 * @file owlink_dhcpd.h
 * @brief A small DHCP server for the setup network, where the SDK has none (the Pico SDK):
 *        4 leases from .16, an hour each, keyed by MAC; router and DNS the access point's.
 *
 * Pure: a request in, the reply out (to 255.255.255.255:68), or nothing. No option 114: it names
 * a Captive Portal API over HTTPS. docs/provisioning.md#the-web-server-dns-and-dhcp
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_DHCPD_H
#define OWLINK_DHCPD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The leases: the pool's size and its first host number. */
#define OWLINK_DHCPD_LEASES 4U
#define OWLINK_DHCPD_FIRST 16U
/** A lease's length, in seconds. */
#define OWLINK_DHCPD_LEASE_S 3600U
/** A reply's size (BOOTP's minimum: every reply is padded to it). */
#define OWLINK_DHCPD_REPLY_SIZE 300U

/** One lease: the client's MAC, held from start_ms for an hour. */
typedef struct
{
  bool used;
  uint8_t mac[6];
  uint32_t start_ms;
} owlink_dhcpd_lease_t;

/** The server (the handler's): the access point's address and the leases. */
typedef struct
{
  uint8_t ip[4];
  owlink_dhcpd_lease_t leases[OWLINK_DHCPD_LEASES];
} owlink_dhcpd_t;

/** Start over on the access point's address @p ip: no leases. */
void owlink_dhcpd_init(owlink_dhcpd_t *d, const uint8_t ip[4]);

/** A request in; the reply in @p out (cap at least OWLINK_DHCPD_REPLY_SIZE), 0: none. */
size_t owlink_dhcpd_input(owlink_dhcpd_t *d, const uint8_t *msg, size_t len, uint32_t now_ms,
                          uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_DHCPD_H */
