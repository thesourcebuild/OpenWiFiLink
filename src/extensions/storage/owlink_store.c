/**
 * @file owlink_store.c
 * @brief The store: the record's layout and checks, the two slots, open, save and erase.
 *
 * docs/storage.md describes the record, the slot rules and the power-cut cases.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/storage/owlink_store.h"

#include <stddef.h>
#include <string.h>

/* The record is written raw: every supported chip is little-endian. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "owlink_store: the record's layout needs a little-endian target"
#endif
#endif

#define OWLINK_STORE_VERSION 1U
#define OWLINK_STORE_HEADER_SIZE 16U
#define OWLINK_STORE_BODY_LEN 1800U      /* the body: the shortest a reader accepts */
#define OWLINK_STORE_CHUNK 32U           /* the read-back's and the tail's chunk */
#define OWLINK_STORE_FLAG_CONFIG 0x01U   /* body flags */
#define OWLINK_STORE_FLAG_HOST 0x02U
#define OWLINK_STORE_FLAG_PATH 0x04U
#define OWLINK_STORE_NET_PASSWORD 0x01U  /* network flags */

/* C99 has no _Static_assert: a negative array size stops the build. */
#define OWLINK_STORE_CHECK(name, cond) typedef char owlink_store_check_##name[(cond) ? 1 : -1]

OWLINK_STORE_CHECK(header, sizeof(owlink_store_header_t) == OWLINK_STORE_HEADER_SIZE);
OWLINK_STORE_CHECK(net, sizeof(owlink_store_net_t) == 105U);
OWLINK_STORE_CHECK(body, sizeof(owlink_store_body_t) == OWLINK_STORE_BODY_LEN);
OWLINK_STORE_CHECK(record, sizeof(owlink_store_record_t) == OWLINK_STORE_RECORD_SIZE);
OWLINK_STORE_CHECK(body_at, offsetof(owlink_store_record_t, body) == OWLINK_STORE_HEADER_SIZE);
OWLINK_STORE_CHECK(h_version, offsetof(owlink_store_header_t, version) == 4U);
OWLINK_STORE_CHECK(h_length, offsetof(owlink_store_header_t, length) == 6U);
OWLINK_STORE_CHECK(h_sequence, offsetof(owlink_store_header_t, sequence) == 8U);
OWLINK_STORE_CHECK(h_crc, offsetof(owlink_store_header_t, crc) == 12U);
OWLINK_STORE_CHECK(n_password, offsetof(owlink_store_net_t, password) == 33U);
OWLINK_STORE_CHECK(n_bssid, offsetof(owlink_store_net_t, bssid) == 98U);
OWLINK_STORE_CHECK(n_flags, offsetof(owlink_store_net_t, flags) == 104U);
OWLINK_STORE_CHECK(poll_period_ms, offsetof(owlink_store_body_t, poll_period_ms) == 0U);
OWLINK_STORE_CHECK(start_timeout_ms, offsetof(owlink_store_body_t, start_timeout_ms) == 4U);
OWLINK_STORE_CHECK(join_timeout_ms, offsetof(owlink_store_body_t, join_timeout_ms) == 8U);
OWLINK_STORE_CHECK(recovery_timeout_ms,
                   offsetof(owlink_store_body_t, recovery_timeout_ms) == 12U);
OWLINK_STORE_CHECK(backoff_base_ms, offsetof(owlink_store_body_t, backoff_base_ms) == 16U);
OWLINK_STORE_CHECK(backoff_max_ms, offsetof(owlink_store_body_t, backoff_max_ms) == 20U);
OWLINK_STORE_CHECK(leave_timeout_ms, offsetof(owlink_store_body_t, leave_timeout_ms) == 24U);
OWLINK_STORE_CHECK(scan_timeout_ms, offsetof(owlink_store_body_t, scan_timeout_ms) == 28U);
OWLINK_STORE_CHECK(health_period_ms, offsetof(owlink_store_body_t, health_period_ms) == 32U);
OWLINK_STORE_CHECK(health_timeout_ms, offsetof(owlink_store_body_t, health_timeout_ms) == 36U);
OWLINK_STORE_CHECK(cooldown_ms, offsetof(owlink_store_body_t, cooldown_ms) == 40U);
OWLINK_STORE_CHECK(roam_check_ms, offsetof(owlink_store_body_t, roam_check_ms) == 44U);
OWLINK_STORE_CHECK(roam_scan_ms, offsetof(owlink_store_body_t, roam_scan_ms) == 48U);
OWLINK_STORE_CHECK(roam_scan_min_ms, offsetof(owlink_store_body_t, roam_scan_min_ms) == 52U);
OWLINK_STORE_CHECK(inet_period_ms, offsetof(owlink_store_body_t, inet_period_ms) == 56U);
OWLINK_STORE_CHECK(inet_timeout_ms, offsetof(owlink_store_body_t, inet_timeout_ms) == 60U);
OWLINK_STORE_CHECK(roam_rssi_dbm, offsetof(owlink_store_body_t, roam_rssi_dbm) == 64U);
OWLINK_STORE_CHECK(inet_port, offsetof(owlink_store_body_t, inet_port) == 66U);
OWLINK_STORE_CHECK(inet_status, offsetof(owlink_store_body_t, inet_status) == 68U);
OWLINK_STORE_CHECK(jitter_pct, offsetof(owlink_store_body_t, jitter_pct) == 70U);
OWLINK_STORE_CHECK(restart_after_failures,
                   offsetof(owlink_store_body_t, restart_after_failures) == 71U);
OWLINK_STORE_CHECK(select, offsetof(owlink_store_body_t, select) == 72U);
OWLINK_STORE_CHECK(prefer_last, offsetof(owlink_store_body_t, prefer_last) == 73U);
OWLINK_STORE_CHECK(health_failures, offsetof(owlink_store_body_t, health_failures) == 74U);
OWLINK_STORE_CHECK(scan_bssid, offsetof(owlink_store_body_t, scan_bssid) == 75U);
OWLINK_STORE_CHECK(cooldown_failures, offsetof(owlink_store_body_t, cooldown_failures) == 76U);
OWLINK_STORE_CHECK(roam_margin_db, offsetof(owlink_store_body_t, roam_margin_db) == 77U);
OWLINK_STORE_CHECK(roam_scope, offsetof(owlink_store_body_t, roam_scope) == 78U);
OWLINK_STORE_CHECK(inet_kind, offsetof(owlink_store_body_t, inet_kind) == 79U);
OWLINK_STORE_CHECK(inet_failures, offsetof(owlink_store_body_t, inet_failures) == 80U);
OWLINK_STORE_CHECK(inet_rejoin, offsetof(owlink_store_body_t, inet_rejoin) == 81U);
OWLINK_STORE_CHECK(health_target, offsetof(owlink_store_body_t, health_target) == 82U);
OWLINK_STORE_CHECK(inet_dns_server, offsetof(owlink_store_body_t, inet_dns_server) == 86U);
OWLINK_STORE_CHECK(flags, offsetof(owlink_store_body_t, flags) == 90U);
OWLINK_STORE_CHECK(count, offsetof(owlink_store_body_t, count) == 91U);
OWLINK_STORE_CHECK(inet_host, offsetof(owlink_store_body_t, inet_host) == 92U);
OWLINK_STORE_CHECK(inet_path, offsetof(owlink_store_body_t, inet_path) == 346U);
OWLINK_STORE_CHECK(net_at, offsetof(owlink_store_body_t, net) == 475U);
OWLINK_STORE_CHECK(reserved, offsetof(owlink_store_body_t, reserved) == 1315U);
OWLINK_STORE_CHECK(values_len, offsetof(owlink_store_body_t, values_len) == 1316U);
OWLINK_STORE_CHECK(reserved2, offsetof(owlink_store_body_t, reserved2) == 1318U);
OWLINK_STORE_CHECK(values, offsetof(owlink_store_body_t, values) == 1320U);

