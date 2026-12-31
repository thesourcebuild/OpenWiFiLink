/**
 * @file owlink_improv.c
 * @brief The Improv Wi-Fi serial protocol's packets: the parser and the framed packets out.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/owlink_improv.h"

#include <string.h>

#define OWLINK_IMPROV_HEADER 9U /* "IMPROV", version, type, length */
#define OWLINK_IMPROV_VERSION 1U

static const uint8_t owlink_improv_magic[6] = {(uint8_t)'I', (uint8_t)'M', (uint8_t)'P',
                                               (uint8_t)'R', (uint8_t)'O', (uint8_t)'V'};

void owlink_improv_reset(owlink_improv_parser_t *p)
{
  p->len = 0U;
  p->done = false;
}

bool owlink_improv_partial(const owlink_improv_parser_t *p)
{
  return !p->done && (p->len > 0U);
}

/* Whether @p byte can be the parser's next byte at position @p at. */
static bool owlink_improv_fits(const owlink_improv_parser_t *p, uint16_t at, uint8_t byte)
{
  bool fits = true;

  if (at < 6U)
  {
    fits = (byte == owlink_improv_magic[at]);
  }
  else if (at == 6U)
  {
    fits = (byte == OWLINK_IMPROV_VERSION);
  }
  else if (at == 7U)
  {
    fits = (byte >= OWLINK_IMPROV_TYPE_STATE) && (byte <= OWLINK_IMPROV_TYPE_RESULT);
  }
  else
  {
    /* The length, the data and the checksum take any byte. */
    (void)p;
  }

  return fits;
}

uint8_t owlink_improv_feed(owlink_improv_parser_t *p, uint8_t byte)
{
  uint8_t outcome = OWLINK_IMPROV_IN_MORE;

  if (p->done)
  {
    owlink_improv_reset(p);
  }
  if (owlink_improv_fits(p, p->len, byte))
  {
    p->buf[p->len] = byte;
    p->len++;
    if ((p->len > OWLINK_IMPROV_HEADER) &&
        (p->len == (uint16_t)(OWLINK_IMPROV_HEADER + (uint16_t)p->buf[8] + 1U)))
    {
      uint8_t sum = 0U;
      uint16_t i;

      for (i = 0U; i < (uint16_t)(p->len - 1U); i++)
      {
        sum = (uint8_t)(sum + p->buf[i]);
      }
      p->done = true;
      outcome = (sum == p->buf[p->len - 1U]) ? OWLINK_IMPROV_IN_PACKET : OWLINK_IMPROV_IN_BAD;
    }
  }
  else
  {
    /* Not a packet's next byte: start over, with this byte when it can begin one. */
    p->len = 0U;
    if (byte == owlink_improv_magic[0])
    {
      p->buf[0] = byte;
      p->len = 1U;
    }
  }

  return outcome;
}

uint8_t owlink_improv_type(const owlink_improv_parser_t *p)
{
  return p->buf[7];
}

bool owlink_improv_rpc(const owlink_improv_parser_t *p, uint8_t *cmd, const uint8_t **data,
                       uint8_t *len)
{
  uint8_t total = p->buf[8];
  bool ok = p->done && (p->buf[7] == OWLINK_IMPROV_TYPE_RPC) && (total >= 2U) &&
            (p->buf[OWLINK_IMPROV_HEADER + 1U] == (uint8_t)(total - 2U));

  if (ok)
  {
    *cmd = p->buf[OWLINK_IMPROV_HEADER];
    *data = &p->buf[OWLINK_IMPROV_HEADER + 2U];
    *len = (uint8_t)(total - 2U);
  }

  return ok;
}

bool owlink_improv_wifi(const uint8_t *data, uint8_t len, char ssid[33], char password[65])
{
  bool ok = (len >= 1U);
  uint8_t ssid_len = 0U;
  uint8_t pass_len = 0U;

  if (ok)
  {
    ssid_len = data[0];
    ok = (ssid_len <= 32U) && ((uint16_t)ssid_len + 2U <= (uint16_t)len);
  }
  if (ok)
  {
    pass_len = data[1U + ssid_len];
    ok = (pass_len <= 64U) && ((uint16_t)ssid_len + (uint16_t)pass_len + 2U == (uint16_t)len);
  }
  /* No NUL inside either: it would cut the text short. */
  ok = ok && (memchr(&data[1], 0, ssid_len) == NULL) &&
       (memchr(&data[2U + ssid_len], 0, pass_len) == NULL);
  if (ok)
  {
    (void)memcpy(ssid, &data[1], ssid_len);
    ssid[ssid_len] = '\0';
    (void)memcpy(password, &data[2U + ssid_len], pass_len);
    password[pass_len] = '\0';
  }

  return ok;
}

size_t owlink_improv_frame(uint8_t *out, size_t cap, uint8_t type, const uint8_t *data,
                           uint8_t len)
{
  size_t size = (size_t)OWLINK_IMPROV_HEADER + (size_t)len + 3U; /* checksum and two newlines */
  size_t result = 0U;

  if (size <= cap)
  {
    uint8_t sum = 0U;
    size_t i;

    out[0] = (uint8_t)'\n';
    (void)memcpy(&out[1], owlink_improv_magic, sizeof(owlink_improv_magic));
    out[7] = OWLINK_IMPROV_VERSION;
    out[8] = type;
    out[9] = len;
    if (len > 0U)
    {
      (void)memcpy(&out[10], data, len);
    }
    for (i = 1U; i < (10U + (size_t)len); i++)
    {
      sum = (uint8_t)(sum + out[i]);
    }
    out[10U + (size_t)len] = sum;
    out[11U + (size_t)len] = (uint8_t)'\n';
    result = size;
  }

  return result;
}

size_t owlink_improv_result(uint8_t *out, size_t cap, uint8_t cmd, const char *const *strings,
                            size_t n)
{
  uint8_t data[255];
  size_t at = 2U;
  size_t i = 0U;
  bool ok = true;
  size_t result = 0U;

  while (ok && (i < n))
  {
    size_t len = strlen(strings[i]);

    ok = (len <= 255U) && ((at + 1U + len) <= sizeof(data));
    if (ok)
    {
      data[at] = (uint8_t)len;
      (void)memcpy(&data[at + 1U], strings[i], len);
      at += 1U + len;
    }
    i++;
  }
  if (ok)
  {
    data[0] = cmd;
    data[1] = (uint8_t)(at - 2U);
    result = owlink_improv_frame(out, cap, OWLINK_IMPROV_TYPE_RESULT, data, (uint8_t)at);
  }

  return result;
}

void owlink_improv_rssi(char out[8], int16_t rssi)
{
  int32_t v = rssi;
  uint32_t mag = (uint32_t)((v < 0) ? -v : v);
  size_t at = 0U;
  char digits[5];
  size_t n = 0U;

  if (v < 0)
  {
    out[at] = '-';
    at++;
  }
  do
  {
    digits[n] = (char)('0' + (int)(mag % 10U));
    n++;
    mag /= 10U;
  } while ((mag > 0U) && (n < sizeof(digits)));
  /* At least 3 characters in all: "-09", "005". */
  while ((at + n) < 3U)
  {
    out[at] = '0';
    at++;
  }
  while (n > 0U)
  {
    n--;
    out[at] = digits[n];
    at++;
  }
  out[at] = '\0';
}
