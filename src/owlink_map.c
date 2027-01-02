/**
 * @file owlink_map.c
 * @brief The ports' rules as pure functions (see owlink_map.h and the mapping table
 *        in README.md).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>
#include "owlink_map.h"

static void map_set(owlink_link_status_t *out, owlink_link_t link,
                    owlink_reason_t reason, int32_t raw)
{
  out->link = link;
  out->reason = reason;
  out->raw = raw;
}

/* Copy at most OWLINK_SSID_MAX_LEN bytes of @p ssid into @p out; returns how many. */
static size_t map_copy_ssid(char *out, const char *ssid)
{
  size_t n = 0U;

  while ((n < OWLINK_SSID_MAX_LEN) && (ssid[n] != '\0'))
  {
    out[n] = ssid[n];
    n++;
  }

  return n;
}

/*---------------------------------------------------------------------------------------
 * ESP-IDF (ESP-IDF and Arduino ESP32 ports)
 *-------------------------------------------------------------------------------------*/

void owlink_map_esp_reason(uint32_t reason, owlink_link_status_t *out)
{
  owlink_link_t link = OWLINK_LINK_FAILED;
  owlink_reason_t mapped;

  switch (reason)
  {
  case OWLINK_ESP_REASON_ASSOC_LEAVE:
    /* Our own leave or restart: not a failure. */
    link = OWLINK_LINK_DOWN;
    mapped = OWLINK_REASON_NONE;
    break;
  case OWLINK_ESP_REASON_AUTH_FAIL:
  case OWLINK_ESP_REASON_CONNECTION_FAIL:
  case OWLINK_ESP_REASON_4WAY_HANDSHAKE_TIMEOUT:
  case OWLINK_ESP_REASON_HANDSHAKE_TIMEOUT:
    mapped = OWLINK_REASON_AUTH_FAILED;
    break;
  case OWLINK_ESP_REASON_NO_AP_FOUND:
  case OWLINK_ESP_REASON_NO_AP_FOUND_W_COMPATIBLE_SEC:
  case OWLINK_ESP_REASON_NO_AP_FOUND_IN_AUTHMODE:
  case OWLINK_ESP_REASON_NO_AP_FOUND_IN_RSSI:
    mapped = OWLINK_REASON_AP_NOT_FOUND;
    break;
  case OWLINK_ESP_REASON_ASSOC_FAIL:
    mapped = OWLINK_REASON_ASSOC_FAILED;
    break;
  default:
    /* 200 (beacon timeout) and every reason not listed. */
    mapped = OWLINK_REASON_LINK_LOST;
    break;
  }

  map_set(out, link, mapped, (int32_t)reason);
}

void owlink_esp_record_init(owlink_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
  rec->ssid_len = 0U;
  rec->leaving = false;
}

/* An event about the port's latest join: one that names that SSID, or that has no usable
 * SSID (none, or longer than an SSID can be), so a real failure is never dropped for it. */
static bool esp_is_about_join(const owlink_esp_record_t *rec, const uint8_t *ssid,
                              size_t ssid_len)
{
  return (ssid == NULL) || (ssid_len == 0U) || (ssid_len > OWLINK_SSID_MAX_LEN) ||
         ((ssid_len == (size_t)rec->ssid_len) && (memcmp(ssid, rec->ssid, ssid_len) == 0));
}

void owlink_esp_on_start(owlink_esp_record_t *rec)
{
  rec->started = true;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
  rec->leaving = false;
}

void owlink_esp_on_stop(owlink_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->leaving = false;
}

void owlink_esp_on_connected(owlink_esp_record_t *rec, const uint8_t *ssid,
                             size_t ssid_len)
{
  if (rec->started && esp_is_about_join(rec, ssid, ssid_len))
  {
    rec->associated = true;
  }
}

void owlink_esp_on_disconnected(owlink_esp_record_t *rec, const uint8_t *ssid,
                                size_t ssid_len, uint32_t reason)
{
  /* Any DISCONNECTED ends a pending leave(): the association it left is gone. */
  rec->leaving = false;
  if (rec->started && esp_is_about_join(rec, ssid, ssid_len))
  {
    rec->associated = false;
    if (reason != OWLINK_ESP_REASON_ASSOC_LEAVE)
    {
      rec->failure_kept = true;
      rec->reason = reason;
    }
  }
}