static const uint8_t owlink_store_magic[4] = {(uint8_t)'O', (uint8_t)'W', (uint8_t)'L',
                                              (uint8_t)'S'};

uint32_t owlink_store_crc32(uint32_t crc, const uint8_t *data, size_t len)
{
  uint32_t c = crc ^ 0xFFFFFFFFU;
  size_t i;

  for (i = 0U; i < len; i++)
  {
    uint32_t bit;

    c ^= (uint32_t)data[i];
    for (bit = 0U; bit < 8U; bit++)
    {
      c = ((c & 1U) != 0U) ? ((c >> 1) ^ 0xEDB88320U) : (c >> 1);
    }
  }

  return c ^ 0xFFFFFFFFU;
}

/* True when @p a is a later sequence than @p b (serial arithmetic). */
static bool owlink_store_later(uint32_t a, uint32_t b)
{
  uint32_t d = a - b;

  return (d != 0U) && (d < 0x80000000U);
}

/* The length of @p text, counting at most @p limit + 1 bytes. */
static size_t owlink_store_text_len(const char *text, size_t limit)
{
  size_t n = 0U;

  while ((n <= limit) && (text[n] != '\0'))
  {
    n++;
  }

  return n;
}

/* True when @p text, of @p size bytes, holds a NUL. */
static bool owlink_store_has_nul(const char *text, size_t size)
{
  return memchr(text, 0, size) != NULL;
}

/* Copy at most @p limit bytes of @p src and a NUL into @p dst (limit + 1 bytes). */
static void owlink_store_copy_text(char *dst, const char *src, size_t limit)
{
  size_t n = owlink_store_text_len(src, limit);

  if (n > limit)
  {
    n = limit;
  }
  (void)memcpy(dst, src, n);
  dst[n] = '\0';
}

bool owlink_store_utf8(const char *text, size_t len)
{
  const uint8_t *t = (const uint8_t *)text;
  size_t i = 0U;
  bool ok = true;

  while (ok && (i < len))
  {
    uint8_t c = t[i];
    size_t more = 0U;
    uint8_t lo = 0x80U; /* the first continuation byte's range */
    uint8_t hi = 0xBFU;

    if (c < 0x80U)
    {
      more = 0U;
    }
    else if ((c >= 0xC2U) && (c <= 0xDFU))
    {
      more = 1U;
    }
    else if (c == 0xE0U)
    {
      more = 2U;
      lo = 0xA0U; /* no overlong form */
    }
    else if (c == 0xEDU)
    {
      more = 2U;
      hi = 0x9FU; /* no surrogate */
    }
    else if ((c >= 0xE1U) && (c <= 0xEFU))
    {
      more = 2U;
    }
    else if (c == 0xF0U)
    {
      more = 3U;
      lo = 0x90U;
    }
    else if ((c >= 0xF1U) && (c <= 0xF3U))
    {
      more = 3U;
    }
    else if (c == 0xF4U)
    {
      more = 3U;
      hi = 0x8FU; /* nothing above U+10FFFF */
    }
    else
    {
      ok = false;
    }
    if (ok)
    {
      size_t k;

      ok = (more < (len - i));
      for (k = 1U; ok && (k <= more); k++)
      {
        uint8_t b = t[i + k];

        ok = (b >= ((k == 1U) ? lo : 0x80U)) && (b <= ((k == 1U) ? hi : 0xBFU));
      }
      i += more + 1U;
    }
  }

  return ok;
}

