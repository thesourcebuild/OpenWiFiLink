/**
 * @file owlink_prov_esp32.cpp
 * @brief Provisioning's port for the Arduino ESP32 core (see owlink_prov_arduino.h): the access
 *        point through WiFi.softAP() beside the station, ended with WiFi.AP.end(); the setup
 *        page over the sockets interface; the core's DHCP server.
 *
 * softAP() waits for the access point's start event (typically a few ms, at most 1 s): a
 * bounded wait inside the poll. docs/provisioning.md#arduino-esp32
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <WiFi.h>

#include "driver/uart_vfs.h"
#include "sdkconfig.h"
#include "extensions/provisioning/arduino/owlink_prov_arduino.h"
#include "extensions/provisioning/esp_idf/owlink_prov_sockets.h"

#if CONFIG_IDF_TARGET_ESP32
#define OWLINK_PROV_ESP_CHIP "ESP32"
#elif CONFIG_IDF_TARGET_ESP32S2
#define OWLINK_PROV_ESP_CHIP "ESP32-S2"
#elif CONFIG_IDF_TARGET_ESP32S3
#define OWLINK_PROV_ESP_CHIP "ESP32-S3"
#elif CONFIG_IDF_TARGET_ESP32C2
#define OWLINK_PROV_ESP_CHIP "ESP32-C2"
#elif CONFIG_IDF_TARGET_ESP32C3
#define OWLINK_PROV_ESP_CHIP "ESP32-C3"
#elif CONFIG_IDF_TARGET_ESP32C5
#define OWLINK_PROV_ESP_CHIP "ESP32-C5"
#elif CONFIG_IDF_TARGET_ESP32C6
#define OWLINK_PROV_ESP_CHIP "ESP32-C6"
#else
#define OWLINK_PROV_ESP_CHIP CONFIG_IDF_TARGET
#endif

#define UART_DESCRIPTOR 32U
#define UART_TX_NEEDED 486 /* 2 x (the largest packet, 211 bytes, + 32) */

static owlink_prov_sockets_t s_sockets;
static owlink_prov_net_t s_net;

/* 20 MHz, as the ESP-IDF port sets it: at the default 40 MHz a classic ESP32's station got no
 * answer to its authentication. ESP-IDF 6 (core 4) names it WIFI_BW20, ESP-IDF 5 WIFI_BW_HT20. */
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 4)
#define OWLINK_PROV_AP_BW WIFI_BW20
#else
#define OWLINK_PROV_AP_BW WIFI_BW_HT20
#endif

static bool esp32_ap_start(void *ctx, const char *ssid, const char *password, uint8_t channel)
{
  (void)ctx;
  return WiFi.softAP(ssid, password, (channel != 0U) ? (int)channel : 1, 0, 4) &&
         WiFi.AP.bandwidth(OWLINK_PROV_AP_BW);
}

static void esp32_ap_stop(void *ctx)
{
  (void)ctx;
  (void)WiFi.AP.end(); /* no wait, unlike softAPdisconnect() */
}

static void esp32_ap_address(void *ctx, uint8_t ip[4])
{
  IPAddress a = WiFi.softAPIP();

  (void)ctx;
  for (uint8_t i = 0U; i < 4U; i++)
  {
    ip[i] = a[i];
  }
}

static void esp32_mac(void *ctx, uint8_t mac[6])
{
  (void)ctx;
  (void)WiFi.macAddress(mac);
}

owlink_result_t owlink_prov_arduino_port(owlink_prov_port_t *port)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (port != NULL)
  {
    result = owlink_prov_sockets_init(&s_sockets, &s_net, NULL);
  }
  if (result == OWLINK_OK)
  {
    (void)memset(port, 0, sizeof(*port));
    port->ap_start = esp32_ap_start;
    port->ap_stop = esp32_ap_stop;
    port->ap_address = esp32_ap_address;
    port->mac = esp32_mac;
    port->chip = OWLINK_PROV_ESP_CHIP;
    port->ap_with_sta = true;
    port->dhcp = false; /* the core's own server */
    port->net = &s_net;
  }

  return result;
}

static size_t stream_read(void *ctx, uint8_t *buf, size_t len)
{
  Stream *s = static_cast<Stream *>(ctx);
  size_t n = 0U;

  while ((n < len) && (s->available() > 0))
  {
    int c = s->read();

    if (c < 0)
    {
      break;
    }
    buf[n] = (uint8_t)c;
    n++;
  }

  return n;
}

/* A UART, or a stream of unknown kind: room for twice the packet and the driver's descriptor,
 * and more than the hardware FIFO (the figure availableForWrite() falls back on). */
static bool uart_write(void *ctx, const uint8_t *data, size_t len)
{
  Stream *s = static_cast<Stream *>(ctx);
  size_t need = 2U * (len + UART_DESCRIPTOR);
  int room;

  if (need < (size_t)(SOC_UART_FIFO_LEN + 1))
  {
    need = (size_t)(SOC_UART_FIFO_LEN + 1);
  }
  room = s->availableForWrite();

  return (room >= 0) && ((size_t)room >= need) && (s->write(data, len) == len);
}

static void serial_fill(owlink_prov_serial_t *serial, Stream *s,
                        bool (*write)(void *, const uint8_t *, size_t))
{
  serial->ctx = s;
  serial->write = write;
  serial->read = stream_read;
}

owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, Stream &s)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (serial != NULL)
  {
    serial_fill(serial, &s, uart_write);
    result = OWLINK_OK;
  }

  return result;
}

owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, HardwareSerial &uart)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (serial != NULL)
  {
#if !defined(ESP_ARDUINO_VERSION_MAJOR) || (ESP_ARDUINO_VERSION_MAJOR < 4)
    result = OWLINK_ERR_UNSUPPORTED; /* the write rule is ESP-IDF 6.1's UART driver's */
#else
    uart.flush();
    result = (uart.availableForWrite() >= UART_TX_NEEDED) ? OWLINK_OK : OWLINK_ERR_CONFIG;
#endif
  }
  if (result == OWLINK_OK)
  {
    if (&uart == &Serial0)
    {
      uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM); /* printf through the ring */
    }
    serial_fill(serial, static_cast<Stream *>(&uart), uart_write);
  }

  return result;
}

#if SOC_USB_SERIAL_JTAG_SUPPORTED

static bool cdc_write(void *ctx, const uint8_t *data, size_t len)
{
  Stream *s = static_cast<Stream *>(ctx);
  int room = s->availableForWrite();

  return (room >= 0) && ((size_t)room >= len) && (s->write(data, len) == len);
}

owlink_result_t owlink_prov_serial_arduino(owlink_prov_serial_t *serial, HWCDC &usb)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (serial != NULL)
  {
    serial_fill(serial, static_cast<Stream *>(&usb), cdc_write);
    result = OWLINK_OK;
  }

  return result;
}

#endif /* SOC_USB_SERIAL_JTAG_SUPPORTED */

#endif /* ARDUINO_ARCH_ESP32 */
