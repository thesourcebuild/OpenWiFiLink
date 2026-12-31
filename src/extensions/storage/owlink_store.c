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
#define OWLINK_STORE_BODY_V1 1316U       /* version 1's body: the shortest a reader accepts */
#define OWLINK_STORE_CHUNK 32U           /* the read-back's and the tail's chunk */
#define OWLINK_STORE_FLAG_CONFIG 0x01U   /* body flags */
#define OWLINK_STORE_FLAG_HOST 0x02U
#define OWLINK_STORE_FLAG_PATH 0x04U
#define OWLINK_STORE_NET_PASSWORD 0x01U  /* network flags */

/* C99 has no _Static_assert: a negative array size stops the build. */
#define OWLINK_STORE_CHECK(name, cond) typedef char owlink_store_check_##name[(cond) ? 1 : -1]

OWLINK_STORE_CHECK(header, sizeof(owlink_store_header_t) == OWLINK_STORE_HEADER_SIZE);
OWLINK_STORE_CHECK(net, sizeof(owlink_store_net_t) == 105U);
OWLINK_STORE_CHECK(body, sizeof(owlink_store_body_t) == OWLINK_STORE_BODY_V1);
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
            (h->version == OWLINK_STORE_VERSION) && (h->length >= OWLINK_STORE_BODY_V1) &&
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
    uint32_t held = (length < OWLINK_STORE_BODY_V1) ? length : OWLINK_STORE_BODY_V1;
    uint8_t *body = (uint8_t *)&s->record.body;

    /* Version 1's body is the shortest accepted, so every field it has is covered. */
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

/* The body's checks, then the copy into @p out (emptied first): OWLINK_OK, else the slot is
 * invalid. */
static owlink_result_t owlink_store_load_body(const owlink_store_body_t *b, uint32_t sequence,
                                              owlink_store_data_t *out)
{
  owlink_result_t result = OWLINK_ERR_CONFIG;
  bool ok = (b->count >= 1U) && (b->count <= OWLINK_STORE_NETWORKS_MAX);
  size_t i = 0U;

  owlink_store_data_empty(out);
  while (ok && (i < (size_t)b->count))
  {
    const owlink_store_net_t *n = &b->net[i];
    bool has_password = ((n->flags & OWLINK_STORE_NET_PASSWORD) != 0U);

    ok = owlink_store_has_nul(n->ssid, sizeof(n->ssid)) &&
         (!has_password || owlink_store_has_nul(n->password, sizeof(n->password)));
    if (ok)
    {
      owlink_store_copy_text(out->ssid[i], n->ssid, OWLINK_SSID_MAX_LEN);
      out->networks[i].ssid = out->ssid[i];
      out->networks[i].password = NULL;
      if (has_password)
      {
        owlink_store_copy_text(out->password[i], n->password, OWLINK_PASSWORD_MAX_LEN);
        out->networks[i].password = out->password[i];
      }
      (void)memcpy(out->bssids[i].addr, n->bssid, sizeof(n->bssid));
    }
    i++;
  }
  ok = ok && (owlink_networks_check(out->networks, out->bssids, b->count) == OWLINK_OK);

  if (ok && ((b->flags & OWLINK_STORE_FLAG_CONFIG) != 0U))
  {
    bool has_host = ((b->flags & OWLINK_STORE_FLAG_HOST) != 0U);
    bool has_path = ((b->flags & OWLINK_STORE_FLAG_PATH) != 0U);

    ok = (b->prefer_last <= 1U) && (b->scan_bssid <= 1U) && (b->inet_rejoin <= 1U) &&
         (!has_host || owlink_store_has_nul(b->inet_host, sizeof(b->inet_host))) &&
         (!has_path || owlink_store_has_nul(b->inet_path, sizeof(b->inet_path)));
    if (ok)
    {
      owlink_store_get_config(&out->config, b);
      out->config.inet_host = NULL;
      out->config.inet_path = NULL;
      if (has_host)
      {
        owlink_store_copy_text(out->inet_host, b->inet_host, OWLINK_STORE_HOST_MAX);
        out->config.inet_host = out->inet_host;
      }
      if (has_path)
      {
        owlink_store_copy_text(out->inet_path, b->inet_path, OWLINK_STORE_PATH_MAX);
        out->config.inet_path = out->inet_path;
      }
      ok = (owlink_config_check(&out->config) == OWLINK_OK);
      out->has_config = ok;
    }
  }

  if (ok)
  {
    out->count = b->count;
    out->sequence = sequence;
    result = OWLINK_OK;
  }
  else
  {
    owlink_store_data_empty(out);
  }

  return result;
}