bool owlink_store_key_ok(const char *key)
{
  size_t n = 0U;
  bool ok = (key != NULL);

  while (ok && (key[n] != '\0'))
  {
    char c = key[n];

    ok = (n < OWLINK_STORE_KEY_MAX) &&
         (((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) || (c == '_'));
    n++;
  }

  return ok && (n >= 1U);
}

/* A value an edit sets: 0 to 63 bytes of UTF-8. */
static bool owlink_store_value_ok(const char *value)
{
  size_t n = owlink_store_text_len(value, OWLINK_STORE_VALUE_MAX);

  return (n <= OWLINK_STORE_VALUE_MAX) && owlink_store_utf8(value, n);
}

/* The pair at @p at of @p area (@p len bytes): its key's and value's lengths; false when it
 * doesn't end inside the area. */
static bool owlink_store_pair(const char *area, uint32_t len, uint32_t at, size_t *klen,
                              size_t *vlen)
{
  const char *k = &area[at];
  const char *kn = (const char *)memchr(k, 0, (size_t)(len - at));
  bool ok = (kn != NULL);

  if (ok)
  {
    uint32_t vat = at + (uint32_t)(kn - k) + 1U;
    const char *vn = (vat < len) ? (const char *)memchr(&area[vat], 0, (size_t)(len - vat)) : NULL;

    *klen = (size_t)(kn - k);
    ok = (vn != NULL);
    if (ok)
    {
      *vlen = (size_t)(vn - &area[vat]);
    }
  }

  return ok;
}

/* The values area's checks: pairs filling exactly @p len bytes, valid keys strictly increasing,
 * values of 0 to 63 bytes of UTF-8. */
static bool owlink_store_values_ok(const char *area, uint32_t len)
{
  uint32_t at = 0U;
  const char *prev = NULL;
  bool ok = (len <= OWLINK_STORE_VALUES_MAX);

  while (ok && (at < len))
  {
    size_t klen = 0U;
    size_t vlen = 0U;
    const char *key = &area[at];

    ok = owlink_store_pair(area, len, at, &klen, &vlen) && owlink_store_key_ok(key) &&
         ((prev == NULL) || (strcmp(prev, key) < 0)) && (vlen <= OWLINK_STORE_VALUE_MAX) &&
         owlink_store_utf8(&area[at + (uint32_t)klen + 1U], vlen);
    prev = key;
    at += (uint32_t)(klen + vlen + 2U);
  }

  return ok;
}

/* The pair holding @p key in a checked area: its offset and size; false when absent. */
static bool owlink_store_pair_find(const char *area, uint32_t len, const char *key,
                                   uint32_t *at_out, uint32_t *size_out)
{
  uint32_t at = 0U;
  bool found = false;
  bool more = true;

  while (more && !found && (at < len))
  {
    size_t klen = 0U;
    size_t vlen = 0U;

    more = owlink_store_pair(area, len, at, &klen, &vlen);
    if (more && (strcmp(&area[at], key) == 0))
    {
      found = true;
      *at_out = at;
      *size_out = (uint32_t)(klen + vlen + 2U);
    }
    at += (uint32_t)(klen + vlen + 2U);
  }

  return found;
}

/* Copy @p cfg's values into the body (the strings and flags apart). */
static void owlink_store_put_config(owlink_store_body_t *b, const owlink_config_t *cfg)
{
  b->poll_period_ms = cfg->poll_period_ms;
  b->start_timeout_ms = cfg->start_timeout_ms;
  b->join_timeout_ms = cfg->join_timeout_ms;
  b->recovery_timeout_ms = cfg->recovery_timeout_ms;
  b->backoff_base_ms = cfg->backoff_base_ms;
  b->backoff_max_ms = cfg->backoff_max_ms;
  b->leave_timeout_ms = cfg->leave_timeout_ms;
  b->scan_timeout_ms = cfg->scan_timeout_ms;
  b->health_period_ms = cfg->health_period_ms;
  b->health_timeout_ms = cfg->health_timeout_ms;
  b->cooldown_ms = cfg->cooldown_ms;
  b->roam_check_ms = cfg->roam_check_ms;
  b->roam_scan_ms = cfg->roam_scan_ms;
  b->roam_scan_min_ms = cfg->roam_scan_min_ms;
  b->inet_period_ms = cfg->inet_period_ms;
  b->inet_timeout_ms = cfg->inet_timeout_ms;
  b->roam_rssi_dbm = cfg->roam_rssi_dbm;
  b->inet_port = cfg->inet_port;
  b->inet_status = cfg->inet_status;
  b->jitter_pct = cfg->jitter_pct;
  b->restart_after_failures = cfg->restart_after_failures;
  b->select = cfg->select;
  b->prefer_last = cfg->prefer_last ? 1U : 0U;
  b->health_failures = cfg->health_failures;
  b->scan_bssid = cfg->scan_bssid ? 1U : 0U;
  b->cooldown_failures = cfg->cooldown_failures;
  b->roam_margin_db = cfg->roam_margin_db;
  b->roam_scope = cfg->roam_scope;
  b->inet_kind = cfg->inet_kind;
  b->inet_failures = cfg->inet_failures;
  b->inet_rejoin = cfg->inet_rejoin ? 1U : 0U;
  (void)memcpy(b->health_target, cfg->health_target, sizeof(b->health_target));
  (void)memcpy(b->inet_dns_server, cfg->inet_dns_server, sizeof(b->inet_dns_server));
}

/* Copy the body's values into @p cfg (the strings apart); the booleans were checked. */
static void owlink_store_get_config(owlink_config_t *cfg, const owlink_store_body_t *b)
{
  cfg->poll_period_ms = b->poll_period_ms;
  cfg->start_timeout_ms = b->start_timeout_ms;
  cfg->join_timeout_ms = b->join_timeout_ms;
  cfg->recovery_timeout_ms = b->recovery_timeout_ms;
  cfg->backoff_base_ms = b->backoff_base_ms;
  cfg->backoff_max_ms = b->backoff_max_ms;
  cfg->leave_timeout_ms = b->leave_timeout_ms;
  cfg->scan_timeout_ms = b->scan_timeout_ms;
  cfg->health_period_ms = b->health_period_ms;
  cfg->health_timeout_ms = b->health_timeout_ms;
  cfg->cooldown_ms = b->cooldown_ms;
  cfg->roam_check_ms = b->roam_check_ms;
  cfg->roam_scan_ms = b->roam_scan_ms;
  cfg->roam_scan_min_ms = b->roam_scan_min_ms;
  cfg->inet_period_ms = b->inet_period_ms;
  cfg->inet_timeout_ms = b->inet_timeout_ms;
  cfg->roam_rssi_dbm = b->roam_rssi_dbm;
  cfg->inet_port = b->inet_port;
  cfg->inet_status = b->inet_status;
  cfg->jitter_pct = b->jitter_pct;
  cfg->restart_after_failures = b->restart_after_failures;
  cfg->select = b->select;
  cfg->prefer_last = (b->prefer_last != 0U);
  cfg->health_failures = b->health_failures;
  cfg->scan_bssid = (b->scan_bssid != 0U);
  cfg->cooldown_failures = b->cooldown_failures;
  cfg->roam_margin_db = b->roam_margin_db;
  cfg->roam_scope = b->roam_scope;
  cfg->inet_kind = b->inet_kind;
  cfg->inet_failures = b->inet_failures;
  cfg->inet_rejoin = (b->inet_rejoin != 0U);
  (void)memcpy(cfg->health_target, b->health_target, sizeof(cfg->health_target));
  (void)memcpy(cfg->inet_dns_server, b->inet_dns_server, sizeof(cfg->inet_dns_server));
}

/* A body of the defaults: the default configuration (flag bit 0 clear), no networks. */
static void owlink_store_body_defaults(owlink_store_body_t *b)
{
  owlink_config_t cfg;

  (void)memset(b, 0, sizeof(*b));
  (void)owlink_config_defaults(&cfg);
  owlink_store_put_config(b, &cfg);
}

/* Nothing loaded: no networks, the default configuration. */
static void owlink_store_data_empty(owlink_store_data_t *out)
{
  (void)memset(out, 0, sizeof(*out));
  (void)owlink_config_defaults(&out->config);
}

/* The record's CRC: header bytes 0 to 11, then @p body_len body bytes from @p body. */
static uint32_t owlink_store_record_crc(const owlink_store_header_t *h, const uint8_t *body,
                                        size_t body_len)
{
  uint32_t crc = owlink_store_crc32(0U, (const uint8_t *)h, 12U);

  return owlink_store_crc32(crc, body, body_len);
}

/* One slot's header: read into the record's header; @p intact when the magic, the version and
 * the length bounds pass. False: a read failed. */
static bool owlink_store_read_header(owlink_store_t *s, uint8_t slot, bool *intact)
{
  owlink_store_header_t *h = &s->record.header;
  bool read_ok = s->backend.read(s->backend.ctx, slot, 0U, (uint8_t *)h, sizeof(*h));

  *intact = read_ok && (memcmp(h->magic, owlink_store_magic, sizeof(owlink_store_magic)) == 0) &&
            (h->version == OWLINK_STORE_VERSION) && (h->length >= OWLINK_STORE_BODY_LEN) &&
            ((uint32_t)h->length <= (s->backend.slot_size - OWLINK_STORE_HEADER_SIZE));

  return read_ok;
}

/* The CRC of the slot's body past what the record holds: @p from to @p length, in chunks. */
static bool owlink_store_tail_crc(owlink_store_t *s, uint8_t slot, uint32_t from,
                                  uint32_t length, uint32_t *crc)
{
  uint8_t chunk[OWLINK_STORE_CHUNK];
  uint32_t at = from;
  bool read_ok = true;

  while (read_ok && (at < length))
  {
    uint32_t n = length - at;

    if (n > OWLINK_STORE_CHUNK)
    {
      n = OWLINK_STORE_CHUNK;
    }
    read_ok = s->backend.read(s->backend.ctx, slot, OWLINK_STORE_HEADER_SIZE + at, chunk, n);
    if (read_ok)
    {
      *crc = owlink_store_crc32(*crc, chunk, n);
    }
    at += n;
  }

  return read_ok;
}

/* Read one slot's header and body into the record and check the CRC: @p valid when it passes.
 * The body's first sizeof(body) bytes stay in the record. False: a read failed. */
static bool owlink_store_read_slot(owlink_store_t *s, uint8_t slot, bool *valid)
{
  const owlink_store_header_t *h = &s->record.header;
  bool intact = false;
  bool read_ok = owlink_store_read_header(s, slot, &intact);

  *valid = false;
  if (read_ok && intact)
  {
    uint32_t length = h->length;
    uint32_t held = (length < OWLINK_STORE_BODY_LEN) ? length : OWLINK_STORE_BODY_LEN;
    uint8_t *body = (uint8_t *)&s->record.body;

    /* The shortest body accepted is this one, so every field it has is covered. */
    owlink_store_body_defaults(&s->record.body);
    read_ok = s->backend.read(s->backend.ctx, slot, OWLINK_STORE_HEADER_SIZE, body, held);
    if (read_ok)
    {
      uint32_t crc = owlink_store_record_crc(h, body, held);

      read_ok = owlink_store_tail_crc(s, slot, held, length, &crc);
      *valid = read_ok && (crc == h->crc);
    }
  }

  return read_ok;
}

/* The body's checks, made on the record itself: every network (all count entries, up to 8),
 * the configuration and the values area. */
static bool owlink_store_body_check(const owlink_store_body_t *b)
{
  owlink_network_t nets[OWLINK_STORE_RECORD_NETWORKS];
  owlink_bssid_t pins[OWLINK_STORE_RECORD_NETWORKS];
  bool ok = (b->count >= 1U) && (b->count <= OWLINK_STORE_RECORD_NETWORKS);
  size_t i = 0U;

  while (ok && (i < (size_t)b->count))
  {
    const owlink_store_net_t *n = &b->net[i];
    bool has_password = ((n->flags & OWLINK_STORE_NET_PASSWORD) != 0U);

    ok = owlink_store_has_nul(n->ssid, sizeof(n->ssid)) &&
         (!has_password || owlink_store_has_nul(n->password, sizeof(n->password)));
    nets[i].ssid = n->ssid;
    nets[i].password = has_password ? n->password : NULL;
    (void)memcpy(pins[i].addr, n->bssid, sizeof(n->bssid));
    i++;
  }
  ok = ok && (owlink_networks_check(nets, pins, b->count) == OWLINK_OK);

  if (ok && ((b->flags & OWLINK_STORE_FLAG_CONFIG) != 0U))
  {
    bool has_host = ((b->flags & OWLINK_STORE_FLAG_HOST) != 0U);
    bool has_path = ((b->flags & OWLINK_STORE_FLAG_PATH) != 0U);

    ok = (b->prefer_last <= 1U) && (b->scan_bssid <= 1U) && (b->inet_rejoin <= 1U) &&
         (!has_host || owlink_store_has_nul(b->inet_host, sizeof(b->inet_host))) &&
         (!has_path || owlink_store_has_nul(b->inet_path, sizeof(b->inet_path)));
    if (ok)
    {
      owlink_config_t cfg;

      (void)owlink_config_defaults(&cfg);
      owlink_store_get_config(&cfg, b);
      cfg.inet_host = has_host ? b->inet_host : NULL;
      cfg.inet_path = has_path ? b->inet_path : NULL;
      ok = (owlink_config_check(&cfg) == OWLINK_OK);
    }
  }

  return ok && owlink_store_values_ok(b->values, b->values_len);
}

/* Copy a checked body into @p out (emptied first): its first OWLINK_STORE_NETWORKS_MAX
 * networks and its configuration. */
static void owlink_store_body_copy(const owlink_store_body_t *b, uint32_t sequence,
                                   owlink_store_data_t *out)
{
  size_t n = (b->count < OWLINK_STORE_NETWORKS_MAX) ? (size_t)b->count
                                                    : (size_t)OWLINK_STORE_NETWORKS_MAX;
  size_t i;

  owlink_store_data_empty(out);
  for (i = 0U; i < n; i++)
  {
    const owlink_store_net_t *net = &b->net[i];

    owlink_store_copy_text(out->ssid[i], net->ssid, OWLINK_SSID_MAX_LEN);
    out->networks[i].ssid = out->ssid[i];
    out->networks[i].password = NULL;
    if ((net->flags & OWLINK_STORE_NET_PASSWORD) != 0U)
    {
      owlink_store_copy_text(out->password[i], net->password, OWLINK_PASSWORD_MAX_LEN);
      out->networks[i].password = out->password[i];
    }
    (void)memcpy(out->bssids[i].addr, net->bssid, sizeof(net->bssid));
  }
  if ((b->flags & OWLINK_STORE_FLAG_CONFIG) != 0U)
  {
    owlink_store_get_config(&out->config, b);
    out->config.inet_host = NULL;
    out->config.inet_path = NULL;
    if ((b->flags & OWLINK_STORE_FLAG_HOST) != 0U)
    {
      owlink_store_copy_text(out->inet_host, b->inet_host, OWLINK_STORE_HOST_MAX);
      out->config.inet_host = out->inet_host;
    }
    if ((b->flags & OWLINK_STORE_FLAG_PATH) != 0U)
    {
      owlink_store_copy_text(out->inet_path, b->inet_path, OWLINK_STORE_PATH_MAX);
      out->config.inet_path = out->inet_path;
    }
    out->has_config = true;
  }
  out->count = n;
  out->sequence = sequence;
}

/* A checked body's values into @p out. */
static void owlink_store_values_copy(const owlink_store_body_t *b, owlink_store_values_t *out)
{
  (void)memset(out, 0, sizeof(*out));
  out->len = b->values_len;
  (void)memcpy(out->area, b->values, (size_t)b->values_len);
}

/* A slot read again and, when its CRC (on this read) and its body pass, loaded into @p out
 * (NULL: only checked): @p loaded. False: a read failed. */
static bool owlink_store_try_slot(owlink_store_t *s, uint8_t slot,
                                  const owlink_store_header_t *seen, owlink_store_data_t *out,
                                  bool *loaded)
{
  bool valid = false;
  bool read_ok = owlink_store_read_slot(s, slot, &valid);

  *loaded = false;
  if (read_ok && valid &&
      (memcmp(&s->record.header, seen, sizeof(owlink_store_header_t)) == 0) &&
      owlink_store_body_check(&s->record.body))
  {
    *loaded = true;
    if (out != NULL)
    {
      owlink_store_body_copy(&s->record.body, seen->sequence, out);
    }
  }

  return read_ok;
}

/* Both slots read, the current slot set, the newest valid record loaded into @p out (NULL: not
 * copied; the record buffer then holds it). The highest sequence is set from scratch at open and
 * never lowered once open. False: a read failed (current and highest then undefined). */
static bool owlink_store_scan(owlink_store_t *s, owlink_store_data_t *out)
{
  owlink_store_header_t seen[2];
  bool valid[2] = {false, false};
  bool have_highest = false;
  bool read_ok = true;
  uint32_t before = s->highest;
  bool keep = s->opened;
  uint8_t slot = 0U;

  s->current = -1;
  s->highest = 0U;
  /* First pass: each slot's header and CRC, and the highest sequence among those that pass. */
  while (read_ok && (slot < 2U))
  {
    read_ok = owlink_store_read_slot(s, slot, &valid[slot]);
    seen[slot] = s->record.header;
    if (read_ok && valid[slot])
    {
      if (!have_highest || owlink_store_later(seen[slot].sequence, s->highest))
      {
        s->highest = seen[slot].sequence;
      }
      have_highest = true;
    }
    slot++;
  }
  if (keep && (!have_highest || owlink_store_later(before, s->highest)))
  {
    s->highest = before; /* so a sequence never repeats within a boot */
  }

  /* Then the later one's body, read again; if it fails, the other's. */
  if (read_ok)
  {
    bool later1 = valid[1] &&
                  (!valid[0] || owlink_store_later(seen[1].sequence, seen[0].sequence));
    uint8_t first = (uint8_t)(later1 ? 1U : 0U);
    uint8_t order[2];
    uint8_t k = 0U;

    order[0] = first;
    order[1] = (uint8_t)(1U - first);
    while (read_ok && (k < 2U) && (s->current < 0))
    {
      bool loaded = false;

      if (valid[order[k]])
      {
        read_ok = owlink_store_try_slot(s, order[k], &seen[order[k]], out, &loaded);
      }
      if (loaded)
      {
        s->current = (int8_t)order[k];
      }
      k++;
    }
  }

  return read_ok;
}

/* The current record read whole into the record buffer and checked; if that fails, both slots
 * scanned again (as reload) and the new current one used: OWLINK_OK, OWLINK_ERR_NO_ENTRY
 * (nothing current) or OWLINK_ERR_STORAGE (a read failed; the store as it was). */
static owlink_result_t owlink_store_load_current(owlink_store_t *s)
{
  owlink_result_t result = OWLINK_ERR_NO_ENTRY;

  if (s->current >= 0)
  {
    bool valid = false;
    bool read_ok = owlink_store_read_slot(s, (uint8_t)s->current, &valid);

    if (read_ok && valid && owlink_store_body_check(&s->record.body))
    {
      result = OWLINK_OK;
    }
    else
    {
      int8_t current = s->current;
      uint32_t highest = s->highest;

      if (!owlink_store_scan(s, NULL))
      {
        s->current = current;
        s->highest = highest;
        result = OWLINK_ERR_STORAGE;
      }
      else
      {
        result = (s->current >= 0) ? OWLINK_OK : OWLINK_ERR_NO_ENTRY;
      }
    }
  }

  return result;
}

owlink_result_t owlink_store_open(owlink_store_t *s, const owlink_store_backend_t *backend,
                                  owlink_store_default_fn load_default, void *user,
                                  owlink_store_data_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  /* Closed and empty first, also when another argument is NULL. */
  if (s != NULL)
  {
    s->opened = false;
    s->current = -1;
    s->highest = 0U;
  }
  if (out != NULL)
  {
    owlink_store_data_empty(out);
  }
  if ((s != NULL) && (backend != NULL) && (out != NULL))
  {
    if ((backend->init == NULL) || (backend->read == NULL) || (backend->write == NULL) ||
        (backend->erase == NULL) || (backend->slot_size < OWLINK_STORE_RECORD_SIZE))
    {
      result = OWLINK_ERR_PORT;
    }
    else
    {
      s->backend = *backend;
      result = s->backend.init(s->backend.ctx) ? OWLINK_OK : OWLINK_ERR_STORAGE;
    }
  }

  if (result == OWLINK_OK)
  {
    if (!owlink_store_scan(s, out))
    {
      result = OWLINK_ERR_STORAGE;
      s->current = -1;
    }
    else
    {
      s->opened = true;
      result = (s->current >= 0) ? OWLINK_OK : OWLINK_ERR_NO_ENTRY;
    }
    /* Nothing valid stored (out is empty here): the application's defaults, never saved here.
     * A callback that fails leaves nothing (count 0); the result stays ERR_NO_ENTRY. */
    if ((result == OWLINK_ERR_NO_ENTRY) && (load_default != NULL))
    {
      if (load_default(user, out) != OWLINK_OK)
      {
        owlink_store_data_empty(out);
      }
    }
  }

  return result;
}

owlink_result_t owlink_store_reload(owlink_store_t *s, owlink_store_data_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    owlink_store_data_empty(out);
  }
  if ((s != NULL) && (out != NULL))
  {
    result = s->opened ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    int8_t current = s->current;
    uint32_t highest = s->highest;

    if (!owlink_store_scan(s, out))
    {
      /* Unlike open, the store stays open as it was: the next save writes where it would have. */
      s->current = current;
      s->highest = highest;
      owlink_store_data_empty(out);
      result = OWLINK_ERR_STORAGE;
    }
    else
    {
      result = (s->current >= 0) ? OWLINK_OK : OWLINK_ERR_NO_ENTRY;
    }
  }

  return result;
}

