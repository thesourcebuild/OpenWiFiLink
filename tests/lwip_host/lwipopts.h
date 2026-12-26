/**
 * @file lwipopts.h
 * @brief lwIP's options for the host test L01: IPv4, UDP and TCP, no OS, no sockets.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_TEST_LWIPOPTS_H
#define OWLINK_TEST_LWIPOPTS_H

#define NO_SYS                1
#define SYS_LIGHTWEIGHT_PROT  0
#define LWIP_IPV4             1
#define LWIP_IPV6             0
#define LWIP_UDP              1
#define LWIP_TCP              1
#define LWIP_RAW              0
#define LWIP_DNS              0
#define LWIP_SOCKET           0
#define LWIP_NETCONN          0

#endif /* OWLINK_TEST_LWIPOPTS_H */
