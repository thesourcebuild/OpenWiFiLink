/**
 * @file owlink_store.h
 * @brief The store: the networks, the whole configuration and the application's values in two
 *        slots of non-volatile storage, through a backend of four functions; a power cut in a
 *        save loses nothing.
 *
 * Open loads; save and edit write the slot that isn't current and read it back; erase forgets.
 * Each call blocks for the storage, so the application makes it, never owlink_poll(); one task
 * per store. The record and the backends: docs/storage.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_STORE_H
#define OWLINK_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The most networks a save or an edit writes and a load copies; more is OWLINK_ERR_NETWORKS. A
 *  build-wide define, 1 to 8 (docs/storage.md#how-many-networks). */
#ifndef OWLINK_STORE_NETWORKS_MAX
#if defined(ARDUINO_UNOWIFIR4)
#define OWLINK_STORE_NETWORKS_MAX 2U
#else
#define OWLINK_STORE_NETWORKS_MAX 4U
#endif
#endif
#if (OWLINK_STORE_NETWORKS_MAX < 1) || (OWLINK_STORE_NETWORKS_MAX > 8)
#error "OWLINK_STORE_NETWORKS_MAX must be 1 to 8"
#endif

/** The networks a record has room for, whatever the limit above. */
#define OWLINK_STORE_RECORD_NETWORKS 8U

/** A record's size: the 16-byte header and the 1800-byte body; a slot holds at least it. */
#define OWLINK_STORE_RECORD_SIZE 1816U

/** The values area, and the longest key and value in it, in bytes. */
#define OWLINK_STORE_VALUES_MAX 480U
#define OWLINK_STORE_KEY_MAX 15U
#define OWLINK_STORE_VALUE_MAX 63U

/** The longest inet_host and inet_path a record holds, in bytes; longer is OWLINK_ERR_CONFIG. */
#define OWLINK_STORE_HOST_MAX 253U
#define OWLINK_STORE_PATH_MAX 128U

/** Storage of two slots (0 and 1), each erased and written as a unit; false: the storage failed.
 *  The contract (erase, reads, a reopen): docs/storage.md#the-backend-contract */
typedef struct
{
  void *ctx;                                                /**< passed to every function */
  bool (*init)(void *ctx);                                  /**< at every open */
  bool (*read)(void *ctx, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len);
  bool (*write)(void *ctx, uint8_t slot, const uint8_t *data, size_t len); /**< from 0 */
  bool (*erase)(void *ctx, uint8_t slot); /**< after true the slot no longer reads as a record */
  uint32_t slot_size;                     /**< at least OWLINK_STORE_RECORD_SIZE */
} owlink_store_backend_t;

/* Internal: the record's layout, written raw (little-endian, no padding). Applications never
 * touch it; owlink_store_t holds one. docs/storage.md#the-record */
typedef struct
{
  uint8_t magic[4];  /* "OWLS" */
  uint16_t version;  /* 1: changes only if the layout must break */
  uint16_t length;   /* the body bytes this writer filled */
  uint32_t sequence; /* one up per save */
  uint32_t crc;      /* CRC-32 of bytes 0 to 11 and the body's length bytes */
} owlink_store_header_t;

typedef struct
{
  char ssid[OWLINK_SSID_MAX_LEN + 1U];         /* 1 to 32 bytes and a NUL */
  char password[OWLINK_PASSWORD_MAX_LEN + 1U]; /* 0 to 64 bytes and a NUL; unused when open */
  uint8_t bssid[6];                            /* all zero: no pin */
  uint8_t flags;                               /* bit 0: has a password (clear: open) */
} owlink_store_net_t;