/* The save's checks, in order: the networks, then the configuration and its strings. */
static owlink_result_t owlink_store_check_save(const owlink_network_t *networks,
                                               const owlink_bssid_t *bssids, size_t count,
                                               const owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_OK;

  if (networks == NULL)
  {
    result = OWLINK_ERR_NULL;
  }
  else if ((count == 0U) || (count > OWLINK_STORE_NETWORKS_MAX))
  {
    result = OWLINK_ERR_NETWORKS;
  }
  else
  {
    result = owlink_networks_check(networks, bssids, count);
  }

  if ((result == OWLINK_OK) && (cfg != NULL))
  {
    result = owlink_config_check(cfg);
    if ((result == OWLINK_OK) &&
        (((cfg->inet_host != NULL) &&
          (owlink_store_text_len(cfg->inet_host, OWLINK_STORE_HOST_MAX) >
           OWLINK_STORE_HOST_MAX)) ||
         ((cfg->inet_path != NULL) &&
          (owlink_store_text_len(cfg->inet_path, OWLINK_STORE_PATH_MAX) >
           OWLINK_STORE_PATH_MAX))))
    {
      result = OWLINK_ERR_CONFIG;
    }
  }

  return result;
}

owlink_result_t owlink_store_data_fill(owlink_store_data_t *out, const owlink_network_t *networks,
                                       const owlink_bssid_t *bssids, size_t count,
                                       const owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    result = owlink_store_check_save(networks, bssids, count, cfg);
    owlink_store_data_empty(out);
  }
  if (result == OWLINK_OK)
  {
    size_t i;

    for (i = 0U; i < count; i++)
    {
      owlink_store_copy_text(out->ssid[i], networks[i].ssid, OWLINK_SSID_MAX_LEN);
      out->networks[i].ssid = out->ssid[i];
      if (networks[i].password != NULL)
      {
        owlink_store_copy_text(out->password[i], networks[i].password, OWLINK_PASSWORD_MAX_LEN);
        out->networks[i].password = out->password[i];
      }
      if (bssids != NULL)
      {
        out->bssids[i] = bssids[i];
      }
    }
    if (cfg != NULL)
    {
      out->config = *cfg;
      out->config.inet_host = NULL;
      out->config.inet_path = NULL;
      if (cfg->inet_host != NULL)
      {
        owlink_store_copy_text(out->inet_host, cfg->inet_host, OWLINK_STORE_HOST_MAX);
        out->config.inet_host = out->inet_host;
      }
      if (cfg->inet_path != NULL)
      {
        owlink_store_copy_text(out->inet_path, cfg->inet_path, OWLINK_STORE_PATH_MAX);
        out->config.inet_path = out->inet_path;
      }
      out->has_config = true;
    }
    out->count = count;
  }

  return result;
}

