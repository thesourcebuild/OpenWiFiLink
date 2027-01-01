/**
 * @file owlink_prov_uart_rp2.h
 * @brief An interrupt-driven serial port for Improv on an RP2040/RP2350 hardware UART: a
 *        1024-byte transmit and a 512-byte receive ring, refilled and drained by the UART's
 *        interrupt. Built with OWLINK_PROV_UART_RP2 (the Pico CMake) or on arduino-pico.
 *
 * Init on the core that should take the interrupt; write() and read() from the polling task,
 * on either core. Never the UART stdio uses; on arduino-pico, don't begin() that Serial1 or
 * Serial2 too. docs/provisioning.md#the-rp2040-and-rp2350-uart-driver
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_UART_RP2_H
#define OWLINK_PROV_UART_RP2_H

#if (defined(OWLINK_PROV_UART_RP2) && !defined(ARDUINO)) ||                                   \
    (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED))
#define OWLINK_PROV_UART_RP2_ON 1
#else
#define OWLINK_PROV_UART_RP2_ON 0
#endif

#if OWLINK_PROV_UART_RP2_ON

#include <stdbool.h>
#include <stdint.h>

#include "hardware/sync.h"
#include "hardware/uart.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/serial/owlink_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OWLINK_PROV_UART_RP2_TX 1024U
#define OWLINK_PROV_UART_RP2_RX 512U

/** The driver (static, the application's). */
typedef struct
{
  uart_inst_t *uart;
  owlink_ring_t tx;
  owlink_ring_t rx;
  spin_lock_t *lock;
  int lock_num;
  volatile uint32_t dropped; /* received bytes the full ring dropped */
  uint8_t tx_buf[OWLINK_PROV_UART_RP2_TX];
  uint8_t rx_buf[OWLINK_PROV_UART_RP2_RX];
} owlink_prov_uart_rp2_t;

/** Set up @p uart at @p baud on @p tx_pin / @p rx_pin and fill @p serial: OWLINK_OK,
 *  OWLINK_ERR_NULL, OWLINK_ERR_CONFIG (stdio's UART, or the UART taken), OWLINK_ERR_PLATFORM. */
owlink_result_t owlink_prov_uart_rp2_init(owlink_prov_uart_rp2_t *u, owlink_prov_serial_t *serial,
                                          uart_inst_t *uart, uint32_t tx_pin, uint32_t rx_pin,
                                          uint32_t baud);

/** Received bytes dropped because the receive ring was full. */
uint32_t owlink_prov_uart_rp2_stats(const owlink_prov_uart_rp2_t *u);

/** The interrupts masked, the handler removed, the spin lock given back. */
void owlink_prov_uart_rp2_deinit(owlink_prov_uart_rp2_t *u);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PROV_UART_RP2_ON */

#endif /* OWLINK_PROV_UART_RP2_H */