typedef struct
{
  uint32_t poll_period_ms;
  uint32_t start_timeout_ms;
  uint32_t join_timeout_ms;
  uint32_t recovery_timeout_ms;
  uint32_t backoff_base_ms;
  uint32_t backoff_max_ms;
  uint32_t leave_timeout_ms;
  uint32_t scan_timeout_ms;
  uint32_t health_period_ms;
  uint32_t health_timeout_ms;
  uint32_t cooldown_ms;
  uint32_t roam_check_ms;
  uint32_t roam_scan_ms;
  uint32_t roam_scan_min_ms;
  uint32_t inet_period_ms;
  uint32_t inet_timeout_ms;
  int16_t roam_rssi_dbm;
  uint16_t inet_port;
  uint16_t inet_status;
  uint8_t jitter_pct;
  uint8_t restart_after_failures;
  uint8_t select;
  uint8_t prefer_last;
  uint8_t health_failures;
  uint8_t scan_bssid;
  uint8_t cooldown_failures;
  uint8_t roam_margin_db;
  uint8_t roam_scope;
  uint8_t inet_kind;
  uint8_t inet_failures;
  uint8_t inet_rejoin;
  uint8_t health_target[4];
  uint8_t inet_dns_server[4];
  uint8_t flags; /* bit 0: a configuration; 1: inet_host not NULL; 2: inet_path not NULL */
  uint8_t count; /* networks, 1 to 8 */
  char inet_host[OWLINK_STORE_HOST_MAX + 1U];
  char inet_path[OWLINK_STORE_PATH_MAX + 1U];
  owlink_store_net_t net[OWLINK_STORE_RECORD_NETWORKS]; /* count used; the rest zero */
  uint8_t reserved[1];                                  /* to a multiple of 4 */
  uint16_t values_len;                                  /* the pairs' bytes, 0 to 480 */
  uint8_t reserved2[2];
  char values[OWLINK_STORE_VALUES_MAX]; /* key\0value\0 pairs, sorted by key; the rest zero */
} owlink_store_body_t;

typedef struct
{
  owlink_store_header_t header;
  owlink_store_body_t body;
} owlink_store_record_t;

/** A store (static, the application's): its backend and the record a read or a save fills. */
typedef struct
{
  owlink_store_backend_t backend;
  bool opened;
  int8_t current;   /**< the slot holding the loaded or saved record; -1: none */
  uint32_t highest; /**< the highest sequence seen; a save writes one past it */
  owlink_store_record_t record;
} owlink_store_t;

/** What open loaded, or the application's defaults (static, the application's): pointers into
 *  its own text, so it is never copied, and the manager borrows it like any list. */
typedef struct
{
  owlink_network_t networks[OWLINK_STORE_NETWORKS_MAX];
  owlink_bssid_t bssids[OWLINK_STORE_NETWORKS_MAX];
  size_t count;            /**< 0: neither a record nor defaults */
  bool has_config;         /**< false: config holds the defaults */
  owlink_config_t config;
  uint32_t sequence;       /**< the record's; 0 for the defaults or nothing */
  char ssid[OWLINK_STORE_NETWORKS_MAX][OWLINK_SSID_MAX_LEN + 1U];
  char password[OWLINK_STORE_NETWORKS_MAX][OWLINK_PASSWORD_MAX_LEN + 1U];
  char inet_host[OWLINK_STORE_HOST_MAX + 1U];
  char inet_path[OWLINK_STORE_PATH_MAX + 1U];
} owlink_store_data_t;

/** The application's values, apart from the networks: key\0value\0 pairs sorted by key. */
typedef struct
{
  uint16_t len;                         /**< the pairs' bytes */
  char area[OWLINK_STORE_VALUES_MAX];
} owlink_store_values_t;

/** One value an edit sets: @p value NULL removes @p key. */
typedef struct
{
  const char *key;
  const char *value;
} owlink_store_value_t;

/** An edit's network step. */
#define OWLINK_STORE_EDIT_NONE 0U
#define OWLINK_STORE_EDIT_FIRST 1U  /**< put net first, the same SSID removed, one over dropped */
#define OWLINK_STORE_EDIT_MOVE 2U   /**< entry i to position j */
#define OWLINK_STORE_EDIT_FORGET 3U /**< remove entry i */