/* One network into a record entry (zeroed first). */
static void owlink_store_put_net(owlink_store_net_t *n, const owlink_network_t *net,
                                 const owlink_bssid_t *bssid)
{
  (void)memset(n, 0, sizeof(*n));
  owlink_store_copy_text(n->ssid, net->ssid, OWLINK_SSID_MAX_LEN);
  if (net->password != NULL)
  {
    owlink_store_copy_text(n->password, net->password, OWLINK_PASSWORD_MAX_LEN);
    n->flags = OWLINK_STORE_NET_PASSWORD;
  }
  if (bssid != NULL)
  {
    (void)memcpy(n->bssid, bssid->addr, sizeof(n->bssid));
  }
}

/* Fill the body from checked arguments; with @p keep_values its values block stays as it is,
 * else it is emptied. */
static void owlink_store_fill(owlink_store_body_t *b, const owlink_network_t *networks,
                              const owlink_bssid_t *bssids, size_t count,
                              const owlink_config_t *cfg, bool keep_values)
{
  size_t i;

  (void)memset(b, 0, offsetof(owlink_store_body_t, values_len));
  if (!keep_values)
  {
    b->values_len = 0U;
    (void)memset(b->values, 0, sizeof(b->values));
  }
  b->reserved2[0] = 0U;
  b->reserved2[1] = 0U;
  if (cfg != NULL)
  {
    owlink_store_put_config(b, cfg);
    b->flags = OWLINK_STORE_FLAG_CONFIG;
    if (cfg->inet_host != NULL)
    {
      owlink_store_copy_text(b->inet_host, cfg->inet_host, OWLINK_STORE_HOST_MAX);
      b->flags |= OWLINK_STORE_FLAG_HOST;
    }
    if (cfg->inet_path != NULL)
    {
      owlink_store_copy_text(b->inet_path, cfg->inet_path, OWLINK_STORE_PATH_MAX);
      b->flags |= OWLINK_STORE_FLAG_PATH;
    }
  }
  else
  {
    owlink_config_t defaults;

    (void)owlink_config_defaults(&defaults);
    owlink_store_put_config(b, &defaults);
  }

  b->count = (uint8_t)count;
  for (i = 0U; i < count; i++)
  {
    owlink_store_put_net(&b->net[i], &networks[i], (bssids != NULL) ? &bssids[i] : NULL);
  }
}

