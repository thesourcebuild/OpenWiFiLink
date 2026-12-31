/**
 * @file owlink_improv.h
 * @brief The Improv Wi-Fi serial protocol: a byte-by-byte parser that skips anything that isn't
 *        a packet (log text, newlines), and the packets the device sends, framed by newlines.
 *
 * Pure: no I/O and no state of the handler's. The commands' meaning is owlink_prov.c's.
 * docs/provisioning.md#improv
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_IMPROV_H
#define OWLINK_IMPROV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Packet types. */
#define OWLINK_IMPROV_TYPE_STATE 0x01U
#define OWLINK_IMPROV_TYPE_ERROR 0x02U
#define OWLINK_IMPROV_TYPE_RPC 0x03U
#define OWLINK_IMPROV_TYPE_RESULT 0x04U

/** States the device sends. */
#define OWLINK_IMPROV_STATE_READY 0x02U
#define OWLINK_IMPROV_STATE_PROVISIONING 0x03U
#define OWLINK_IMPROV_STATE_PROVISIONED 0x04U

/** Errors the device sends. */
#define OWLINK_IMPROV_ERROR_NONE 0x00U
#define OWLINK_IMPROV_ERROR_INVALID 0x01U
#define OWLINK_IMPROV_ERROR_UNKNOWN 0x02U
#define OWLINK_IMPROV_ERROR_UNABLE 0x03U
#define OWLINK_IMPROV_ERROR_OTHER 0xFFU

/** RPC commands. */
#define OWLINK_IMPROV_CMD_WIFI 0x01U
#define OWLINK_IMPROV_CMD_STATE 0x02U
#define OWLINK_IMPROV_CMD_INFO 0x03U
#define OWLINK_IMPROV_CMD_SCAN 0x04U

/** A packet: "IMPROV", version, type, length, up to 255 data bytes, checksum. */
#define OWLINK_IMPROV_PACKET_MAX 265U
/** A packet with the newline before and after it, as the device writes it. */
#define OWLINK_IMPROV_FRAME_MAX 267U

/** owlink_improv_feed(): no packet yet. */
#define OWLINK_IMPROV_IN_MORE 0U
/** owlink_improv_feed(): a packet with a good checksum is in the parser. */
#define OWLINK_IMPROV_IN_PACKET 1U
/** owlink_improv_feed(): a packet with a bad checksum (answered with error 0x01). */
#define OWLINK_IMPROV_IN_BAD 2U

/** The parser (the handler's): a packet as it arrives. */
typedef struct
{
  uint8_t buf[OWLINK_IMPROV_PACKET_MAX];
  uint16_t len;
  bool done; /**< the last feed ended a packet: the next one starts over */
} owlink_improv_parser_t;

/** Start over: no partial packet. */
void owlink_improv_reset(owlink_improv_parser_t *p);

/** A partial packet is in the parser. */
bool owlink_improv_partial(const owlink_improv_parser_t *p);

/** One byte in; a byte that can't continue a packet starts over (or starts one, an 'I'). */
uint8_t owlink_improv_feed(owlink_improv_parser_t *p, uint8_t byte);

/** After OWLINK_IMPROV_IN_PACKET: the packet's type. */
uint8_t owlink_improv_type(const owlink_improv_parser_t *p);

/** After OWLINK_IMPROV_IN_PACKET, an RPC: its command and data; false when malformed. */
bool owlink_improv_rpc(const owlink_improv_parser_t *p, uint8_t *cmd, const uint8_t **data,
                       uint8_t *len);

/** Command 0x01's data into terminated text; false when the lengths don't fit, are too long, or
 *  either holds a NUL. */
bool owlink_improv_wifi(const uint8_t *data, uint8_t len, char ssid[33], char password[65]);

/** A framed packet ("\n", the packet, "\n") into @p out; its size, 0 when it doesn't fit. */
size_t owlink_improv_frame(uint8_t *out, size_t cap, uint8_t type, const uint8_t *data,
                           uint8_t len);

/** A framed RPC result for @p cmd with @p n strings; 0 when it doesn't fit (data over 255). */
size_t owlink_improv_result(uint8_t *out, size_t cap, uint8_t cmd, const char *const *strings,
                            size_t n);

/** An RSSI as a scan result writes it: at least 3 characters ("-09", "-50", "-100"). */
void owlink_improv_rssi(char out[8], int16_t rssi);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_IMPROV_H */