void owlink_esp_mark_off(owlink_esp_record_t *rec)
{
  rec->started = false;
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
  rec->leaving = false;
}

void owlink_esp_on_join(owlink_esp_record_t *rec, const char *ssid)
{
  char copy[OWLINK_SSID_MAX_LEN];
  size_t n = map_copy_ssid(copy, ssid);

  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
  rec->leaving = false; /* the join supersedes a leave still pending */
  (void)memcpy(rec->ssid, copy, n);
  rec->ssid_len = (uint8_t)n;
}

void owlink_esp_on_leave(owlink_esp_record_t *rec)
{
  /* Keep waiting for the driver's DISCONNECTED if leave() is called again before it. */
  rec->leaving = rec->started && (rec->leaving || rec->associated);
  rec->associated = false;
  rec->failure_kept = false;
  rec->reason = 0U;
  rec->ssid_len = 0U;
}

bool owlink_esp_leave_pending(const owlink_esp_record_t *rec)
{
  return rec->leaving;
}

void owlink_esp_link(const owlink_esp_record_t *rec, bool has_address,
                     owlink_link_status_t *out)
{
  if (!rec->started)
  {
    map_set(out, OWLINK_LINK_OFF, OWLINK_REASON_NONE, 0);
  }
  else if (rec->leaving)
  {
    /* Our leave()'s DISCONNECTED hasn't come: the manager holds the next join. */
    map_set(out, OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, 0);
  }
  else if (rec->failure_kept)
  {
    owlink_map_esp_reason(rec->reason, out);
  }
  else if (rec->associated)
  {
    map_set(out, has_address ? OWLINK_LINK_UP : OWLINK_LINK_NO_IP,
            OWLINK_REASON_NONE, 0);
  }
  else
  {
    map_set(out, OWLINK_LINK_DOWN, OWLINK_REASON_NONE, 0);
  }
}

/*---------------------------------------------------------------------------------------
 * cyw43 (Pico SDK and arduino-pico ports)
 *-------------------------------------------------------------------------------------*/

void owlink_cyw43_arm(owlink_cyw43_join_t *join)
{
  join->armed = true;
  join->leaving = false; /* the join supersedes a leave still pending */
}

void owlink_cyw43_disarm(owlink_cyw43_join_t *join)
{
  join->armed = false;
  join->leaving = false;
}

void owlink_cyw43_leave(owlink_cyw43_join_t *join, bool associated)
{
  join->armed = false;
  join->leaving = join->leaving || associated;
}

bool owlink_cyw43_counts_up(const owlink_cyw43_join_t *join, int32_t code,
                            bool dhcp_running, bool dhcp_bound)
{
  return !join->leaving && (code == OWLINK_CYW43_LINK_UP) && (!dhcp_running || dhcp_bound);
}

void owlink_cyw43_link(owlink_cyw43_join_t *join, int32_t code, bool dhcp_running,
                       bool dhcp_bound, owlink_link_status_t *out)
{
  if (join->leaving && (code == OWLINK_CYW43_LINK_DOWN))
  {
    join->leaving = false; /* the disassociation is handled */
  }

  if (join->leaving)
  {
    /* The left association's state: its disassociation event hasn't been handled yet. */
    map_set(out, OWLINK_LINK_LEAVING, OWLINK_REASON_NONE, code);
  }
  else
  {
    switch (code)
    {
    case OWLINK_CYW43_LINK_UP:
      if (owlink_cyw43_counts_up(join, code, dhcp_running, dhcp_bound))
      {
        /* The address counts: DHCP has bound it (or DHCP is off). */
        join->armed = false;
        map_set(out, OWLINK_LINK_UP, OWLINK_REASON_NONE, code);
      }
      else
      {
        /* The address held from before, until DHCP confirms it: NO_IP, still armed. */
        map_set(out, OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, code);
      }
      break;
    case OWLINK_CYW43_LINK_NOIP:
      map_set(out, OWLINK_LINK_NO_IP, OWLINK_REASON_NONE, code);
      break;
    case OWLINK_CYW43_LINK_JOIN:
      map_set(out, OWLINK_LINK_JOINING, OWLINK_REASON_NONE, code);
      break;
    case OWLINK_CYW43_LINK_BADAUTH:
      map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_AUTH_FAILED, code);
      break;
    case OWLINK_CYW43_LINK_NONET:
      map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, code);
      break;
    case OWLINK_CYW43_LINK_FAIL:
      map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_ASSOC_FAILED, code);
      break;
    default:
      /* DOWN, and codes outside -3..3. During the port's own join, the attempt ended
       * without leaving a code. */
      if (join->armed)
      {
        map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_CONNECT_FAILED, code);
      }
      else
      {
        map_set(out, OWLINK_LINK_DOWN, OWLINK_REASON_NONE, code);
      }
      break;
    }
  }
}

