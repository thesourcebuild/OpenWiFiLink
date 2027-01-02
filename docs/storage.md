# OpenWiFiLink store

Back to the [README](../README.md).

The store keeps a list of networks (SSID, password or open, an optional pin to an access point;
4 by default, [How many networks](#how-many-networks)), the whole `owlink_config_t` and the
application's own values (short texts by key, such as a setup page's extra fields:
[Values](#values)) in non-volatile storage, so a board can boot from what was saved instead of
what was compiled in. A power cut in the middle of a save loses nothing: the record saved before
stays loadable. The [provisioning handler](provisioning.md) writes through it.

- `src/extensions/storage/owlink_store.{h,c}`: the store itself, plain C99 with static memory,
  the same on every platform.
- A **backend** reaches the storage through four functions (init, read, write, erase). Each
  platform has one for its own storage, and the application can write its own for an SD card,
  an SPI flash, an I²C EEPROM or an FRAM ([the backend contract](#the-backend-contract)).
- The MicroPython twin is `micropython/owlink_store.py`, with a file backend
  ([MicroPython](#micropython)).

Contents: [Using the store](#using-the-store) · [Functions](#functions) · [Edit](#edit) ·
[Values](#values) · [Defaults](#defaults) · [Applying a save](#applying-a-save) ·
[How many networks](#how-many-networks) · [Two slots and power cuts](#two-slots-and-power-cuts)
· [Blocking, wear and security](#blocking-wear-and-security) · [Backends](#backends) ·
[The backend contract](#the-backend-contract) · [The record](#the-record) ·
[MicroPython](#micropython) · [Building it in](#building-it-in)

## Using the store

Open the store at boot: it loads the newest valid record, or with nothing saved hands back the
application's defaults. Either way the result is ready for the manager:

```c
#include "owlink.h"
#include "extensions/storage/owlink_store.h"

static owlink_store_t s_store;
static owlink_store_data_t s_data; /* what the manager runs with: it borrows this */
static owlink_t s_wifi;

/* The application's defaults: used while nothing is saved, never saved by the store. */
static owlink_result_t app_owlink_store_load_default(void *user, owlink_store_data_t *out)
{
  static const owlink_network_t networks[1] = {{"MyNetwork", "MyPassword"}};

  (void)user;
  return owlink_store_data_fill(out, networks, NULL, 1U, NULL);
}

static owlink_result_t start_wifi(const owlink_port_t *port, const owlink_store_backend_t *backend)
{
  owlink_result_t result = owlink_store_open(&s_store, backend, app_owlink_store_load_default,
                                             NULL, &s_data);

  /* OWLINK_OK: a saved record. OWLINK_ERR_NO_ENTRY: nothing saved, s_data holds the defaults.
   * Anything else: the store can't be used; take the defaults without it. */
  if ((result != OWLINK_OK) && (result != OWLINK_ERR_NO_ENTRY))
  {
    (void)app_owlink_store_load_default(NULL, &s_data);
  }
  /* With a configuration of its own, an application passes s_data.has_config ? &s_data.config
   * : &app_config here (Applying a save). */
  return owlink_init_networks_bssid(&s_wifi, port, &s_data.config, s_data.networks,
                                    s_data.bssids, s_data.count);
}
```

Saving new credentials (from a setup page, a serial command, a provisioning step) is one call:

```c
static owlink_result_t remember(const owlink_network_t *networks, size_t count,
                                const owlink_config_t *cfg)
{
  return owlink_store_save(&s_store, networks, NULL, count, cfg); /* blocks for the storage */
}
```

The backend comes from the platform: `owlink_store_pico_flash()` on the Pico SDK,
`owlink_store_nvs()` on ESP-IDF, `owlink_store_arduino()` on every Arduino board
([Backends](#backends)). The examples show it all, with `s` and `e` typed on the serial console
to save and to erase: [examples/pico/storage](../examples/pico/storage),
[examples/arduino/storage](../examples/arduino/storage) and
[examples/micropython/store_basic.py](../examples/micropython/store_basic.py).

## Functions

The functions return an `owlink_result_t` ([Results](api.md#results)); each is checked in the
order below, and the first check that fails gives the result. None takes a lock: one task uses
a store, never an interrupt. They block for the storage, so call them from the application's
task, not from `owlink_poll()`'s event callback.

### Open

```c
owlink_result_t owlink_store_open(owlink_store_t *s, const owlink_store_backend_t *backend,
                                  owlink_store_default_fn load_default, void *user,
                                  owlink_store_data_t *out);
```

Opens `s` on `backend` (copied into `s`) and loads the newest valid record into `out`.

1. `s`, `backend` or `out` NULL → `OWLINK_ERR_NULL`; a non-NULL `s` is left closed and a
   non-NULL `out` empty.
2. A backend function NULL, or `slot_size` below `OWLINK_STORE_RECORD_SIZE` (1816) →
   `OWLINK_ERR_PORT`.
3. `init()` false, or a read that fails → `OWLINK_ERR_STORAGE`; the callback isn't called.
4. A valid record → `OWLINK_OK`: `out` holds it (its first `OWLINK_STORE_NETWORKS_MAX` networks,
   [How many networks](#how-many-networks)), `out->sequence` its number (1 for the first save).
5. No valid record → `OWLINK_ERR_NO_ENTRY`, and the store is **open** (a save works next). With
   `load_default` given it is called once: its `OWLINK_OK` leaves the defaults in `out`
   (`count` 1 to `OWLINK_STORE_NETWORKS_MAX`, `sequence` 0); any other result leaves `out` empty
   (`count` 0). With `load_default` NULL, `out` is empty.

So the codes keep one meaning each: `OWLINK_ERR_NULL`, `OWLINK_ERR_PORT` and
`OWLINK_ERR_STORAGE` leave the store closed; `OWLINK_OK` is a record; `OWLINK_ERR_NO_ENTRY` is
nothing saved, the store open, and `out->count` says whether the defaults arrived. On every
result but `OWLINK_OK`, `out->sequence` is 0. `user` is passed to the callback untouched.

`out` is an `owlink_store_data_t`: the networks, their pins, `count`, `has_config` (false: the
default configuration), `config`, `sequence`, and the text the pointers point into. The manager
borrows it like any list ([Storage](api.md#owlink_set_network)): keep it static, never copy it
(the copy's pointers would point into the original), and keep it unchanged while the manager
uses it. The record's values aren't in it: [`owlink_store_read_values()`](#values) reads them.

### Save

```c
owlink_result_t owlink_store_save(owlink_store_t *s, const owlink_network_t *networks,
                                  const owlink_bssid_t *bssids, size_t count,
                                  const owlink_config_t *cfg);
```

Saves `count` networks (`bssids` NULL: no pins) and `cfg` (NULL: no configuration; a load then
gives the defaults with `has_config` false) into the slot that isn't current, then reads it back.
The current record's [values](#values) are kept as they are: a save never changes them.

1. `s` NULL → `OWLINK_ERR_NULL`; not opened → `OWLINK_ERR_NOT_INIT`.
2. `networks` NULL → `OWLINK_ERR_NULL`; `count` 0 or above `OWLINK_STORE_NETWORKS_MAX` (4 by
   default, [How many networks](#how-many-networks)) → `OWLINK_ERR_NETWORKS`.
3. Each entry in turn, as [`owlink_networks_check()`](api.md#owlink_networks_check):
   `OWLINK_ERR_SSID`, `OWLINK_ERR_PASSWORD`, `OWLINK_ERR_BSSID`.
4. `cfg`: [`owlink_config_check()`](api.md#owlink_config_check), and an `inet_host` above 253 or
   an `inet_path` above 128 bytes (also with the internet probe off) → `OWLINK_ERR_CONFIG`.
5. The current record is read whole and checked again, for its values; if it fails now, both
   slots are read as [reload](#reload) reads them and the newer valid record is used. A read
   that fails → `OWLINK_ERR_STORAGE`, nothing written. With no valid record, the new one has no
   values.
6. The erase, the write or the read-back fails, or the read-back differs →
   `OWLINK_ERR_STORAGE`, after one more erase of that slot. The current record is untouched and
   stays current.
7. `OWLINK_OK`: the new record is current, its sequence one past the highest seen (never 0:
   after 0xFFFFFFFF comes 1).

A port's own checks (`OWLINK_ERR_UNSUPPORTED`: an open network or a pin it can't join) come at
`owlink_init_networks_bssid()`, since the store knows no port. Nothing is written before every
check passed. Saving the networks the store loaded is fine: save never writes `out`.

### Edit

```c
owlink_result_t owlink_store_edit(owlink_store_t *s, const owlink_store_edit_t *e,
                                  owlink_store_data_t *out, owlink_store_values_t *vout);
```

Changes the current record in one save: a step on its networks (one put first, one moved, one
forgotten), then values set or removed. It reads the current record whole (as save does, step
5), applies `e` to it, and saves it into the slot that isn't current and reads it back, as save
does; the configuration, the other networks with their pins and the values `e` doesn't name stay
as they were. On `OWLINK_OK` it fills `out` (as a load of the new record would) and `vout` (its
values), each unless NULL, from the record in RAM, with no further read; on any other result both
are untouched. As with open, `out` must not be a list the manager is using.

```c
typedef struct
{
  const char *key;
  const char *value; /* NULL: remove the key */
} owlink_store_value_t;

typedef struct
{
  uint32_t sequence;               /* the current record's, expected; 0: any */
  uint8_t op;                      /* OWLINK_STORE_EDIT_NONE, _FIRST, _MOVE or _FORGET */
  uint8_t i;                       /* _MOVE: from; _FORGET: which */
  uint8_t j;                       /* _MOVE: to */
  const owlink_network_t *net;     /* _FIRST */
  const owlink_bssid_t *bssid;     /* _FIRST: its pin; NULL: none */
  const owlink_store_value_t *set; /* applied in order after the network step; NULL: none */
  uint8_t set_count;               /* 0 to 16 */
  const char *const *keep;         /* keys make_room never removes; NULL: none */
  uint8_t keep_count;              /* 0 to 16 */
  bool make_room;                  /* no room: keys in neither set nor keep removed, last first */
} owlink_store_edit_t;
```

- **The network step** (`op`), on the list by position, never by name:
  - `OWLINK_STORE_EDIT_NONE`: none, for an edit of values only.
  - `OWLINK_STORE_EDIT_FIRST`: `net` (with `bssid`'s pin) put first; a network with the same SSID
    is removed from where it was, and with the list at the limit and no such network, the last
    one is dropped. With nothing stored, the new record holds that network alone, no
    configuration, and no values but `set`'s.
  - `OWLINK_STORE_EDIT_MOVE`: entry `i` moved to position `j`, with its pin; the ones between
    shift by one.
  - `OWLINK_STORE_EDIT_FORGET`: entry `i` removed.

  A record with more networks than `OWLINK_STORE_NETWORKS_MAX` (from a build with a higher
  limit) keeps only its first ones in an edit.
- **The values:** each `set` entry in turn removes its key and, with a value, adds it in key order.
  When a value doesn't fit in the 480 bytes, `make_room` removes the keys in neither `set` nor
  `keep`, the last in key order first, until it fits; without `make_room`, or with none left, the
  edit fails.
- **`sequence`:** not 0, the edit applies only to the record with that sequence (the `sequence`
  of the load or edit that gave the list shown), so a page shown before another save can't
  change the newer list. 0: whatever is current.

The checks, in order:

1. `s` or `e` NULL, `OWLINK_STORE_EDIT_FIRST` without `net`, `set` NULL with a `set_count`, or
   `keep` NULL with a `keep_count` → `OWLINK_ERR_NULL`.
2. Not opened → `OWLINK_ERR_NOT_INIT`.
3. `op` above `OWLINK_STORE_EDIT_FORGET`, or `set_count` or `keep_count` above 16 →
   `OWLINK_ERR_CONFIG`.
4. `OWLINK_STORE_EDIT_FIRST`: `net` and its pin as
   [`owlink_networks_check()`](api.md#owlink_networks_check) checks one network:
   `OWLINK_ERR_SSID`, `OWLINK_ERR_PASSWORD`, `OWLINK_ERR_BSSID`.
5. A `set` key or value, or a `keep` key, that breaks [the values' rules](#values) →
   `OWLINK_ERR_CONFIG`.
6. The current record read as save reads it: a read that fails → `OWLINK_ERR_STORAGE`.
7. `sequence` not 0, and nothing current or another sequence current → `OWLINK_ERR_STALE`.
8. Nothing current and `op` isn't `OWLINK_STORE_EDIT_FIRST` → `OWLINK_ERR_NO_ENTRY`.
9. The network step: `i` or `j` past the list → `OWLINK_ERR_CONFIG`; forgetting the only
   network → `OWLINK_ERR_NETWORKS` (a record holds at least one: [erase](#erase) instead).
10. A value that doesn't fit → `OWLINK_ERR_CONFIG`; the edited record is then checked as a load
    checks one, and one that fails → `OWLINK_ERR_CONFIG`.
11. The erase, the write or the read-back fails → `OWLINK_ERR_STORAGE`, as save.
12. `OWLINK_OK`: the new record is current.

### Values

```c
typedef struct
{
  uint16_t len;                       /* the pairs' bytes */
  char area[OWLINK_STORE_VALUES_MAX]; /* key\0value\0 pairs, sorted by key */
} owlink_store_values_t;

owlink_result_t owlink_store_read_values(owlink_store_t *s, owlink_store_values_t *out);
const char *owlink_store_value(const owlink_store_values_t *v, const char *key);
```

Beside the networks and the configuration, a record holds the application's values: up to 480
bytes (`OWLINK_STORE_VALUES_MAX`) of key and value pairs, such as a device name or an MQTT server
from the setup page's extra fields ([provisioning](provisioning.md)).

- **A key** is 1 to 15 bytes of `a` to `z`, `0` to `9` and `_`; **a value** 0 to 63 bytes of UTF-8
  as RFC 3629 defines it (no overlong forms, no surrogates, nothing above U+10FFFF), without a
  NUL. A pair takes its key's and its value's bytes and 2 NULs, so 6 pairs of the longest always
  fit (6 × 80 = 480).
- **Only [`owlink_store_edit()`](#edit) changes them**; a save keeps them, and an erase forgets them
  with the rest. They are stored in plain text, as the passwords are.
- **They live apart from `owlink_store_data_t`**: an application that wants them keeps an
  `owlink_store_values_t` (482 bytes) of its own.

`owlink_store_read_values()` reads the current record whole, as save does (step 5), and copies
its values into `out` (NULL: only the result):

1. A non-NULL `out` is emptied first; it stays empty on every result but `OWLINK_OK`.
2. `s` NULL → `OWLINK_ERR_NULL`; not opened → `OWLINK_ERR_NOT_INIT`.
3. A read that fails → `OWLINK_ERR_STORAGE`.
4. Nothing current → `OWLINK_ERR_NO_ENTRY`: nothing stored, so no values.
5. `OWLINK_OK`: `out` holds them (`len` 0: a record without values).

`owlink_store_value()` gives `key`'s value, a string pointing into `v`, or NULL when `v` holds no
such key (also for a NULL `v` or `key`); "" is a value that is empty. It reads only `v`, so any
task may call it:

```c
static owlink_store_values_t s_values;

static const char *device_name(void)
{
  const char *name = NULL;

  if (owlink_store_read_values(&s_store, &s_values) == OWLINK_OK)
  {
    name = owlink_store_value(&s_values, "name");
  }
  return (name != NULL) ? name : "board";
}

/* Values are stored with the networks: with nothing saved this gives OWLINK_ERR_NO_ENTRY. */
static owlink_result_t set_device_name(const char *name)
{
  owlink_store_value_t v = {"name", name};
  owlink_store_edit_t e;

  (void)memset(&e, 0, sizeof(e)); /* sequence 0: any; OWLINK_STORE_EDIT_NONE */
  e.set = &v;
  e.set_count = 1U;
  return owlink_store_edit(&s_store, &e, NULL, &s_values);
}
```

### Erase

```c
owlink_result_t owlink_store_erase(owlink_store_t *s);
```

Forgets both slots, the networks, the configuration and the values: a factory reset. `s` NULL →
`OWLINK_ERR_NULL`; not opened →
`OWLINK_ERR_NOT_INIT`; then the slot that isn't current is erased, and the current one last
(with nothing current, slot 0 then slot 1). The first erase that fails → `OWLINK_ERR_STORAGE`,
the rest not erased. Else `OWLINK_OK`, nothing current, and the next open gives
`OWLINK_ERR_NO_ENTRY` (and the defaults).

### Reload

```c
owlink_result_t owlink_store_reload(owlink_store_t *s, owlink_store_data_t *out);
```

Reads the open store's slots again into `out`, as open reads them, with the same backend but
without `init()` and without the defaults: what the store holds now, after another part of the
application saved or erased. The [provisioning handler](provisioning.md) reloads at its init, and
when an edit finds the list changed (`OWLINK_ERR_STALE`) or an erase fails; its writes are
[edits](#edit), which read the current record themselves.

1. `s` or `out` NULL → `OWLINK_ERR_NULL`; a non-NULL `out` is emptied.
2. Not opened → `OWLINK_ERR_NOT_INIT`, `out` empty.
3. A read that fails → `OWLINK_ERR_STORAGE`, `out` empty, and unlike open the store **stays
   open** with its current slot and highest sequence as they were, so the next save writes the
   slot it would have.
4. A valid record → `OWLINK_OK`; no valid record → `OWLINK_ERR_NO_ENTRY` (the store open,
   nothing current). The current slot is then set as open sets it. The highest sequence is
   kept, never lowered (it takes the slots' highest only when that is later), so a save after
   an erase or a lost slot still writes a sequence not used since the store opened. Save, edit
   and `owlink_store_read_values()`, when they read both slots again, keep it the same way.

### Defaults

```c
typedef owlink_result_t (*owlink_store_default_fn)(void *user, owlink_store_data_t *out);

owlink_result_t owlink_store_data_fill(owlink_store_data_t *out, const owlink_network_t *networks,
                                       const owlink_bssid_t *bssids, size_t count,
                                       const owlink_config_t *cfg);
```

`owlink_store_open()` calls the application's function (named `app_owlink_store_load_default()`
in the examples; any name works, since the store takes a pointer) when nothing valid is saved.
It runs inside open, in the caller's task, and calls no store function but
`owlink_store_data_fill()` on `out`: never `owlink_store_open()` on any store, which would be
recursion. It returns `OWLINK_OK`, or a failure code of its own (its reason is its own to report,
through `user` for one).

`owlink_store_data_fill()` checks its arguments exactly as a save does (`out` NULL →
`OWLINK_ERR_NULL` first, then the save's steps 2 to 4) and copies them into `out`:
each SSID and password into `out`'s own text (a NULL password stays NULL), the pins (`bssids`
NULL: none), the configuration with its strings (`cfg` NULL: the defaults, `has_config` false),
`count`, and `sequence` 0. So the caller's arrays and strings may be locals that end with the
call; they must not point into `out`, which is emptied before the copy. On an error `out` is
empty. It touches nothing but `out`, so any task may call it.

**The store never saves the defaults.** They stay what the firmware says until something real
is saved: new firmware with new defaults reaches every board that never saved, and
`owlink_store_erase()` is a factory reset. An application that wants them stored on the first
boot saves them itself:

```c
static void save_first_boot(owlink_result_t opened)
{
  if ((opened == OWLINK_ERR_NO_ENTRY) && (s_data.count > 0U))
  {
    (void)owlink_store_save(&s_store, s_data.networks, s_data.bssids, s_data.count,
                            s_data.has_config ? &s_data.config : NULL);
  }
}
```

## Applying a save

- **At boot:** open, then initialise the manager from `out` ([Using the store](#using-the-store)),
  with `out.has_config ? &out.config : &app_config` as its configuration: a record saved without
  a configuration (a [provisioning](provisioning.md) save on a board that had none, for one)
  loads `has_config` false and the library's defaults, which aren't the firmware's own.
- **While running:** after a save, give the manager the same networks with
  [`owlink_set_networks_bssid()`](api.md#owlink_set_networks_bssid), from arrays the application
  keeps; the manager takes them at its next due poll. A configuration change takes effect at the
  next boot, since the manager reads its configuration at `owlink_init()`.
- The `owlink_store_data_t` the manager was initialised from stays borrowed for the manager's
  life (its configuration's `inet_host` and `inet_path` point into it): don't open a store into
  it again while the manager runs. Reload or edit into another one, and give the manager that.
- **The values** are the application's to apply: read them with
  [`owlink_store_read_values()`](#values) at boot and after an edit (`vout`).

## How many networks

`OWLINK_STORE_NETWORKS_MAX` is how many networks a save or an edit writes and a load copies: 1 to
8 (`#error` outside), **4 by default, 2 on the UNO R4 WiFi** (`ARDUINO_UNOWIFIR4`). It sizes
`owlink_store_data_t`, 112 bytes a network on a Cortex-M0+ (732 bytes at 2, 956 at 4, 1404 at 8;
on x86-64 768, 1008 and 1488), so it is **build-wide**, the same in every file: a CMake cache
variable (`-DOWLINK_STORE_NETWORKS_MAX=8`, which the library's CMake and the ESP-IDF component
pass on only when set), a compile definition on a Pico SDK application's target, or an arduino-cli
build property (`compiler.c.extra_flags` and `compiler.cpp.extra_flags`), never a `#define` in
one file ([the switches](provisioning.md#the-switches)).

- **The record always has room for 8** (`OWLINK_STORE_RECORD_NETWORKS`), whatever the limit, so
  every build and the MicroPython twin read the same record: a record with 1 to 8 networks is
  valid (all of them checked), and a load copies its first `OWLINK_STORE_NETWORKS_MAX`, the ones
  tried first. An edit drops the rest before its own step.
- **More than the limit** in a save or in `owlink_store_data_fill()` → `OWLINK_ERR_NETWORKS`. The
  manager's own limit (`OWLINK_NETWORKS_MAX`, 255) doesn't change.
- **`owlink_store_t`** holds one record (1816 bytes) whatever the limit: 1848 bytes on a
  Cortex-M0+, 1872 on x86-64.

## Two slots and power cuts

The store uses two slots of the backend, and each save alternates between them:

1. It writes the new record into the slot that isn't current, with a sequence number one past the
   highest seen.
2. It reads that slot back and compares it byte by byte.
3. Only then is the new slot current. The other slot still holds the previous record.

At open, the store checks both slots (the header and a CRC-32 over the whole record, then the
contents) and loads the valid one with the later sequence; it reads the chosen body a second time
and checks its CRC again, since a half-erased NOR cell can read differently twice. If the newer
record is damaged, the older one loads.

- **A power cut during a save** never touches the current record, so the board boots with the
  previous one; the half-written slot fails its CRC.
- **After `OWLINK_ERR_STORAGE` from a save,** the old record stays current, and the store erased
  the half-written slot again. If that second erase failed too while the new record was written
  whole (a flash call that timed out after it ran), the next open loads the new record.
- **A power cut during `owlink_store_erase()`** leaves the current record, since it is erased
  last: as if the erase hadn't happened.
- **The fallback is one save older:** if the newest record were damaged after a successful save
  (a flash fault months later), the board would boot with the previous settings. Save, edit and
  `owlink_store_read_values()` read the current record whole again first; one that fails its
  checks by then sends them to the older record, as open would.
- A record a newer firmware wrote is read as far as this firmware knows it
  ([The record](#the-record)); a slot that fails a check is skipped, and the next save outranks it
  (its sequence counts), replacing it then or at the save after.

## Blocking, wear and security

**Blocking.** Open and `owlink_store_read_values()` only read. A save or an edit reads the
current record, erases the other slot, writes the 1816-byte record and reads it back; erase erases
both slots. While a flash sector is erased, the chip can't run code from it.

| Platform | A save | Measured |
|---|---|---|
| Pico W (Pico SDK), bare metal | 31 to 33 ms with the earlier 1332-byte record; the sector erase alone 28.5 ms, the longest window with interrupts off (each page program, 8 of 256 bytes for the 1816-byte record, is a short one). From the setup page, a write took about 45 ms and Forget all (both slots erased) about 70 ms | yes, on a Pico W |
| Pico W, FreeRTOS SMP | 36 to 38 ms with the earlier 1332-byte record; the other core paused 28 to 30 ms (it runs nothing from flash meanwhile) | yes |
| Pico W, the flash's datasheet | a 4 KB sector erase typically 45 ms, at most 400 ms (W25Q16JV) | no |
| ESP32 (NVS) | a 4 KB sector erase of the module's SPI flash, typically 35 to 45 ms on common parts (GigaDevice GD25Q16E, Boya BY25Q32ES), with NVS's own page compaction when it runs; NVS pauses the other CPU and non-IRAM interrupts meanwhile | no |
| UNO R4 (RA4M1 data flash) | two 1 KB block erases, typically 6.4 ms each (at most 237 ms), and 1816 bytes at typically 42 µs each: about 90 ms; code flash stays readable | no |

Wi-Fi stays up through it: three saves while connected left the Pico W's link up. Call the
store from the application's task when credentials change, not in a loop.

**Wear.** Each save erases one slot, and the slots take turns. Flash sectors last about 100,000
erases (the W25Q16JV, and the RA4M1's data flash at least 100,000 per block); NVS spreads its
writes over its pages. Save on a change, never periodically.

**Security.** The record holds the passwords and the values in plain text, guarded only by a CRC
against damage, not against reading:

- **ESP-IDF NVS is encrypted when its partition is:** with `CONFIG_NVS_ENCRYPTION` (flash
  encryption or the HMAC scheme), `nvs_flash_init()` encrypts "nvs"; another partition is
  encrypted when the application initialises it with `nvs_flash_secure_init_partition()`. The
  backend changes nothing.
- **Everywhere else** (the Pico SDK and arduino-pico flash, the UNO R4's data flash, the Arduino
  ESP32 core, whose NVS isn't encrypted, MicroPython's files), anyone with the board can read
  them: `picotool save`, `esptool read_flash` or a debugger.

## Backends

| Platform | Call | Where | Slot |
|---|---|---|---|
| Pico SDK (Pico W, Pico 2 W) | `owlink_store_pico_flash(&backend, &ctx, offset)` | two 4 KB flash sectors at `offset` | 4096 |
| ESP-IDF, Arduino ESP32 | `owlink_store_nvs(&backend, &ctx, partition)`; on Arduino `owlink_store_arduino(&backend)` | NVS blobs `slot0`, `slot1` in namespace `owlink` | 2048 |
| arduino-pico | `owlink_store_arduino(&backend)` | the two 4 KB sectors below the file system | 4096 |
| UNO R4 WiFi | `owlink_store_arduino(&backend)` | the first 4 KB of the 8 KB data flash | 2048 |
| MicroPython | `owlink_store.FileBackend(prefix="owlink")` | files `owlink.0`, `owlink.1` | 2048 |

Each backend file compiles to nothing on the other platforms.

### Pico SDK

`src/extensions/storage/pico_sdk/owlink_store_pico_flash.{h,c}`: link the INTERFACE library
`owlink_store_pico` beside `owlink_pico_w` (it brings the store, the backend, `pico_flash` and
`hardware_flash`).

```c
static owlink_store_pico_flash_t s_flash;

static owlink_result_t pico_backend(owlink_store_backend_t *backend)
{
  return owlink_store_pico_flash(backend, &s_flash, OWLINK_STORE_PICO_FLASH_OFFSET);
}
```

- **The region:** `OWLINK_STORE_PICO_FLASH_OFFSET` is the two sectors below the end of the flash
  that BTstack's flash bank (8 KB, kept free whether used or not) and, on the RP2350, the sector
  the SDK reserves take: 0x1FC000 on a 2 MB Pico W, 0x3FB000 on a 4 MB Pico 2 W
  (`OWLINK_STORE_PICO_FLASH_RESERVED` changes what is kept free). Another `offset` must be
  sector-aligned, after the program's end (`__flash_binary_end`) and inside the flash, else
  `OWLINK_ERR_CONFIG`; the setup touches no flash. Loading a new program with picotool writes
  only its own sectors, so the record survives a reflash.
- **The flash calls:** each erase and each 256-byte page runs through `flash_safe_execute()`,
  with interrupts off around that one operation; the last page is padded with 0xFF. Reads go
  through the uncached XIP alias, so a read sees the flash, not the 16 KB XIP cache. An image run
  from an RP2350 partition with address translation isn't supported.
- **The other core:** `flash_safe_execute()` pauses it, waiting up to
  `ctx.lockout_timeout_ms` (`OWLINK_STORE_PICO_FLASH_LOCKOUT_MS`, 500 ms, with interrupts on)
  for it to stop:
  - **Bare metal with core 1 running:** core 1 calls `flash_safe_execute_core_init()` at its
    start.
  - **FreeRTOS SMP:** the SDK's lockout task does it, which needs `configUSE_CORE_AFFINITY` and
    `configSUPPORT_DYNAMIC_ALLOCATION` 1 (the SDK stops the build without the first, the backend
    without the second). Save and erase from a task once the scheduler runs: before it the
    backend refuses them (false: the store gives `OWLINK_ERR_STORAGE`), since a lockout then
    would leave the SDK's task behind. That check needs `INCLUDE_xTaskGetSchedulerState` or
    `configUSE_TIMERS` 1. Around each flash call the calling task runs at
    `configMAX_PRIORITIES - 1`, so nothing preempts the handshake while the other core waits,
    and gets its base priority back after (`INCLUDE_vTaskPrioritySet` and
    `INCLUDE_uxTaskPriorityGet` 1, and `configUSE_MUTEXES` for the base priority).
    `examples/pico/freertos/FreeRTOSConfig.h` has every one of these.
  - **A lockout that times out on entry** under FreeRTOS SMP leaves the SDK's task spinning at
    the top priority on the other core until a reboot. The backend then refuses every later
    erase and write (`ctx.latched`), rather than leave more. Other timeouts fail only that call.
  - **The SDK refuses** (`PICO_ERROR_NOT_PERMITTED`, and an assert in debug builds) with FreeRTOS
    on one core (RP2040 or RP2350), and on bare metal that links `pico_multicore` without core 1
    calling `flash_safe_execute_core_init()`. Defining `PICO_FLASH_ASSUME_CORE1_SAFE=1` fixes
    each, when core 1 never runs from flash or isn't used.

### ESP-IDF NVS

`src/extensions/storage/esp_idf/owlink_store_nvs.{h,c}`, in the ESP-IDF component (which now
needs `nvs_flash`, privately) and compiled by the Arduino ESP32 core.

```c
static owlink_store_nvs_t s_nvs;

static owlink_result_t nvs_backend(owlink_store_backend_t *backend)
{
  return owlink_store_nvs(backend, &s_nvs, NULL); /* NULL: the "nvs" partition */
}
```

- **The partition is the application's to initialise first:** "nvs" through `nvs_flash_init()`
  (as Wi-Fi needs it anyway; the Arduino core does it), another through
  `nvs_flash_init_partition()`, or `nvs_flash_secure_init_partition()` to encrypt it. Otherwise
  `init()` fails and open gives `OWLINK_ERR_STORAGE`. `partition` is kept as a pointer.
- **Reads** come from a 2 KB cache, since NVS reads a blob only whole; a missing key reads as
  erased, and so does a blob longer than 2 KB (it can't be a record here): the slot is invalid and
  the next save replaces it. A write and an erase commit and empty the cache, so a save's
  read-back reads NVS again. A reopen keeps the open handle.

### Arduino

`src/extensions/storage/arduino/owlink_store_arduino.h` declares one call for every board,
`owlink_store_arduino(&backend)` (its context static; a second call gives the same backend). A
sketch includes `<owlink_arduino.h>` first, since the IDE finds a library only by a header
directly in its `src/`, then the store's headers by their paths from `src/`:

```c
#include <owlink_arduino.h>
#include "extensions/storage/owlink_store.h"
#include "extensions/storage/arduino/owlink_store_arduino.h"
```

- **ESP32:** NVS's default partition, as above (not encrypted: the core doesn't turn NVS
  encryption on).
- **arduino-pico** (`owlink_store_rp2040.cpp`, Pico W and Pico 2 W): the two 4 KB sectors below
  the file system the flash menu reserves (below the EEPROM sector when it reserves none);
  `OWLINK_ERR_CONFIG` when the sketch reaches them. Each erase and page goes as the core's own
  `EEPROM.commit()` does: interrupts off (not under FreeRTOS) and the other core idle, for that
  operation. Reads use the uncached alias. On a 2 MB board this region (0x1FD000 to 0x1FEFFF
  with no file system) overlaps the Pico SDK backend's default (0x1FC000 to 0x1FDFFF): a board
  that switches between a Pico SDK program and an arduino-pico sketch should be erased first,
  or one may load the other's record (the format is the same).
- **UNO R4 WiFi** (`owlink_store_unor4.cpp`): the first 4 KB of the 8 KB data flash, through the
  core's `DataFlashBlockDevice`, whose `read()`, `program()` and `erase()` each open and close
  the driver. The backend never calls its `init()`, which leaves the driver open, after which
  `read()` fails and `erase()` erases nothing (renesas_uno 1.6.0), and it erases block by block,
  since `erase()` with a longer size erases only the first block. The core's EEPROM library uses
  the same data flash: use one or the other.

## The backend contract

A backend for other storage is an `owlink_store_backend_t`:

```c
typedef struct
{
  void *ctx;                                                /* passed to every function */
  bool (*init)(void *ctx);                                  /* at every open */
  bool (*read)(void *ctx, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len);
  bool (*write)(void *ctx, uint8_t slot, const uint8_t *data, size_t len); /* from 0 */
  bool (*erase)(void *ctx, uint8_t slot);
  uint32_t slot_size;                                       /* at least 1816 */
} owlink_store_backend_t;
```

- Two slots, 0 and 1, each erased and written as a unit, never touching the other.
- **false means the storage failed** (the store gives `OWLINK_ERR_STORAGE`).
- **`init()`** runs at every open, also again on the same context: set up only what isn't yet.
- **`erase()`, once true, leaves the slot no longer readable as a record:** at least its first 16
  bytes (the header) must change, to 0xFF on flash. An FRAM or EEPROM backend writes 16 bytes of
  0xFF; a file backend removes the file.
- **`read()`** of bytes never written since the erase returns true with any content (0xFF on
  flash). The store reads within the slot only, in pieces of 1 to 1800 bytes: the 16-byte
  header, the 1800-byte body, and 32-byte chunks for a newer record's tail and a save's
  read-back (each may end in a shorter one).
- **`write()`** comes only after that slot's `erase()`, once per save or edit, from offset 0,
  with at most `slot_size` bytes (the whole 1816-byte record today), from RAM.

A backend for an external SPI NOR flash, with 4 KB sectors, might look like this (the `spi_flash_`
functions are the application's driver, here declared only):

```c
#include "extensions/storage/owlink_store.h"

/* The application's SPI NOR driver: each returns true when done. */
bool spi_flash_read(uint32_t address, uint8_t *buf, size_t len);
bool spi_flash_program_page(uint32_t address, const uint8_t *data, size_t len); /* 256 B max */
bool spi_flash_erase_sector(uint32_t address);                                  /* 4 KB */

#define EXT_BASE 0x00000000U /* the two slots: 0x0000 and 0x1000 */
#define EXT_SECTOR 4096U

static bool ext_init(void *ctx)
{
  (void)ctx;
  return true;
}

static bool ext_read(void *ctx, uint8_t slot, uint32_t offset, uint8_t *buf, size_t len)
{
  (void)ctx;
  return spi_flash_read(EXT_BASE + ((uint32_t)slot * EXT_SECTOR) + offset, buf, len);
}

static bool ext_write(void *ctx, uint8_t slot, const uint8_t *data, size_t len)
{
  uint32_t base = EXT_BASE + ((uint32_t)slot * EXT_SECTOR);
  size_t done = 0U;
  bool ok = true;

  (void)ctx;
  while (ok && (done < len))
  {
    size_t n = ((len - done) < 256U) ? (len - done) : 256U;

    ok = spi_flash_program_page(base + (uint32_t)done, &data[done], n);
    done += n;
  }
  return ok;
}

static bool ext_erase(void *ctx, uint8_t slot)
{
  (void)ctx;
  return spi_flash_erase_sector(EXT_BASE + ((uint32_t)slot * EXT_SECTOR));
}

static const owlink_store_backend_t s_ext = {NULL, ext_init, ext_read, ext_write, ext_erase,
                                             EXT_SECTOR};
```

An I²C EEPROM or FRAM backend works the same, with pages of its own size (or none for FRAM), and
an `erase()` that writes 16 bytes of 0xFF at the slot's start. A file on an SD card: `read()`
pads a short or missing file with 0xFF, `write()` replaces the file, `erase()` removes it.

## The record

A slot holds one record: a 16-byte header and a body, written raw. Every supported chip is
little-endian (the store stops the build on a big-endian one), and the fields are grouped by
width, so nothing is padded; the build checks each size and each field's offset. The layout
structs are in `owlink_store.h`, marked internal: applications never touch them.

| Header | Bytes | |
|---|---|---|
| `magic` | 0 to 3 | "OWLS" |
| `version` | 4 to 5 | 1; it changes only if the layout ever has to break |
| `length` | 6 to 7 | the body bytes the writer filled (1800 for version 1) |
| `sequence` | 8 to 11 | one up per save; the later one (serial arithmetic) is current |
| `crc` | 12 to 15 | CRC-32 (IEEE, as zlib's `crc32`) of bytes 0 to 11 and the body's `length` bytes |

| Body (version 1, 1800 bytes) | Offset | |
|---|---|---|
| the 16 `uint32_t` fields of `owlink_config_t`, in its order | 0 | `poll_period_ms` to `inet_timeout_ms` |
| `roam_rssi_dbm`, `inet_port`, `inet_status` | 64 | `int16_t`, `uint16_t`, `uint16_t` |
| the 12 `uint8_t` and `bool` fields, in order | 70 | `jitter_pct` to `inet_rejoin`; a bool is 0 or 1 |
| `health_target`, `inet_dns_server` | 82, 86 | 4 bytes each |
| `flags` | 90 | bit 0: a configuration; 1: `inet_host` not NULL; 2: `inet_path` not NULL |
| `count` | 91 | networks, 1 to 8 (the record's room, whatever `OWLINK_STORE_NETWORKS_MAX`) |
| `inet_host`, `inet_path` | 92, 346 | 254 and 129 bytes: the text and a NUL |
| 8 networks of 105 bytes | 475 | `ssid` (33), `password` (65), `bssid` (6, all zero: no pin), `flags` (bit 0: a password; clear: open); the entries past `count` zero |
| reserved | 1315 | 0 |
| `values_len` | 1316 | `uint16_t`: the values' bytes, 0 to 480 |
| reserved | 1318 | 2 bytes, 0 |
| `values` | 1320 | 480 bytes: `key\0value\0` pairs sorted by key, then zeros |

- **A valid slot:** the magic, version 1, a `length` of at least 1800 and within the slot, the
  CRC, then the body's checks: `count` 1 to 8 (all of them checked, whatever the limit), each
  used SSID (and password, when its flag says it has one) ends in a NUL within its field, and the
  networks pass [`owlink_networks_check()`](api.md#owlink_networks_check); with flag bit 0, the
  booleans are 0 or 1, a present host and path end in a NUL, and the configuration passes
  [`owlink_config_check()`](api.md#owlink_config_check). With bit 0 clear, the configuration area
  isn't read: the defaults. Unknown flag bits are ignored.
- **The values block:** `values_len` at most 480, pairs that fill exactly `values_len` bytes,
  each key 1 to 15 bytes of `a-z`, `0-9` and `_`, the keys strictly increasing (byte by byte, as
  `strcmp()` compares), each value 0 to 63 bytes of RFC 3629 UTF-8 with no NUL inside. A block
  that breaks a rule makes the whole record invalid. The bytes past `values_len` are written zero
  and not read.
- **Fields are only ever appended**, never removed, moved or widened (a changed field gets a new
  one). A reader takes the part of a newer, longer record it knows and ignores the rest (the CRC
  still covers it all). A record shorter than 1800 bytes isn't valid, so the 1316-byte records of
  earlier versions aren't read: such a board opens with `OWLINK_ERR_NO_ENTRY` (and its defaults)
  and is provisioned again.
- **Every save writes the whole record**, 1816 bytes, zero-filled first (the entries past
  `count`, the values' padding), so one input always gives the same bytes.

## MicroPython

`micropython/owlink_store.py` writes the same records, byte for byte (`struct` with `<`, so no
padding), with the same slot rules and checks:

```python
import owlink
import owlink_store

def load_default():
    return [("MyNetwork", "MyPassword")], {"inet_period_ms": 60000, "inet_host": "example.com"}

store = owlink_store.Store(owlink_store.FileBackend(), load_default)
d = store.data   # a record (store.loaded True), or the defaults (False, sequence 0)
wifi = owlink.OWLink(owlink.link_for(wlan), networks=d.networks, **d.config)
store.save(d.networks, d.config)   # 1 to NETWORKS_MAX networks; config None or {}: none
now = store.reload()               # the slots read again: a StoreData, or None
result, values = store.read_values()                  # ("OK", [(key, value), ...]) or a failure
name = owlink_store.store_value(values, "name")       # None when absent
result, d2, values = store.edit(set_values=[("name", "lamp-1")])
store.erase()
```

- **`Store(backend, load_default=None)`** opens and loads at construction. `store.data` is a
  `StoreData`: `networks` (a list of `(ssid, password, bssid or None)`, at most
  `owlink_store.NETWORKS_MAX`: 4, the C's default), `config` (all 35 `OWLink` keywords, or `{}`
  when none was saved) and `sequence`. `RECORD_NETWORKS` (8) is the record's room, as in the C.
  With nothing valid stored it holds the
  defaults `load_default()` returns as `(networks, config)`, checked as `save()` checks them and
  built as a save followed by a load would build them (lists, tuples, bools; the caller's
  objects never shared); without `load_default`, `store.data` is None. `store.loaded` is True for
  a record: the twin's stand-in for the C result code. `store.data` never changes after the open.
- **Errors are exceptions** in `Store()`, `save()`, `reload()` and `erase()` (`read_values()` and
  `edit()` return result names, below): `ValueError` for a bad argument or a backend without a
  method or with a slot below 1816 bytes, `TypeError` for an unknown keyword, `OSError` when the
  storage fails (a
  backend's `False`, or its own `OSError`, after the save's second erase, whose own failure is
  ignored). An exception from `load_default()` or its checks comes out of `Store()`, and no store
  is built: build `Store(backend)` without it to save. The C store, which has no exceptions, stays
  open and empties `out` instead.
- **`save()`** checks, beyond `OWLink`'s rules, that every one of the 35 values fits its C field
  (an `int`, a bool as `bool` or 0/1, `inet_host` and `inet_path` a `str` or None of at most 253
  and 128 UTF-8 bytes), whatever its feature. A record whose strings aren't UTF-8, or whose values
  the twin refuses (timers above 2^28 ms), is invalid to the twin.
- **A backend** has `init()`, `write(slot, data)` and `erase(slot)`, each returning `True`
  (`False`: the storage failed), `read(slot, offset, n)` returning exactly `n` bytes (anything
  else is a failure) and `slot_size`; the C contract's rules hold. **`FileBackend(prefix)`** keeps
  the slots in the files `prefix.0` and `prefix.1`: a short or missing file reads as 0xFF,
  `write()` replaces the file, `erase()` removes it (a missing one counts as erased).
- **`reload()`** reads the slots again, as at construction but without `init()` or
  `load_default`: the newest valid record (a `StoreData`), or None when nothing valid is stored;
  `store.data` doesn't change. An `OSError` from the storage leaves the store as it was, as the
  C's `OWLINK_ERR_STORAGE` does.
- **`save()`** keeps the current record's values, as the C's does.
- **`read_values()`** and **`edit()`** return the C's result by name (`"OK"`, `"ERR_STALE"`,
  `"ERR_STORAGE"`, ...), in the C's order, instead of raising; `edit()` raises only `TypeError`,
  for an argument of the wrong type. `read_values()` gives `(result, values)`: `values` a list of
  `(key, value)` str pairs sorted by key, or None unless `"OK"`.
  `edit(sequence=0, op=EDIT_NONE, i=0, j=0, net=None, bssid=None, set_values=(), keep=(),
  make_room=False)` is [`owlink_store_edit()`](#edit) with `net` a `(ssid, password)` pair,
  `bssid` 6 bytes, `set_values` `(key, value)` pairs (a value of None removes the key) and `keep`
  keys; it gives `(result, StoreData or None, values or None)`, the last two only for `"OK"`.
  `owlink_store.store_value(values, key)` is `owlink_store_value()`: the value, or None when
  absent ("" is an empty value). The twin is open from construction, so it has no
  `ERR_NOT_INIT`.
- The CRC uses `binascii.crc32` when the port has it, else a bitwise loop.

## Building it in

- **The root CMake project** (`owlink` library, the host tests) builds `owlink_store.c`.
- **Pico SDK:** link `owlink_store_pico` (`ports/pico_w/CMakeLists.txt`); the presets
  `pico-w-storage` and `pico2-w-storage` build `examples/pico/storage` in two targets, bare metal
  and FreeRTOS SMP.
- **ESP-IDF:** the `owlink` component builds the store and the NVS backend.
- **Arduino:** the IDE compiles `src/` whole, so nothing to add; include the headers as above.
- Every storage file includes by its path from `src/` (`"extensions/storage/owlink_store.h"`),
  so a build needs only `src/` on its include path.