/* Read the slot back in chunks and compare it with the record's first @p len bytes. */
static bool owlink_store_verify(owlink_store_t *s, uint8_t slot, uint32_t len)
{
  const uint8_t *expect = (const uint8_t *)&s->record;
  uint8_t chunk[OWLINK_STORE_CHUNK];
  uint32_t at = 0U;
  bool same = true;

  while (same && (at < len))
  {
    uint32_t n = len - at;

    if (n > OWLINK_STORE_CHUNK)
    {
      n = OWLINK_STORE_CHUNK;
    }
    same = s->backend.read(s->backend.ctx, slot, at, chunk, n) &&
           (memcmp(chunk, &expect[at], n) == 0);
    at += n;
  }

  return same;
}

/* The record buffer's body, filled: its header (the next sequence, never 0) and CRC set, then
 * written to the slot that isn't current and read back. A failure erases that slot and leaves
 * current and highest as they were. */
static owlink_result_t owlink_store_commit(owlink_store_t *s)
{
  owlink_store_header_t *h = &s->record.header;
  /* 0 is never written, so it can mean "any": after 0xFFFFFFFF comes 1. */
  uint32_t sequence = (s->highest == 0xFFFFFFFFU) ? 1U : (s->highest + 1U);
  uint8_t target = (uint8_t)((s->current == 0) ? 1U : 0U);
  uint32_t len = OWLINK_STORE_HEADER_SIZE + OWLINK_STORE_BODY_LEN;
  owlink_result_t result = OWLINK_OK;
  bool done;

  (void)memcpy(h->magic, owlink_store_magic, sizeof(owlink_store_magic));
  h->version = (uint16_t)OWLINK_STORE_VERSION;
  h->length = (uint16_t)OWLINK_STORE_BODY_LEN;
  h->sequence = sequence;
  h->crc = owlink_store_record_crc(h, (const uint8_t *)&s->record.body, OWLINK_STORE_BODY_LEN);
  done = s->backend.erase(s->backend.ctx, target) &&
         s->backend.write(s->backend.ctx, target, (const uint8_t *)&s->record, len) &&
         owlink_store_verify(s, target, len);
  if (done)
  {
    s->current = (int8_t)target;
    s->highest = sequence;
  }
  else
  {
    /* So a record written whole doesn't outrank the current one at the next open. */
    (void)s->backend.erase(s->backend.ctx, target);
    result = OWLINK_ERR_STORAGE;
  }

  return result;
}