/*---------------------------------------------------------------------------------------
 * UNO R4 (WiFiS3; the bridge firmware's status)
 *-------------------------------------------------------------------------------------*/

void owlink_wl_link(int32_t status, bool has_address, owlink_link_status_t *out)
{
  switch (status)
  {
  case OWLINK_WL_CONNECTED:
    /* The bridge firmware sets it on association, not on getting an address. */
    map_set(out, has_address ? OWLINK_LINK_UP : OWLINK_LINK_NO_IP,
            OWLINK_REASON_NONE, status);
    break;
  case OWLINK_WL_NO_SSID_AVAIL:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_AP_NOT_FOUND, status);
    break;
  case OWLINK_WL_CONNECT_FAILED:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_CONNECT_FAILED, status);
    break;
  case OWLINK_WL_CONNECTION_LOST:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_LINK_LOST, status);
    break;
  case OWLINK_WL_NO_MODULE:
    map_set(out, OWLINK_LINK_FAILED, OWLINK_REASON_DRIVER_ERROR, status);
    break;
  default:
    /* 0 (idle, also after any disconnect and when the module doesn't answer), 6, a scan
     * result and the access-point states. */
    map_set(out, OWLINK_LINK_DOWN, OWLINK_REASON_NONE, status);
    break;
  }
}

/*---------------------------------------------------------------------------------------
 * Scans (the ports' buffers)
 *-------------------------------------------------------------------------------------*/

void owlink_scan_set_ssid(owlink_scan_entry_t *entry, const uint8_t *ssid, size_t len)
{
  size_t n = (len > OWLINK_SSID_MAX_LEN) ? OWLINK_SSID_MAX_LEN : len;

  (void)memcpy(entry->ssid, ssid, n);
  entry->ssid[n] = '\0';
}

void owlink_scan_keep(owlink_scan_entry_t *entries, uint16_t cap, uint16_t *count,
                      const owlink_scan_entry_t *entry)
{
  uint16_t i;
  uint16_t weakest = 0U;
  bool known = false; /* the same access point is already kept */
  bool place = false;
  uint16_t slot = 0U;

  for (i = 0U; (i < *count) && !known; i++)
  {
    if (memcmp(entries[i].bssid, entry->bssid, sizeof(entry->bssid)) == 0)
    {
      /* The same access point again: the stronger reading stays. */
      known = true;
      place = entry->rssi_dbm > entries[i].rssi_dbm;
      slot = i;
    }
    else if (entries[i].rssi_dbm < entries[weakest].rssi_dbm)
    {
      weakest = i;
    }
    else
    {
      /* Not weaker. */
    }
  }
  if (known)
  {
    /* Decided above. */
  }
  else if (*count < cap)
  {
    place = true;
    slot = *count;
    (*count)++;
  }
  else if ((cap > 0U) && (entry->rssi_dbm > entries[weakest].rssi_dbm))
  {
    place = true;
    slot = weakest;
  }
  else
  {
    /* Full, and not stronger than the weakest kept. */
  }
  if (place)
  {
    entries[slot] = *entry;
  }
}

bool owlink_cyw43_scan_may_start(bool active, uint32_t started_ms, uint32_t now_ms,
                                 uint32_t stale_ms)
{
  return !active || ((uint32_t)(now_ms - started_ms) >= stale_ms);
}

/* A little-endian 32-bit word at @p p. */
static uint32_t cyw43_le32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint8_t owlink_cyw43_record_ctl_ch(const uint8_t *result)
{
  /* The driver's record (cyw43_ll.c, cyw43_ll_wifi_parse_scan_result()): a 12-byte escan header,
   * then the BSS record: its version at 12, its length (counted from 12) at 16, ctl_ch at 12+88. */
  uint8_t ctl = 0U;

  if ((result != NULL) && (cyw43_le32(&result[12]) == 109U) && (cyw43_le32(&result[16]) >= 89U))
  {
    ctl = result[100];
  }

  return ctl;
}