/* A slot read again and loaded into @p out: @p loaded when its CRC (on this read) and its body
 * pass. False: a read failed. */
static bool owlink_store_try_slot(owlink_store_t *s, uint8_t slot,
                                  const owlink_store_header_t *seen, owlink_store_data_t *out,
                                  bool *loaded)
{
  bool valid = false;
  bool read_ok = owlink_store_read_slot(s, slot, &valid);

  *loaded = false;
  if (read_ok && valid &&
      (memcmp(&s->record.header, seen, sizeof(owlink_store_header_t)) == 0))
  {
    *loaded = (owlink_store_load_body(&s->record.body, seen->sequence, out) == OWLINK_OK);
  }

  return read_ok;
}

/* Both slots read, the highest sequence and the current slot set from scratch, and the newest
 * valid record loaded into @p out. False: a read failed (current and highest then undefined). */
static bool owlink_store_scan(owlink_store_t *s, owlink_store_data_t *out)
{
  owlink_store_header_t seen[2];
  bool valid[2] = {false, false};
  bool have_highest = false;
  bool read_ok = true;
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

/* Fill the record from checked arguments, with @p sequence and its CRC. */
static void owlink_store_fill(owlink_store_record_t *r, const owlink_network_t *networks,
                              const owlink_bssid_t *bssids, size_t count,
                              const owlink_config_t *cfg, uint32_t sequence)
{
  owlink_store_body_t *b = &r->body;
  size_t i;

  (void)memset(r, 0, sizeof(*r));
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
    owlink_store_body_defaults(b);
  }

  b->count = (uint8_t)count;
  for (i = 0U; i < count; i++)
  {
    owlink_store_net_t *n = &b->net[i];

    owlink_store_copy_text(n->ssid, networks[i].ssid, OWLINK_SSID_MAX_LEN);
    if (networks[i].password != NULL)
    {
      owlink_store_copy_text(n->password, networks[i].password, OWLINK_PASSWORD_MAX_LEN);
      n->flags = OWLINK_STORE_NET_PASSWORD;
    }
    if (bssids != NULL)
    {
      (void)memcpy(n->bssid, bssids[i].addr, sizeof(n->bssid));
    }
  }

  (void)memcpy(r->header.magic, owlink_store_magic, sizeof(owlink_store_magic));
  r->header.version = (uint16_t)OWLINK_STORE_VERSION;
  r->header.length = (uint16_t)OWLINK_STORE_BODY_V1;
  r->header.sequence = sequence;
  r->header.crc = owlink_store_record_crc(&r->header, (const uint8_t *)b, sizeof(*b));
}

/* Read the slot back in chunks and compare it with the record. */
static bool owlink_store_verify(owlink_store_t *s, uint8_t slot)
{
  const uint8_t *expect = (const uint8_t *)&s->record;
  uint8_t chunk[OWLINK_STORE_CHUNK];
  uint32_t at = 0U;
  bool same = true;

  while (same && (at < OWLINK_STORE_RECORD_SIZE))
  {
    uint32_t n = OWLINK_STORE_RECORD_SIZE - at;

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

owlink_result_t owlink_store_save(owlink_store_t *s, const owlink_network_t *networks,
                                  const owlink_bssid_t *bssids, size_t count,
                                  const owlink_config_t *cfg)
{
  owlink_result_t result = OWLINK_ERR_NULL;

  if (s != NULL)
  {
    result = s->opened ? owlink_store_check_save(networks, bssids, count, cfg)
                       : OWLINK_ERR_NOT_INIT;
  }

  if (result == OWLINK_OK)
  {
    uint32_t sequence = s->highest + 1U;
    uint8_t target = (uint8_t)((s->current == 0) ? 1U : 0U);
    bool done;

    owlink_store_fill(&s->record, networks, bssids, count, cfg, sequence);
    done = s->backend.erase(s->backend.ctx, target) &&
           s->backend.write(s->backend.ctx, target, (const uint8_t *)&s->record,
                            OWLINK_STORE_RECORD_SIZE) &&
           owlink_store_verify(s, target);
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
  }

  return result;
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