owlink_result_t owlink_store_save(owlink_store_t *s, const owlink_network_t *networks,
                                  const owlink_bssid_t *bssids, size_t count,
                                  const owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  owlink_result_t current = OWLINK_ERR_NO_ENTRY;

  if (s != NULL)
  {
    result = s->opened ? owlink_store_check_save(networks, bssids, count, cfg)
                       : OWLINK_ERR_NOT_INIT;
  }
  if (result == OWLINK_OK)
  {
    /* The current record's values are kept: it is read whole first. */
    current = owlink_store_load_current(s);
    if (current == OWLINK_ERR_STORAGE)
    {
      result = OWLINK_ERR_STORAGE;
    }
  }
  if (result == OWLINK_OK)
  {
    owlink_store_fill(&s->record.body, networks, bssids, count, cfg, current == OWLINK_OK);
    result = owlink_store_commit(s);
  }

  return result;
}

/* Remove the pair at @p at (@p size bytes) from the body's values. */
static void owlink_store_pair_remove(owlink_store_body_t *b, uint32_t at, uint32_t size)
{
  uint32_t len = b->values_len;

  (void)memmove(&b->values[at], &b->values[at + size], (size_t)(len - at - size));
  (void)memset(&b->values[len - size], 0, (size_t)size);
  b->values_len = (uint16_t)(len - size);
}

/* True when @p key is one an edit sets or keeps. */
static bool owlink_store_named(const owlink_store_edit_t *e, const char *key)
{
  bool named = false;
  uint8_t k;

  for (k = 0U; !named && (k < e->set_count); k++)
  {
    named = (strcmp(e->set[k].key, key) == 0);
  }
  for (k = 0U; !named && (k < e->keep_count); k++)
  {
    named = (strcmp(e->keep[k], key) == 0);
  }

  return named;
}

/* The last pair (in key order) whose key the edit neither sets nor keeps; false when none. */
static bool owlink_store_removable(const owlink_store_body_t *b, const owlink_store_edit_t *e,
                                   uint32_t *at_out, uint32_t *size_out)
{
  uint32_t at = 0U;
  uint32_t len = b->values_len;
  bool found = false;
  bool more = true;

  while (more && (at < len))
  {
    size_t klen = 0U;
    size_t vlen = 0U;

    more = owlink_store_pair(b->values, len, at, &klen, &vlen);
    if (more && !owlink_store_named(e, &b->values[at]))
    {
      found = true;
      *at_out = at;
      *size_out = (uint32_t)(klen + vlen + 2U);
    }
    at += (uint32_t)(klen + vlen + 2U);
  }

  return found;
}

/* Where a new @p key goes in the body's values: the first pair with a later key, or the end. */
static uint32_t owlink_store_insert_at(const owlink_store_body_t *b, const char *key)
{
  uint32_t pos = 0U;
  uint32_t len = b->values_len;
  bool before = false;

  while (!before && (pos < len))
  {
    size_t klen = 0U;
    size_t vlen = 0U;

    before = !owlink_store_pair(b->values, len, pos, &klen, &vlen) ||
             (strcmp(&b->values[pos], key) > 0);
    if (!before)
    {
      pos += (uint32_t)(klen + vlen + 2U);
    }
  }

  return pos;
}

/* The edit's values applied in order to the body: OWLINK_OK, or OWLINK_ERR_CONFIG for no room. */
static owlink_result_t owlink_store_values_set(owlink_store_body_t *b,
                                               const owlink_store_edit_t *e)
{
  owlink_result_t result = OWLINK_OK;
  uint8_t k = 0U;

  while ((result == OWLINK_OK) && (k < e->set_count))
  {
    const owlink_store_value_t *v = &e->set[k];
    uint32_t at = 0U;
    uint32_t size = 0U;

    if (owlink_store_pair_find(b->values, b->values_len, v->key, &at, &size))
    {
      owlink_store_pair_remove(b, at, size);
    }
    if (v->value != NULL)
    {
      size_t klen = strlen(v->key);
      size_t vlen = strlen(v->value);
      uint32_t need = (uint32_t)(klen + vlen + 2U);
      bool room = ((uint32_t)b->values_len + need) <= OWLINK_STORE_VALUES_MAX;

      while (!room && e->make_room && owlink_store_removable(b, e, &at, &size))
      {
        owlink_store_pair_remove(b, at, size);
        room = ((uint32_t)b->values_len + need) <= OWLINK_STORE_VALUES_MAX;
      }
      if (!room)
      {
        result = OWLINK_ERR_CONFIG;
      }
      else
      {
        uint32_t len = b->values_len;
        uint32_t pos = owlink_store_insert_at(b, v->key);

        (void)memmove(&b->values[pos + need], &b->values[pos], (size_t)(len - pos));
        (void)memcpy(&b->values[pos], v->key, klen + 1U);
        (void)memcpy(&b->values[pos + (uint32_t)klen + 1U], v->value, vlen + 1U);
        b->values_len = (uint16_t)(len + need);
      }
    }
    k++;
  }

  return result;
}

/* The edit's arguments: OWLINK_ERR_NULL, OWLINK_ERR_CONFIG or the network's own result. */
static owlink_result_t owlink_store_check_edit(const owlink_store_edit_t *e)
{
  owlink_result_t result = OWLINK_OK;
  uint8_t k;

  if (((e->op == OWLINK_STORE_EDIT_FIRST) && (e->net == NULL)) ||
      ((e->set == NULL) && (e->set_count > 0U)) || ((e->keep == NULL) && (e->keep_count > 0U)))
  {
    result = OWLINK_ERR_NULL;
  }
  else if ((e->op > OWLINK_STORE_EDIT_FORGET) || (e->set_count > 16U) || (e->keep_count > 16U))
  {
    result = OWLINK_ERR_CONFIG;
  }
  else if (e->op == OWLINK_STORE_EDIT_FIRST)
  {
    result = owlink_networks_check(e->net, e->bssid, 1U);
  }
  else
  {
    /* No network to check. */
  }
  for (k = 0U; (result == OWLINK_OK) && (k < e->set_count); k++)
  {
    if (!owlink_store_key_ok(e->set[k].key) ||
        ((e->set[k].value != NULL) && !owlink_store_value_ok(e->set[k].value)))
    {
      result = OWLINK_ERR_CONFIG;
    }
  }
  for (k = 0U; (result == OWLINK_OK) && (k < e->keep_count); k++)
  {
    if (!owlink_store_key_ok(e->keep[k]))
    {
      result = OWLINK_ERR_CONFIG;
    }
  }

  return result;
}

/* The edit's network step on the body (count within the limit): OWLINK_OK, OWLINK_ERR_CONFIG
 * for an index out of range, OWLINK_ERR_NETWORKS for forgetting the only network. */