uint8_t owlink_cyw43_scan_channel(uint8_t chanspec_ch, uint8_t ctl_ch)
{
  uint8_t ch = chanspec_ch;

  if ((chanspec_ch >= 1U) && (chanspec_ch <= 14U) && (ctl_ch >= 1U) && (ctl_ch <= 14U) &&
      ((ctl_ch == chanspec_ch) || ((ctl_ch + 2U) == chanspec_ch) ||
       (ctl_ch == (chanspec_ch + 2U))))
  {
    ch = ctl_ch;
  }

  return ch;
}

/* The echo's payload: fixed, so the C and Python tests share their vectors. */
static const uint8_t icmp_payload[OWLINK_ICMP_ECHO_SIZE - 8U] = {
  (uint8_t)'O', (uint8_t)'W', (uint8_t)'L', (uint8_t)'p',
  (uint8_t)'r', (uint8_t)'o', (uint8_t)'b', (uint8_t)'e'};

/* The Internet checksum of @p len bytes (RFC 1071), as it goes in the header. */
static uint16_t icmp_checksum(const uint8_t *data, size_t len)
{
  uint32_t sum = 0U;
  size_t i;

  for (i = 0U; (i + 1U) < len; i += 2U)
  {
    sum += ((uint32_t)data[i] << 8U) | (uint32_t)data[i + 1U];
  }
  if ((len & 1U) != 0U)
  {
    sum += (uint32_t)data[len - 1U] << 8U;
  }
  while ((sum >> 16U) != 0U)
  {
    sum = (sum & 0xFFFFU) + (sum >> 16U);
  }

  return (uint16_t)(~sum & 0xFFFFU);
}

void owlink_icmp_echo_build(uint8_t out[OWLINK_ICMP_ECHO_SIZE], uint16_t id, uint16_t seq)
{
  uint16_t sum;

  out[0] = 8U; /* echo request, code 0 */
  out[1] = 0U;
  out[2] = 0U;
  out[3] = 0U;
  out[4] = (uint8_t)(id >> 8U);
  out[5] = (uint8_t)(id & 0xFFU);
  out[6] = (uint8_t)(seq >> 8U);
  out[7] = (uint8_t)(seq & 0xFFU);
  (void)memcpy(&out[8], icmp_payload, sizeof(icmp_payload));
  sum = icmp_checksum(out, OWLINK_ICMP_ECHO_SIZE);
  out[2] = (uint8_t)(sum >> 8U);
  out[3] = (uint8_t)(sum & 0xFFU);
}

bool owlink_icmp_echo_match(const uint8_t *packet, size_t len, uint16_t id, uint16_t seq)
{
  bool match = false;

  /* IPv4, protocol 1 (ICMP), then the echo after a header of IHL words. */
  if ((len >= 20U) && (((uint32_t)packet[0] >> 4U) == 4U) && (packet[9] == 1U))
  {
    size_t ihl = (size_t)((uint32_t)packet[0] & 0x0FU) * 4U;

    if ((ihl >= 20U) && (len >= (ihl + 8U)))
    {
      const uint8_t *icmp = &packet[ihl];

      match = (icmp[0] == 0U) && (icmp[4] == (uint8_t)(id >> 8U)) &&
              (icmp[5] == (uint8_t)(id & 0xFFU)) && (icmp[6] == (uint8_t)(seq >> 8U)) &&
              (icmp[7] == (uint8_t)(seq & 0xFFU));
    }
  }

  return match;
}

bool owlink_bssid_set(const uint8_t bssid[6])
{
  uint8_t any = 0U;
  uint8_t i;

  for (i = 0U; i < 6U; i++)
  {
    any |= bssid[i];
  }

  return any != 0U;
}

/* A decimal number of 1 to 5 digits at text[*pos] into *value, *pos moved past it. */
static bool fw_number(const char *text, size_t *pos, uint32_t *value)
{
  size_t digits = 0U;

  *value = 0U;
  while ((text[*pos] >= '0') && (text[*pos] <= '9'))
  {
    if (digits < 5U)
    {
      *value = (*value * 10U) + (uint32_t)(text[*pos] - '0');
    }
    digits++;
    (*pos)++;
  }

  return (digits > 0U) && (digits <= 5U);
}

