/**
 * @file owlink_prov_uart_rp2.c
 * @brief The RP2040/RP2350 UART driver for Improv (see owlink_prov_uart_rp2.h).
 *
 * Receive: the interrupt is the receive ring's only writer, read() its only reader. Transmit:
 * write() puts the packet whole into the ring; refilling the FIFO and masking or unmasking the
 * transmit interrupt always happen together under one hardware spin lock, from write() or the
 * interrupt, so the interrupt is never left masked with bytes in the ring.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/serial/owlink_prov_uart_rp2.h"

#if OWLINK_PROV_UART_RP2_ON

#include <string.h>

#include "hardware/gpio.h"
#include "hardware/irq.h"

#ifndef UART_IRQ_NUM
#define UART_IRQ_NUM(uart) ((uart_get_index(uart) != 0U) ? UART1_IRQ : UART0_IRQ)
#endif
#ifndef UART_FUNCSEL_NUM
#define UART_FUNCSEL_NUM(uart, gpio) GPIO_FUNC_UART
#endif

static owlink_prov_uart_rp2_t *s_uart[2] = {NULL, NULL};

/* The FIFO refilled from the ring; the transmit interrupt on while bytes remain. Under the
 * spin lock. */
static void uart_refill_locked(owlink_prov_uart_rp2_t *u)
{
  uart_hw_t *hw = uart_get_hw(u->uart);
  uint8_t b = 0U;

  while (uart_is_writable(u->uart) && (owlink_ring_get(&u->tx, &b, 1U) == 1U))
  {
    hw->dr = b;
  }
  if (owlink_ring_used(&u->tx) > 0U)
  {
    hw_set_bits(&hw->imsc, UART_UARTIMSC_TXIM_BITS);
  }
  else
  {
    hw_clear_bits(&hw->imsc, UART_UARTIMSC_TXIM_BITS);
  }
}

static void uart_irq(owlink_prov_uart_rp2_t *u)
{
  const uart_hw_t *hw = uart_get_hw(u->uart);
  uint32_t save;

  while (uart_is_readable(u->uart))
  {
    uint8_t b = (uint8_t)(hw->dr & 0xFFU);

    if (!owlink_ring_put(&u->rx, &b, 1U))
    {
      u->dropped++;
    }
  }
  save = spin_lock_blocking(u->lock);
  uart_refill_locked(u);
  spin_unlock(u->lock, save);
}

static void uart0_isr(void)
{
  if (s_uart[0] != NULL)
  {
    uart_irq(s_uart[0]);
  }
}

static void uart1_isr(void)
{
  if (s_uart[1] != NULL)
  {
    uart_irq(s_uart[1]);
  }
}

static bool uart_write(void *ctx, const uint8_t *data, size_t len)
{
  owlink_prov_uart_rp2_t *u = (owlink_prov_uart_rp2_t *)ctx;
  bool ok = owlink_ring_put(&u->tx, data, len);

  if (ok)
  {
    uint32_t save = spin_lock_blocking(u->lock);

    uart_refill_locked(u);
    spin_unlock(u->lock, save);
  }

  return ok;
}

static size_t uart_read(void *ctx, uint8_t *buf, size_t len)
{
  owlink_prov_uart_rp2_t *u = (owlink_prov_uart_rp2_t *)ctx;

  return owlink_ring_get(&u->rx, buf, len);
}

owlink_result_t owlink_prov_uart_rp2_init(owlink_prov_uart_rp2_t *u, owlink_prov_serial_t *serial,
                                          uart_inst_t *uart, uint32_t tx_pin, uint32_t rx_pin,
                                          uint32_t baud)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  uint32_t idx = 0U;

  if ((u != NULL) && (serial != NULL) && (uart != NULL))
  {
    idx = uart_get_index(uart);
    result = ((s_uart[idx] == NULL) || (s_uart[idx] == u)) ? OWLINK_OK : OWLINK_ERR_CONFIG;
#if defined(LIB_PICO_STDIO_UART) && LIB_PICO_STDIO_UART && defined(PICO_DEFAULT_UART)
    if (idx == (uint32_t)PICO_DEFAULT_UART)
    {
      result = OWLINK_ERR_CONFIG; /* printf would write into its FIFO between packets */
    }
#endif
  }
  if (result == OWLINK_OK)
  {
    (void)memset(u, 0, sizeof(*u));
    u->uart = uart;
    (void)owlink_ring_init(&u->tx, u->tx_buf, OWLINK_PROV_UART_RP2_TX);
    (void)owlink_ring_init(&u->rx, u->rx_buf, OWLINK_PROV_UART_RP2_RX);
    u->lock_num = spin_lock_claim_unused(false);
    result = (u->lock_num >= 0) ? OWLINK_OK : OWLINK_ERR_PLATFORM;
  }
  if (result == OWLINK_OK)
  {
    u->lock = spin_lock_instance((uint)u->lock_num);
    gpio_pull_up((uint)rx_pin); /* an unconnected RX idles high, not as noise */
    (void)uart_init(uart, (uint)baud);
    gpio_set_function((uint)tx_pin, UART_FUNCSEL_NUM(uart, tx_pin));
    gpio_set_function((uint)rx_pin, UART_FUNCSEL_NUM(uart, rx_pin));
    uart_set_fifo_enabled(uart, true);
    s_uart[idx] = u;
    irq_set_exclusive_handler(UART_IRQ_NUM(uart), (idx != 0U) ? uart1_isr : uart0_isr);
    irq_set_enabled(UART_IRQ_NUM(uart), true);
    uart_set_irqs_enabled(uart, true, false);
    serial->ctx = u;
    serial->write = uart_write;
    serial->read = uart_read;
  }

  return result;
}

uint32_t owlink_prov_uart_rp2_stats(const owlink_prov_uart_rp2_t *u)
{
  return (u != NULL) ? u->dropped : 0U;
}

void owlink_prov_uart_rp2_deinit(owlink_prov_uart_rp2_t *u)
{
  if ((u != NULL) && (u->uart != NULL))
  {
    uint32_t idx = uart_get_index(u->uart);

    uart_set_irqs_enabled(u->uart, false, false);
    irq_set_enabled(UART_IRQ_NUM(u->uart), false);
    irq_remove_handler(UART_IRQ_NUM(u->uart), (idx != 0U) ? uart1_isr : uart0_isr);
    s_uart[idx] = NULL;
    spin_lock_unclaim((uint)u->lock_num);
    u->uart = NULL;
  }
}

#endif /* OWLINK_PROV_UART_RP2_ON */