static owlink_result_t owlink_store_net_step(owlink_store_body_t *b, const owlink_store_edit_t *e)
{
  owlink_result_t result = OWLINK_OK;
  size_t count = b->count;
  size_t size = sizeof(owlink_store_net_t);

  if (e->op == OWLINK_STORE_EDIT_FIRST)
  {
    size_t i = 0U;
    bool same = false;

    while (!same && (i < count))
    {
      same = (strcmp(b->net[i].ssid, e->net->ssid) == 0);
      if (!same)
      {
        i++;
      }
    }
    if (!same && (count == (size_t)OWLINK_STORE_NETWORKS_MAX))
    {
      i = count - 1U; /* full: the last one goes */
      same = true;
    }
    if (same)
    {
      (void)memmove(&b->net[i], &b->net[i + 1U], (count - i - 1U) * size);
      count--;
    }
    (void)memmove(&b->net[1], &b->net[0], count * size);
    owlink_store_put_net(&b->net[0], e->net, e->bssid);
    count++;
  }
  else if (e->op == OWLINK_STORE_EDIT_MOVE)
  {
    if (((size_t)e->i >= count) || ((size_t)e->j >= count))
    {
      result = OWLINK_ERR_CONFIG;
    }
    else if (e->i != e->j)
    {
      owlink_store_net_t moved = b->net[e->i];

      if (e->i < e->j)
      {
        (void)memmove(&b->net[e->i], &b->net[e->i + 1U], (size_t)(e->j - e->i) * size);
      }
      else
      {
        (void)memmove(&b->net[e->j + 1U], &b->net[e->j], (size_t)(e->i - e->j) * size);
      }
      b->net[e->j] = moved;
    }
    else
    {
      /* Moved onto itself: nothing to do. */
    }
  }
  else if (e->op == OWLINK_STORE_EDIT_FORGET)
  {
    if ((size_t)e->i >= count)
    {
      result = OWLINK_ERR_CONFIG;
    }
    else if (count == 1U)
    {
      result = OWLINK_ERR_NETWORKS;
    }
    else
    {
      (void)memmove(&b->net[e->i], &b->net[e->i + 1U], (count - (size_t)e->i - 1U) * size);
      count--;
    }
  }
  else
  {
    /* No network step. */
  }
  /* The entries past the count stay zero. */
  if (count < (size_t)OWLINK_STORE_RECORD_NETWORKS)
  {
    (void)memset(&b->net[count], 0, ((size_t)OWLINK_STORE_RECORD_NETWORKS - count) * size);
  }
  b->count = (uint8_t)count;

  return result;
}

owlink_result_t owlink_store_edit(owlink_store_t *s, const owlink_store_edit_t *e,
                                  owlink_store_data_t *out, owlink_store_values_t *vout)
{
  owlink_result_t result = OWLINK_ERR_NULL;
  owlink_result_t current = OWLINK_ERR_NO_ENTRY;

  if ((s != NULL) && (e != NULL))
  {
    result = owlink_store_check_edit(e);
    if ((result == OWLINK_OK) && !s->opened)
    {
      result = OWLINK_ERR_NOT_INIT;
    }
    else if ((result != OWLINK_ERR_NULL) && !s->opened)
    {
      result = OWLINK_ERR_NOT_INIT; /* NULL, then NOT_INIT, then the rest */
    }
    else
    {
      /* As checked. */
    }
  }
  if (result == OWLINK_OK)
  {
    current = owlink_store_load_current(s);
    if (current == OWLINK_ERR_STORAGE)
    {
      result = OWLINK_ERR_STORAGE;
    }
    else if ((e->sequence != 0U) &&
             ((current != OWLINK_OK) || (s->record.header.sequence != e->sequence)))
    {
      result = OWLINK_ERR_STALE;
    }
    else if ((current != OWLINK_OK) && (e->op != OWLINK_STORE_EDIT_FIRST))
    {
      result = OWLINK_ERR_NO_ENTRY;
    }
    else
    {
      /* The edit goes on. */
    }
  }
  if (result == OWLINK_OK)
  {
    owlink_store_body_t *b = &s->record.body;

    if (current != OWLINK_OK)
    {
      owlink_store_body_defaults(b); /* nothing stored: a record of that network alone */
    }
    if (b->count > OWLINK_STORE_NETWORKS_MAX)
    {
      b->count = (uint8_t)OWLINK_STORE_NETWORKS_MAX; /* the rest are dropped */
    }
    result = owlink_store_net_step(b, e);
    if (result == OWLINK_OK)
    {
      result = owlink_store_values_set(b, e);
    }
    if ((result == OWLINK_OK) && !owlink_store_body_check(b))
    {
      result = OWLINK_ERR_CONFIG;
    }
    if (result == OWLINK_OK)
    {
      result = owlink_store_commit(s);
    }
    if (result == OWLINK_OK)
    {
      if (out != NULL)
      {
        owlink_store_body_copy(b, s->record.header.sequence, out);
      }
      if (vout != NULL)
      {
        owlink_store_values_copy(b, vout);
      }
    }
  }

  return result;
}

owlink_result_t owlink_store_read_values(owlink_store_t *s, owlink_store_values_t *out)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (out != NULL)
  {
    (void)memset(out, 0, sizeof(*out));
  }
  if (s != NULL)
  {
    result = s->opened ? owlink_store_load_current(s) : OWLINK_ERR_NOT_INIT;
  }
  if ((result == OWLINK_OK) && (out != NULL))
  {
    owlink_store_values_copy(&s->record.body, out);
  }

  return result;
}

const char *owlink_store_value(const owlink_store_values_t *v, const char *key)
{
  const char *value = NULL;
  uint32_t at = 0U;
  uint32_t size = 0U;

  if ((v != NULL) && (key != NULL) && (v->len <= OWLINK_STORE_VALUES_MAX) &&
      owlink_store_pair_find(v->area, v->len, key, &at, &size))
  {
    value = &v->area[at + (uint32_t)strlen(&v->area[at]) + 1U];
  }

  return value;
}

owlink_result_t owlink_store_erase(owlink_store_t *s)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (s != NULL)
  {
    result = s->opened ? OWLINK_OK : OWLINK_ERR_NOT_INIT;
  }

  if (result == OWLINK_OK)
  {
    uint8_t second = (uint8_t)((s->current == 0) ? 0U : 1U);
    uint8_t first = (uint8_t)(1U - second);

    /* The current record last: a power cut between the two leaves it, as if not erased. */
    if (!s->backend.erase(s->backend.ctx, first))
    {
      result = OWLINK_ERR_STORAGE;
    }
    else
    {
      s->current = -1;
      if (!s->backend.erase(s->backend.ctx, second))
      {
        result = OWLINK_ERR_STORAGE;
      }
    }
  }

  return result;
}