owlink_unor4_fw_t owlink_unor4_fw_has_ping(const char *version)
{
  owlink_unor4_fw_t fw = OWLINK_UNOR4_FW_UNKNOWN;
  size_t pos = 0U;
  uint32_t major = 0U;
  uint32_t minor = 0U;
  uint32_t patch = 0U;
  bool ok = (version != NULL) && fw_number(version, &pos, &major) && (version[pos] == '.');

  if (ok)
  {
    pos++;
    ok = fw_number(version, &pos, &minor);
  }
  if (ok && (version[pos] == '.'))
  {
    pos++;
    ok = fw_number(version, &pos, &patch);
  }
  while (ok && ((version[pos] == ' ') || (version[pos] == '\r') || (version[pos] == '\n')))
  {
    pos++;
  }
  if (ok && (version[pos] == '\0'))
  {
    /* +PING came with 0.5.0. */
    fw = ((major > 0U) || (minor >= 5U)) ? OWLINK_UNOR4_FW_PING : OWLINK_UNOR4_FW_NO_PING;
  }

  return fw;
}

bool owlink_unor4_ping_ok(int32_t result)
{
  return result >= 0;
}

/*---------------------------------------------------------------------------------------
 * The internet probe: the DNS and HTTP bytes every port's probe uses, and the core's checks
 *-------------------------------------------------------------------------------------*/

static bool inet_is_digit(char c)
{
  return (c >= '0') && (c <= '9');
}

static bool inet_is_alnum(char c)
{
  return inet_is_digit(c) || ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'));
}

static char inet_lower(char c)
{
  return ((c >= 'A') && (c <= 'Z')) ? (char)((c - 'A') + 'a') : c;
}

/* A host name: 1 to 253 bytes, labels of 1 to 63 letters, digits and '-' (not first or last),
 * joined by '.'. */
static bool inet_name_valid(const char *name)
{
  size_t n = 0U;
  size_t label = 0U;
  char prev = '.';
  bool ok = true;

  while (ok && (name[n] != '\0'))
  {
    char c = name[n];

    if (c == '.')
    {
      ok = (label > 0U) && (prev != '-');
      label = 0U;
    }
    else if (inet_is_alnum(c) || (c == '-'))
    {
      ok = ((c != '-') || (label > 0U)) && (label < 63U);
      label++;
    }
    else
    {
      ok = false;
    }
    prev = c;
    n++;
    ok = ok && (n <= 253U);
  }

  return ok && (label > 0U) && (prev != '-');
}

bool owlink_inet_ipv4_parse(const char *text, uint8_t addr[4])
{
  uint8_t value[4] = {0U, 0U, 0U, 0U};
  size_t pos = 0U;
  uint8_t part = 0U;
  bool ok = (text != NULL);

  while (ok && (part < 4U))
  {
    uint32_t v = 0U;
    size_t digits = 0U;

    while (inet_is_digit(text[pos]) && (digits < 4U))
    {
      v = (v * 10U) + (uint32_t)(text[pos] - '0');
      digits++;
      pos++;
    }
    /* 1 to 3 digits up to 255, no leading zero ("0" itself is fine). */
    ok = (digits >= 1U) && (digits <= 3U) && (v <= 255U) &&
         ((digits == 1U) || (text[pos - digits] != '0'));
    if (ok)
    {
      value[part] = (uint8_t)v;
      part++;
      ok = (text[pos] == ((part < 4U) ? '.' : '\0'));
      pos++;
    }
  }
  if (ok && (addr != NULL))
  {
    (void)memcpy(addr, value, sizeof(value));
  }

  return ok;
}

bool owlink_inet_host_valid(const char *host, uint8_t kind)
{
  bool valid = false;

  if (host != NULL)
  {
    if (owlink_inet_ipv4_parse(host, NULL))
    {
      valid = (kind == (uint8_t)OWLINK_INET_HTTP); /* a DNS probe resolves a name */
    }
    else
    {
      valid = inet_name_valid(host);
    }
  }

  return valid;
}

bool owlink_inet_path_valid(const char *path)
{
  size_t n = 0U;
  bool ok = (path != NULL) && (path[0] == '/');

  while (ok && (path[n] != '\0'))
  {
    uint8_t c = (uint8_t)path[n];

    ok = (c >= 0x21U) && (c <= 0x7EU) && (c != (uint8_t)'#');
    n++;
    ok = ok && (n <= OWLINK_INET_PATH_MAX);
  }

  return ok;
}

