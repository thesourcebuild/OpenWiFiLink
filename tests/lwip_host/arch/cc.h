/**
 * @file cc.h
 * @brief lwIP's platform header for the host test L01 (tests/test_owlink_lwip.c): the probe
 *        modules built against lwIP's own headers on a PC, with no lwIP source compiled.
 *
 * Ahead of lwIP's include directory, never with the Pico SDK's pico_lwip/include (its cc.h
 * needs pico.h and <sys/time.h>). lwIP's default empty packing: the modules touch only the PCB
 * and pbuf structs.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_TEST_ARCH_CC_H
#define OWLINK_TEST_ARCH_CC_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif
#define LWIP_PLATFORM_DIAG(x) do { (void)printf x; } while (0)
#define LWIP_PLATFORM_ASSERT(x) do { (void)printf("lwIP assert: %s\n", (x)); abort(); } while (0)
#define LWIP_RAND() ((u32_t)rand())

#endif /* OWLINK_TEST_ARCH_CC_H */