/** What owlink_store_edit() changes in the current record. docs/storage.md#edit */
typedef struct
{
  uint32_t sequence;               /**< the current record's, expected; 0: any */
  uint8_t op;                      /**< OWLINK_STORE_EDIT_* */
  uint8_t i;                       /**< _MOVE: from; _FORGET: which */
  uint8_t j;                       /**< _MOVE: to */
  const owlink_network_t *net;     /**< _FIRST */
  const owlink_bssid_t *bssid;     /**< _FIRST: its pin; NULL: none */
  const owlink_store_value_t *set; /**< applied in order after the network step; NULL: none */
  uint8_t set_count;               /**< 0 to 16 */
  const char *const *keep;         /**< keys make_room never removes; NULL: none */
  uint8_t keep_count;              /**< 0 to 16 */
  bool make_room;                  /**< no room: keys in neither set nor keep removed, last first */
} owlink_store_edit_t;

/** Fill @p out with the application's defaults through owlink_store_data_fill(), and nothing
 *  else (no store function: no recursion). docs/storage.md#defaults */
typedef owlink_result_t (*owlink_store_default_fn)(void *user, owlink_store_data_t *out);

/** Open @p s on @p backend (copied) and load the newest valid record into @p out; with none,
 *  OWLINK_ERR_NO_ENTRY and @p load_default's defaults (NULL: none). docs/storage.md#open */
owlink_result_t owlink_store_open(owlink_store_t *s, const owlink_store_backend_t *backend,
                                  owlink_store_default_fn load_default, void *user,
                                  owlink_store_data_t *out);

/** Read the open store's slots again into @p out, as open does but without init() or defaults;
 *  a failed read leaves the store open as it was. docs/storage.md#reload */
owlink_result_t owlink_store_reload(owlink_store_t *s, owlink_store_data_t *out);

/** Check @p count networks and @p cfg as a save does, then copy them into @p out (which they
 *  must not point into); *out empty on an error. docs/storage.md#defaults */
owlink_result_t owlink_store_data_fill(owlink_store_data_t *out, const owlink_network_t *networks,
                                       const owlink_bssid_t *bssids, size_t count,
                                       const owlink_config_t *cfg);

/** Save @p count networks (@p bssids NULL: no pins) and @p cfg (NULL: none) into the slot that
 *  isn't current, read back; the current record's values are kept. docs/storage.md#save */
owlink_result_t owlink_store_save(owlink_store_t *s, const owlink_network_t *networks,
                                  const owlink_bssid_t *bssids, size_t count,
                                  const owlink_config_t *cfg);

/** Apply @p e to the current record and save it as save does; on success fill @p out and @p vout
 *  (either NULL: not wanted), else leave them untouched. docs/storage.md#edit */
owlink_result_t owlink_store_edit(owlink_store_t *s, const owlink_store_edit_t *e,
                                  owlink_store_data_t *out, owlink_store_values_t *vout);

/** The current record's values into @p out (NULL: only the result); empty on anything but
 *  OWLINK_OK. docs/storage.md#values */
owlink_result_t owlink_store_read_values(owlink_store_t *s, owlink_store_values_t *out);

/** @p key's value in @p v, or NULL when absent ("" is an empty value). */
const char *owlink_store_value(const owlink_store_values_t *v, const char *key);

/** Erase both slots, the current one last. docs/storage.md#erase */
owlink_result_t owlink_store_erase(owlink_store_t *s);

/* Internal, for the tests: zlib's CRC-32, continued from @p crc (0 to start). */
uint32_t owlink_store_crc32(uint32_t crc, const uint8_t *data, size_t len);

/* Internal, shared with the handler: @p len bytes of UTF-8 as RFC 3629 defines it. */
bool owlink_store_utf8(const char *text, size_t len);

/* Internal, shared with the handler: a key of 1 to 15 bytes of a-z, 0-9 and _. */
bool owlink_store_key_ok(const char *key);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_STORE_H */