size_t owlink_dns_query_build(uint8_t *out, size_t size, uint16_t id, const char *name)
{
  size_t len = 0U;

  if ((out != NULL) && (name != NULL) && inet_name_valid(name) &&
      ((12U + strlen(name) + 2U + 4U) <= size))
  {
    size_t n = strlen(name);
    size_t pos = 12U;
    size_t start = 0U;
    size_t i;

    (void)memset(out, 0, 12U);
    out[0] = (uint8_t)(id >> 8U);
    out[1] = (uint8_t)(id & 0xFFU);
    out[2] = 0x01U; /* RD: recursion desired */
    out[5] = 1U;    /* one question */
    for (i = 0U; i <= n; i++)
    {
      if ((name[i] == '.') || (name[i] == '\0'))
      {
        size_t label = i - start;

        out[pos] = (uint8_t)label;
        pos++;
        (void)memcpy(&out[pos], &name[start], label);
        pos += label;
        start = i + 1U;
      }
    }
    out[pos] = 0U; /* the root */
    out[pos + 1U] = 0U;
    out[pos + 2U] = 1U; /* type A */
    out[pos + 3U] = 0U;
    out[pos + 4U] = 1U; /* class IN */
    len = pos + 5U;
  }

  return len;
}

/* Skip a name at packet[*pos]: labels ended by a zero byte or a pointer (not followed); false
 * when it runs past @p len or uses a reserved label type. */
static bool dns_skip_name(const uint8_t *packet, size_t len, size_t *pos)
{
  bool ok = true;
  bool more = true;

  while (ok && more)
  {
    if (*pos >= len)
    {
      ok = false;
    }
    else if (packet[*pos] == 0U)
    {
      *pos += 1U;
      more = false;
    }
    else if ((packet[*pos] & 0xC0U) == 0xC0U)
    {
      ok = (*pos + 2U) <= len;
      *pos += 2U;
      more = false;
    }
    else if ((packet[*pos] & 0xC0U) != 0U)
    {
      ok = false;
    }
    else
    {
      *pos += 1U + (size_t)packet[*pos];
    }
  }

  return ok;
}

/* Whether the question at packet[*pos] is @p name's A record in class IN (case ignored), *pos
 * moved past it. A pointer can't be our question: nothing comes before it to point at. */
static bool dns_question_is(const uint8_t *packet, size_t len, size_t *pos, const char *name)
{
  size_t i = 0U;
  bool ok = true;
  bool more = true;

  while (ok && more)
  {
    size_t label = (*pos < len) ? (size_t)packet[*pos] : 64U;

    if (label == 0U)
    {
      *pos += 1U;
      more = false;
      ok = (name[i] == '\0');
    }
    else if ((label > 63U) || ((*pos + 1U + label) > len))
    {
      ok = false;
    }
    else
    {
      size_t k;

      if (i != 0U)
      {
        ok = (name[i] == '.');
        i++;
      }
      for (k = 0U; ok && (k < label); k++)
      {
        ok = (name[i] != '\0') && (inet_lower(name[i]) == inet_lower((char)packet[*pos + 1U + k]));
        i++;
      }
      *pos += 1U + label;
    }
  }
  if (ok)
  {
    ok = ((*pos + 4U) <= len) && (packet[*pos] == 0U) && (packet[*pos + 1U] == 1U) &&
         (packet[*pos + 2U] == 0U) && (packet[*pos + 3U] == 1U);
    *pos += 4U;
  }

  return ok;
}

owlink_dns_parse_t owlink_dns_answer_parse(const uint8_t *packet, size_t len, uint16_t id,
                                           const char *name, owlink_dns_answer_t *out)
{
  owlink_dns_parse_t result = OWLINK_DNS_FOREIGN;
  size_t pos = 12U;

  (void)memset(out, 0, sizeof(*out));
  /* Our id, QR set (a response), one question, and it is ours. */
  if ((len >= 12U) && (packet[0] == (uint8_t)(id >> 8U)) && (packet[1] == (uint8_t)(id & 0xFFU)) &&
      ((packet[2] & 0x80U) != 0U) && (packet[4] == 0U) && (packet[5] == 1U) &&
      dns_question_is(packet, len, &pos, name))
  {
    uint32_t count = ((uint32_t)packet[6] << 8U) | (uint32_t)packet[7];

    out->rcode = (uint8_t)(packet[3] & 0x0FU);
    result = OWLINK_DNS_ANSWER;
    /* With no error, the answers up to the first A record (CNAMEs before it skipped). */
    while ((out->rcode == 0U) && (result == OWLINK_DNS_ANSWER) && !out->has_addr && (count > 0U))
    {
      if (!dns_skip_name(packet, len, &pos) || ((pos + 10U) > len))
      {
        result = OWLINK_DNS_MALFORMED;
      }
      else
      {
        uint32_t type = ((uint32_t)packet[pos] << 8U) | (uint32_t)packet[pos + 1U];
        uint32_t cls = ((uint32_t)packet[pos + 2U] << 8U) | (uint32_t)packet[pos + 3U];
        size_t rdlength = ((size_t)packet[pos + 8U] << 8U) | (size_t)packet[pos + 9U];

        pos += 10U;
        if ((pos + rdlength) > len)
        {
          result = OWLINK_DNS_MALFORMED;
        }
        else
        {
          if ((type == 1U) && (cls == 1U) && (rdlength == 4U))
          {
            (void)memcpy(out->addr, &packet[pos], 4U);
            out->has_addr = true;
          }
          pos += rdlength;
        }
      }
      count--;
    }
  }

  return result;
}

/* Append @p text to @p out at *pos: false when it doesn't fit in @p size. */
static bool http_put(char *out, size_t size, size_t *pos, const char *text)
{
  size_t n = strlen(text);
  bool fits = (n <= size) && (*pos <= (size - n));

  if (fits)
  {
    (void)memcpy(&out[*pos], text, n);
    *pos += n;
  }

  return fits;
}

size_t owlink_http_request_build(char *out, size_t size, const char *host, uint16_t port,
                                 const char *path)
{
  char port_text[7]; /* ":65535" */
  size_t pos = 0U;
  bool ok = (out != NULL) && (host != NULL) && (path != NULL);

  port_text[0] = '\0';
  if (port != 80U)
  {
    char digits[5];
    size_t nd = 0U;
    size_t k = 1U;
    uint32_t v = port;

    do
    {
      digits[nd] = (char)('0' + (v % 10U));
      nd++;
      v /= 10U;
    } while (v != 0U);
    port_text[0] = ':';
    while (nd > 0U)
    {
      nd--;
      port_text[k] = digits[nd];
      k++;
    }
    port_text[k] = '\0';
  }
  ok = ok && http_put(out, size, &pos, "GET ") && http_put(out, size, &pos, path) &&
       http_put(out, size, &pos, " HTTP/1.1\r\nHost: ") && http_put(out, size, &pos, host) &&
       http_put(out, size, &pos, port_text) &&
       http_put(out, size, &pos, "\r\nConnection: close\r\nUser-Agent: OpenWiFiLink\r\n\r\n");

  return ok ? pos : 0U;
}

/* Byte @p i of a status line "HTTP/1.x NNN" and the space or CR after it: as expected. */
static bool http_status_byte(size_t i, uint8_t b)
{
  static const char prefix[] = "HTTP/1.";
  bool ok;

  if (i < 7U)
  {
    ok = (b == (uint8_t)prefix[i]);
  }
  else if (i == 8U)
  {
    ok = (b == (uint8_t)' ');
  }
  else if (i == 12U)
  {
    ok = (b == (uint8_t)' ') || (b == (uint8_t)'\r');
  }
  else
  {
    ok = (b >= (uint8_t)'0') && (b <= (uint8_t)'9'); /* the minor version, the code */
  }

  return ok;
}

bool owlink_http_status_parse(const uint8_t *data, size_t len, int32_t *status)
{
  size_t i;
  bool decided = false;

  for (i = 0U; !decided && (i < len) && (i < 13U); i++)
  {
    if (!http_status_byte(i, data[i]))
    {
      decided = true;
      *status = OWLINK_INET_BAD_RESPONSE;
    }
  }
  if (!decided && (len >= 13U))
  {
    int32_t code = ((int32_t)(data[9] - (uint8_t)'0') * 100) +
                   ((int32_t)(data[10] - (uint8_t)'0') * 10) + (int32_t)(data[11] - (uint8_t)'0');

    decided = true;
    *status = ((code >= 100) && (code <= 599)) ? code : OWLINK_INET_BAD_RESPONSE;
  }

  return decided;
}
