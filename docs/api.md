# OpenWiFiLink API

Back to the [README](../README.md).

Every public function of `src/owlink.h`, `src/owlink_result.h` (which `owlink.h` includes) and
`src/owlink_status.h`: what it does, its arguments, every result it returns in the order it
checks, where it may be called and its lock rules; then the types. The ports' setup functions
and the types a port implements are in [docs/ports.md](ports.md), the states and the
transition table in the README's [Transitions](../README.md#transitions), and the tested
behaviour in [SCENARIOS.md](../SCENARIOS.md). The store, which keeps the networks, the
configuration and the application's values in non-volatile storage, has its own page:
[docs/storage.md](storage.md). The MicroPython twin has the same API in Python (`ValueError` for
a bad argument, `True` / `False` from the traffic reports): see the README's
[MicroPython](../README.md#micropython).

- [Results](#results): the codes, how to check them, the order of the checks, the lock
- [Where to call what](#where-to-call-what)
- Setup: [`owlink_config_defaults()`](#owlink_config_defaults), [`owlink_init()`](#owlink_init),
  [`owlink_init_networks()`](#owlink_init_networks),
  [`owlink_init_networks_bssid()`](#owlink_init_networks_bssid),
  [`owlink_set_event_cb()`](#owlink_set_event_cb), [`owlink_set_history()`](#owlink_set_history),
  [`owlink_set_lock()`](#owlink_set_lock)
- Running: [`owlink_start()`, `owlink_stop()`](#owlink_start), [`owlink_poll()`](#owlink_poll),
  [`owlink_wake()`](#owlink_wake)
- Networks: [`owlink_set_network()`](#owlink_set_network),
  [`owlink_set_networks()`](#owlink_set_networks),
  [`owlink_set_networks_bssid()`](#owlink_set_networks_bssid)
- Reading: [`owlink_get_status()`](#owlink_get_status), [`owlink_get_info()`](#owlink_get_info),
  [`owlink_get_scan_entry()`](#owlink_get_scan_entry),
  [`owlink_get_network_state()`](#owlink_get_network_state),
  [`owlink_get_history()`](#owlink_get_history), [`owlink_is_connected()`](#owlink_is_connected),
  [`owlink_status_lines()`](#owlink_status_lines), [`owlink_history_lines()`](#owlink_history_lines)
- Traffic: [`owlink_report_no_traffic()`](#owlink_report_no_traffic),
  [`owlink_report_traffic_ok()`](#owlink_report_traffic_ok), [health probes](#health-probes),
  the [internet probe](#internet-probe) (a DNS query or an HTTP GET)
- [Roaming](#roaming): a move to a stronger access point while connected
- Checks: [`owlink_config_check()`](#owlink_config_check),
  [`owlink_networks_check()`](#owlink_networks_check) (the checks that need no port)
- Names: [`owlink_result_name()`](#owlink_result_name), [`owlink_state_name()`](#owlink_state_name),
  [`owlink_reason_name()`](#owlink_reason_name), [`owlink_event_name()`](#owlink_event_name),
  [`owlink_reason_hint()`](#owlink_reason_hint)
- [Types](#types): the macros, the configuration (with roaming's scope), [choosing the
  network](#choosing-the-network) (with [pinned access points](#pinned-access-points) and the
  [cooldown](#cooldown)), the status,
  the scan results, the events and reasons, the history entries

## Results

Every function that can fail returns an `owlink_result_t`: `OWLINK_OK`, or the one error code
that names the cause. Three functions that can fail return something else: `owlink_poll()`
returns the time to wait, `owlink_is_connected()` is a predicate, and the ESP-IDF port's
`owlink_esp_idf_create_sta_netif()` returns the netif the application needs (NULL on failure,
logged; see [docs/ports.md](ports.md#owlink_esp_idf_create_sta_netif)). The name functions and
`owlink_reason_hint()` can't fail.

| Code | Value | Meaning | Returned by |
|---|---|---|---|
| `OWLINK_OK` | 0 | done | every function that returns a result |
| `OWLINK_ERR_NULL` | 1 | a required pointer is NULL | any function given a NULL manager, `port`, `networks`, `out`, `emit`, or `owlink_config_defaults()`'s `cfg`, and `owlink_set_history()` NULL `entries` with a `count`; the store's `s`, `backend` and `out` (`owlink_store_reload()` too), `owlink_store_read_values()`'s `s`, and `owlink_store_edit()`'s `s` and `e`, or in `e` no `net` for `OWLINK_STORE_EDIT_FIRST` or a NULL `set` or `keep` with a count (a NULL SSID is `OWLINK_ERR_SSID`; a NULL `cfg`, `password`, `bssids`, `cb` or `fn` is allowed) |
| `OWLINK_ERR_NOT_INIT` | 2 | the manager hasn't been through a successful `owlink_init()`, `owlink_init_networks()` or `owlink_init_networks_bssid()` (a static manager before it, for one); for a port's setup, the step before it wasn't done; a store that isn't open | every function that takes an initialised manager; `owlink_esp_idf_port()` ([docs/ports.md](ports.md#owlink_esp_idf_port)); the store's save, edit, erase, reload and `owlink_store_read_values()` ([docs/storage.md](storage.md#functions)) |
| `OWLINK_ERR_SSID` | 3 | an SSID NULL, empty or longer than `OWLINK_SSID_MAX_LEN` (32) bytes | `owlink_init()`, `owlink_set_network()`, and `owlink_init_networks()`, `owlink_set_networks()` and their `_bssid()` forms; `owlink_networks_check()`; the store's save, `owlink_store_data_fill()` and `owlink_store_edit()` (its `OWLINK_STORE_EDIT_FIRST` network) |
| `OWLINK_ERR_PASSWORD` | 4 | a password longer than `OWLINK_PASSWORD_MAX_LEN` (64) bytes | the same |
| `OWLINK_ERR_NETWORKS` | 5 | a list of 0 networks, or more than `OWLINK_NETWORKS_MAX` (255); for the store, more than `OWLINK_STORE_NETWORKS_MAX` (4 by default, 2 on the UNO R4 WiFi: [docs/storage.md](storage.md#how-many-networks)), or an edit forgetting the stored list's only network | `owlink_init_networks()`, `owlink_set_networks()` and their `_bssid()` forms; `owlink_networks_check()`; the store's save and `owlink_store_data_fill()`; `owlink_store_edit()` |
| `OWLINK_ERR_CONFIG` | 6 | an invalid configuration value ([limits](#owlink_config_t)), or a history above `OWLINK_HISTORY_MAX` entries; for the store, also an `inet_host` above 253 or an `inet_path` above 128 bytes, and for an edit a bad `op`, key or value, more than 16 keys to set or keep, an index past the list, or values that don't fit in 480 bytes ([docs/storage.md](storage.md#edit)); for a store backend's setup, a bad region | `owlink_init()`, `owlink_init_networks()`, `owlink_init_networks_bssid()`; `owlink_set_history()`; `owlink_config_check()`; the store's save, `owlink_store_data_fill()`, `owlink_store_edit()` and the flash backends' setup ([docs/storage.md](storage.md#backends)) |
| `OWLINK_ERR_PORT` | 7 | the port lacks one of its seven required functions, or has only part of the scan functions (`scan_start`, `scan_poll`, `scan_entry`), of the probe functions (`probe_start`, `probe_read`) or of an internet probe's pair (`dns_start` and `dns_read`, `http_start` and `http_read`); a store backend lacks a function or has a slot below 1816 bytes (`OWLINK_STORE_RECORD_SIZE`) | the three init functions; `owlink_store_open()` |
| `OWLINK_ERR_LOCK` | 8 | the lock hook's take failed: the call changed nothing; or `owlink_set_lock()`'s trial of a new hook failed: the hook isn't kept | the functions that take the lock ([the list](#a-failed-take-or-give)); `owlink_set_lock()` |
| `OWLINK_ERR_UNLOCK` | 9 | the take worked and the call took effect, but the hook's give failed | the functions that take the lock (`owlink_set_lock()` takes none) |
| `OWLINK_ERR_NOT_CONNECTED` | 10 | a traffic report outside `CONNECTED` | `owlink_report_no_traffic()`, `owlink_report_traffic_ok()` |
| `OWLINK_ERR_STALE` | 11 | a traffic report about a connection that isn't the current one; a store edit whose expected `sequence` isn't the current record's (another save or an erase came first) | the same two; `owlink_store_edit()` ([docs/storage.md](storage.md#edit)) |
| `OWLINK_ERR_UNSUPPORTED` | 12 | not in this build, or not on this port | `owlink_pico_w_set_wake()` without lwIP's netif callback ([docs/ports.md](ports.md#owlink_pico_w_set_wake)); an open network (a NULL password) on a port that can't join one (`owlink_port_t.no_open_networks`): every function that takes credentials; [health probes](#health-probes) on a port without a probe, `scan_bssid` on a port without `join_bssid`, [roaming](#roaming) on a port without the scan or `join_bssid`, or the [internet probe](#internet-probe) on a port without its kind's functions: the three init functions; a pin on a port without `join_bssid`: `owlink_init_networks_bssid()`, `owlink_set_networks_bssid()`; `owlink_get_scan_entry()` on a port that can't scan |
| `OWLINK_ERR_PLATFORM` | 13 | the SDK refused a step of the port's setup | `owlink_esp_idf_port()`, and `owlink_arduino_port()` on the ESP32 core ([docs/ports.md](ports.md#owlink_arduino_port)) |
| `OWLINK_ERR_NO_ENTRY` | 14 | no entry there: past the last scan result, past the list of networks, or no history entry after that number; no valid record in the store (the store is open, and holds the defaults when the application gave them; a reload gives none; `owlink_store_read_values()` has no values to read, and an edit other than `OWLINK_STORE_EDIT_FIRST` no record to change) | `owlink_get_scan_entry()`, `owlink_get_network_state()`, `owlink_get_history()`; `owlink_store_open()`, `owlink_store_reload()`, `owlink_store_read_values()`, `owlink_store_edit()` |
| `OWLINK_ERR_BSSID` | 15 | a pin that is a group address (broadcast or multicast), which can't name an access point ([`owlink_bssid_t`](#owlink_bssid_t)) | `owlink_init_networks_bssid()`, `owlink_set_networks_bssid()`; `owlink_networks_check()`; the store's save, `owlink_store_data_fill()` and `owlink_store_edit()` |
| `OWLINK_ERR_STORAGE` | 16 | the storage refused a read, a write or an erase, or a save or an edit read back different | the store's open, save, edit, erase, reload and `owlink_store_read_values()` (only open's leaves the store closed) ([docs/storage.md](storage.md#functions)) |

The provisioning handler and its ports use the same codes, no new ones: see
[docs/provisioning.md](provisioning.md#results).

The values are fixed: a new code is added at the end, never inserted.
[`owlink_result_name()`](#owlink_result_name) gives a code's name for a log.

### Checking a result

`OWLINK_OK` is 0, so a result is not a bool: `!f()`, `if (f())`, `bool ok = f()`, `f() && g()`,
`f() || g()` and `f() ? a : b` compile without a warning and mean the opposite. Compare a result
with `OWLINK_OK` (or with a code), keep it in an `owlink_result_t`, or cast an unchecked call to
`(void)`:

```c
owlink_result_t result = owlink_init(&wifi, &port, NULL, SSID, PASSWORD);

if (result != OWLINK_OK)
{
  printf("owlink_init failed: %s\n", owlink_result_name(result));
}
else if (owlink_start(&wifi) != OWLINK_OK)
{
  printf("owlink_start failed\n");
}
```

```c
(void)owlink_status_lines(&wifi, print_line, NULL);   /* nothing to do if it fails */
```

`result != OWLINK_OK` is true for `OWLINK_ERR_UNLOCK` too, although that call took effect
([below](#a-failed-take-or-give)): code that retries on any error must not read it as "nothing
happened".

### The order of the checks

Every function checks in one order, and the first check that fails gives the result:

1. the manager: NULL (`OWLINK_ERR_NULL`), then not initialised (`OWLINK_ERR_NOT_INIT`);
2. the other arguments, in parameter order;
3. the lock: its take (`OWLINK_ERR_LOCK`);
4. what is checked under the lock: the traffic reports' `OWLINK_ERR_NOT_CONNECTED`, then
   `OWLINK_ERR_STALE`; the `OWLINK_ERR_NO_ENTRY` of `owlink_get_network_state()` and
   `owlink_get_history()`.

The arguments are checked before any port call and before the lock. So a NULL manager with a
bad SSID gives `OWLINK_ERR_NULL`, a port that lacks a function with a bad configuration
`OWLINK_ERR_PORT`, and a bad SSID while the lock would fail `OWLINK_ERR_SSID`. The exceptions:

- `owlink_init()`, `owlink_init_networks()` and `owlink_init_networks_bssid()` take no lock and
  need no initialised manager: `m`, `port`, the port's functions, `cfg`, health probes,
  `scan_bssid`, roaming or the internet probe's kind on a port that can't do them, then the
  network or the list.
- A list's pins are checked entry by entry with the list, not in parameter order: each entry's
  SSID, its password's length, its pin, then an open network the port can't join. So entry 0's
  bad pin comes before entry 1's bad SSID.
- `owlink_get_status()`, `owlink_get_info()`, `owlink_get_scan_entry()`,
  `owlink_get_network_state()` and `owlink_get_history()` check `out` first, so that they can
  zero it before anything else.
- `owlink_get_network_state()` checks its index under the lock, where the list can't change.
- `owlink_status_lines()` and `owlink_history_lines()` check `m` and `emit` for NULL first.
- `owlink_set_lock()` takes no lock: its trial of the new hook comes after the manager's checks.

A call that fails before it takes the lock changes nothing and writes no output, except the
zeroed `*out` of the five `get` functions and the one `not initialised` or `unavailable (lock)`
line of `owlink_status_lines()` and `owlink_history_lines()`.

### A failed take or give

The functions that other tasks may call take the application's lock
([`owlink_set_lock()`](#owlink_set_lock)): `owlink_set_network()`, `owlink_set_networks()`,
`owlink_set_networks_bssid()`, `owlink_set_event_cb()`, `owlink_set_history()`,
`owlink_start()`, `owlink_stop()`, `owlink_wake()`, `owlink_get_status()` (and so
`owlink_status_lines()`), `owlink_get_network_state()`, `owlink_get_history()` (and so
`owlink_history_lines()`), the two traffic reports and `owlink_is_connected()`. Without a lock
(bare metal) neither code below comes.

- **`OWLINK_ERR_LOCK`:** the hook's take returned false. The call changed nothing: nothing
  recorded, nothing read (`owlink_get_status()`, `owlink_get_network_state()` and
  `owlink_get_history()` leave `*out` zeroed).
- **`OWLINK_ERR_UNLOCK`:** the take worked, the call did its work, and the hook's give returned
  false. Once the lock was taken, a failed give makes the result `OWLINK_ERR_UNLOCK` whatever
  the call's own code would have been, and **the call's effect stands**: the request is
  recorded, the callback set, the status filled; a traffic report is recorded only if it was
  made in `CONNECTED` about the current connection. The lock is then in an unknown state (the
  hook's own lock may still be held): treat it as a fault of the lock. A public call's failed
  give isn't counted (the counters are written under the lock).
- **`owlink_set_lock()`'s trial** reports a failed take and a failed give alike as
  `OWLINK_ERR_LOCK`, since the hook isn't kept.
- `owlink_is_connected()` returns false after a failed take and ignores a failed give.
  `owlink_poll()` returns no result: it counts its own failures in `counters.lock_failures`
  ([`owlink_poll()`](#owlink_poll)).

```c
owlink_result_t result = owlink_set_network(&wifi, ssid, password);

if (result == OWLINK_ERR_UNLOCK)
{
  /* recorded, but the lock hook failed to give the lock back: report the lock's fault */
}
else if (result != OWLINK_OK)
{
  /* nothing recorded: an earlier pending change stays */
}
```

## Where to call what

`owlink_poll()` drives the state machine from one task; the other functions record a request
or read under the lock, so other tasks can call them.

| Function | Where |
|---|---|
| `owlink_config_defaults()`, `owlink_config_check()`, `owlink_networks_check()`, `owlink_result_name()`, `owlink_state_name()`, `owlink_reason_name()`, `owlink_event_name()`, `owlink_reason_hint()` | anywhere: they touch no manager |
| `owlink_init()`, `owlink_init_networks()`, `owlink_init_networks_bssid()` | setup, before any other task uses the manager |
| `owlink_set_lock()` | setup, after `owlink_init()`, from a running task (normally the one that will poll), before any other task uses the manager |
| `owlink_poll()` | the one task that polls (the superloop on bare metal) |
| `owlink_set_network()`, `owlink_set_networks()`, `owlink_set_networks_bssid()`, `owlink_report_no_traffic()`, `owlink_report_traffic_ok()` | any task, a port call, the event callback |
| `owlink_set_event_cb()`, `owlink_set_history()`, `owlink_start()`, `owlink_stop()`, `owlink_wake()`, `owlink_get_status()`, `owlink_get_network_state()`, `owlink_get_history()`, `owlink_history_lines()`, `owlink_is_connected()` | any task, the event callback |
| `owlink_get_info()`, `owlink_status_lines()` | any task the port's `info()` allows, the event callback |
| `owlink_get_scan_entry()` | any task, the event callback (it takes no lock; a port's `scan_entry()` works from any task) |

- **Never from an interrupt:** no function that takes a manager may be called from one. The
  lock is never taken from an interrupt, and on bare metal, with no lock, an interrupt would race
  the superloop. On bare metal, call them all from the superloop (the event callback runs inside
  `owlink_poll()`, so there too).
- **The callback and the port:** the manager never holds its lock while it calls the port or
  the event callback, so the functions the table allows there take the lock without a deadlock.
- **The port's `info()`:** the port contract asks that it work from any task. The Pico W and
  ESP-IDF ports' `info()` does (the Pico W port reads under `cyw43_arch_lwip_begin()`, the
  ESP-IDF port copies its record under a spinlock); the Arduino port is used from `loop()`
  only, like everything else there. Each port's contexts: [docs/ports.md](ports.md).

## `owlink_config_defaults()`

```c
owlink_result_t owlink_config_defaults(owlink_config_t *cfg);
```

Fills `*cfg` with the defaults (the table under [`owlink_config_t`](#owlink_config_t)): change
what you need, then pass it to `owlink_init()`. A NULL configuration there gives the same
defaults.

```c
owlink_config_t cfg;

(void)owlink_config_defaults(&cfg);            /* cfg isn't NULL: OWLINK_OK */
cfg.poll_period_ms = 250U;                     /* the UNO R4 WiFi's poll period */
result = owlink_init(&wifi, &port, &cfg, SSID, PASSWORD);
```

**Results:** `cfg` NULL → `OWLINK_ERR_NULL` (nothing written); otherwise `OWLINK_OK`.

**Where:** anywhere; no manager, no lock.

## `owlink_init()`

```c
owlink_result_t owlink_init(owlink_t *m, const owlink_port_t *port,
                            const owlink_config_t *cfg, const char *ssid,
                            const char *password);
```

Prepares the manager `m` for one network, `ssid` with `password`, with the configuration `cfg`
(NULL: the defaults). The manager starts in `IDLE`: [`owlink_start()`](#owlink_start) connects.

- **`m`:** caller-owned, so it can be static ([`owlink_t`](#owlink_t)). A running manager must
  not be copied.
- **`port`:** a port its setup function filled ([docs/ports.md](ports.md)), for this manager
  only ([one manager per port](ports.md#one-manager-per-port)); copied into the manager, so it
  can be a local variable. **`cfg`** is copied too.
- **`ssid`:** 1 to `OWLINK_SSID_MAX_LEN` (32) bytes. **`password`:** NULL for an open network,
  or at most `OWLINK_PASSWORD_MAX_LEN` (64) bytes. A port that can't join an open network says
  so (`no_open_networks` in [`owlink_port_t`](ports.md#writing-a-port)), and a NULL password is
  then refused; the [arduino-pico port](ports.md#arduino-pico) does. An empty string is passed
  to the driver as it is (the Pico SDK, for one, then joins with WPA2 and an empty key, which
  fails). The limits are there because drivers copy the strings into fixed fields: the cyw43
  driver copies the SSID into a 36-byte buffer without checking its length.
- **The strings are kept as pointers:** nothing is copied, so they must stay as they are while
  the manager uses them (static strings, normally). After a change of networks, see
  [`owlink_set_network()`](#owlink_set_network) for when they are free.
- **On `OWLINK_OK`** it first clears the whole manager: a lock set before (set it again with
  `owlink_set_lock()`), the event callback, the counters and the connection numbers. The
  manager's clock starts at 0 (it reads the port's `now_ms()` once).
- **On any error `*m` is left exactly as it was.**

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. `port` NULL → `OWLINK_ERR_NULL`;
3. a port without one of its functions (`join`, `leave`, `link_status`, `radio_restart`,
   `now_ms`, `rand32`, `info`), or with only part of the scan functions or of the probe
   functions → `OWLINK_ERR_PORT`;
4. `cfg` not NULL and invalid → `OWLINK_ERR_CONFIG` ([the limits](#owlink_config_t));
5. health probes on (`health_period_ms` not 0) on a port without a probe, `scan_bssid` on a
   port without `join_bssid`, or roaming on (`roam_rssi_dbm` or `roam_scan_ms` not 0) on a port
   without the scan or `join_bssid` → `OWLINK_ERR_UNSUPPORTED`;
6. `ssid` NULL, empty or longer than `OWLINK_SSID_MAX_LEN` bytes → `OWLINK_ERR_SSID`;
7. `password` longer than `OWLINK_PASSWORD_MAX_LEN` bytes → `OWLINK_ERR_PASSWORD`;
8. `password` NULL on a port that can't join an open network → `OWLINK_ERR_UNSUPPORTED`;
9. `OWLINK_OK`.

**Where:** setup, before any other task uses the manager and before `owlink_set_lock()`. It
takes no lock.

## `owlink_init_networks()`

```c
owlink_result_t owlink_init_networks(owlink_t *m, const owlink_port_t *port,
                                     const owlink_config_t *cfg, const owlink_network_t *networks,
                                     size_t count);
```

Prepares the manager with a list of `count` networks to choose from; otherwise as
[`owlink_init()`](#owlink_init) (the port and the configuration copied, `*m` written only on
`OWLINK_OK`, a running manager not to be copied).

```c
static const owlink_network_t networks[] = {{"Home", "home-pass"}, {"Phone", "phone-pass"}};

result = owlink_init_networks(&wifi, &port, NULL, networks, 2U);
```

- **The list is kept as a pointer:** nothing is copied, so the list, its entries and their
  strings must stay as they are while the manager uses them (static data).
- **`count`:** 1 to `OWLINK_NETWORKS_MAX` (255). It is a `size_t`, checked before it is
  narrowed: 256 and 257 are refused, not taken as 0 and 1. Each entry is checked as
  `owlink_init()` checks its network.
- **Which network:** in list order (the default `select`), it starts with `networks[0]`. A
  failure in `JOINING` (a join that didn't connect) and a `NO_TRAFFIC` failure move to the next
  network, round robin; any other failure (after a connection: `LINK_LOST`, `RECOVERY_TIMEOUT`, a
  failure the port reported) retries the same network first. `stop()` returns to `networks[0]`,
  and so does a change of networks. With `select` `STRONGEST` or `SEEN`, `prefer_last` or
  cooldowns, each join chooses instead, by a scan, the last connected, or skipping a network
  that keeps failing ([Choosing the network](#choosing-the-network)). The backoff and the
  escalation count run across the list.
- **Pinning a network to one access point:**
  [`owlink_init_networks_bssid()`](#owlink_init_networks_bssid).

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. `port` NULL → `OWLINK_ERR_NULL`;
3. a port without one of its functions, or with part of a set → `OWLINK_ERR_PORT`;
4. `cfg` not NULL and invalid → `OWLINK_ERR_CONFIG`;
5. health probes, `scan_bssid` or roaming on a port that can't do them →
   `OWLINK_ERR_UNSUPPORTED`;
6. `networks` NULL → `OWLINK_ERR_NULL`;
7. `count` 0 or above `OWLINK_NETWORKS_MAX` → `OWLINK_ERR_NETWORKS`;
8. the first bad entry, in list order (its SSID, then its password's length, then an open
   network the port can't join) → `OWLINK_ERR_SSID`, `OWLINK_ERR_PASSWORD` or
   `OWLINK_ERR_UNSUPPORTED`;
9. `OWLINK_OK`.

**Where:** as `owlink_init()`.

## `owlink_init_networks_bssid()`

```c
owlink_result_t owlink_init_networks_bssid(owlink_t *m, const owlink_port_t *port,
                                           const owlink_config_t *cfg,
                                           const owlink_network_t *networks,
                                           const owlink_bssid_t *bssids, size_t count);
```

As [`owlink_init_networks()`](#owlink_init_networks), with `bssids`: NULL (no pins: the same as
`owlink_init_networks()`), or `count` entries beside `networks`, `bssids[i]` pinning
`networks[i]` to one access point ([`owlink_bssid_t`](#owlink_bssid_t)). A pinned network is
joined through the port's `join_bssid()`, to that access point only
([Pinned access points](#pinned-access-points)).

```c
static const owlink_network_t networks[] = {{"Office", "office-pass"}, {"Phone", "phone-pass"}};
static const owlink_bssid_t pins[] = {{{0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U}},
                                      {{0U, 0U, 0U, 0U, 0U, 0U}}};  /* all zero: any */

result = owlink_init_networks_bssid(&wifi, &port, NULL, networks, pins, 2U);
```

- **An all-zero entry** is no pin: that network is joined by its SSID, as without `bssids`. A
  port without `join_bssid` accepts it.
- **A group address** (the first byte's lowest bit set: broadcast or multicast) can't name an
  access point: `OWLINK_ERR_BSSID`.
- **The pins are kept as a pointer**, like the list: they must stay as they are while the
  manager uses them (static data). `owlink_network_t` is unchanged, so a list written for
  `owlink_init_networks()` serves here as it is.
- **A port without `join_bssid`** (the UNO R4's) refuses a pin: `OWLINK_ERR_UNSUPPORTED`.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. `port` NULL → `OWLINK_ERR_NULL`;
3. a port without one of its functions, or with part of a set → `OWLINK_ERR_PORT`;
4. `cfg` not NULL and invalid → `OWLINK_ERR_CONFIG`;
5. health probes, `scan_bssid` or roaming on a port that can't do them →
   `OWLINK_ERR_UNSUPPORTED`;
6. `networks` NULL → `OWLINK_ERR_NULL`;
7. `count` 0 or above `OWLINK_NETWORKS_MAX` → `OWLINK_ERR_NETWORKS`;
8. the first bad entry, in list order: its SSID (`OWLINK_ERR_SSID`), its password's length
   (`OWLINK_ERR_PASSWORD`), its pin (a group address: `OWLINK_ERR_BSSID`; a pin on a port
   without `join_bssid`: `OWLINK_ERR_UNSUPPORTED`), then an open network the port can't join
   (`OWLINK_ERR_UNSUPPORTED`);
9. `OWLINK_OK`.

**Where:** as `owlink_init()`.

## `owlink_set_network()`

```c
owlink_result_t owlink_set_network(owlink_t *m, const char *ssid, const char *password);
```

Changes the network to `ssid` with `password`, checked as `owlink_init()` checks them. The change
is only recorded, under the lock; the next due `owlink_poll()` carries it out, and until then
`owlink_get_status()` shows `network_change_pending` true. The last request wins: a request
replaces one not yet carried out.

**When it is carried out:** the poll's requests come first, in this order: a stop, a start, a
change of networks. The change is made in the commit of the transition they lead to, with the
latest request at that moment (also one made during that poll's `leave()`):

- running with a `stop()` pending: `STOPPED`, the change made in its commit;
- in `IDLE` with a `start()` pending: `STARTED`, the change made in its commit, so it starts on
  the new network;
- running (any state but `IDLE`) otherwise: `leave()`, `DISCONNECTED` (reason `NONE`) when it
  was connected, then `NETWORK_CHANGED`, entering `STARTING` and joining the new network. The
  backoff and the escalation start over; the counters stay;
- in `IDLE` without a start: at once, with no event.

A request made from any other port call (`join()`, `link_status()`) or from the event callback
waits for the next due poll. After the change, `failure_ssid` reads "" until the next failure.
A single network has no pin: it is joined by its SSID, or with `scan_bssid` to the strongest
access point the scan saw.

**Storage:** the strings, a list and its pins are kept as pointers. Storage that the current
or a pending configuration still references stays borrowed and must stay as it is. Once
`owlink_get_status()` shows `network_change_pending` false after the latest request, the
manager references only that request's storage, and storage that request doesn't share may be
reused. With several writers, the application coordinates which request's storage is still in
use. The events and the status never point into the application's strings: they copy them.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. `ssid` NULL, empty or too long → `OWLINK_ERR_SSID`;
4. `password` too long → `OWLINK_ERR_PASSWORD`;
5. `password` NULL on a port that can't join an open network → `OWLINK_ERR_UNSUPPORTED`;
6. the take fails → `OWLINK_ERR_LOCK`;
7. the give fails → `OWLINK_ERR_UNLOCK`: **recorded**;
8. `OWLINK_OK`: recorded.

Codes 1 to 6 record nothing: an earlier pending request stays.

**Where:** any task, a port call, the event callback; on bare metal the superloop; never an
interrupt. It takes the lock.

## `owlink_set_networks()`

```c
owlink_result_t owlink_set_networks(owlink_t *m, const owlink_network_t *networks, size_t count);
```

Changes the list of networks, given as [`owlink_init_networks()`](#owlink_init_networks) takes
it (kept as a pointer, 1 to `OWLINK_NETWORKS_MAX` networks, each checked); otherwise as
[`owlink_set_network()`](#owlink_set_network): recorded, carried out by the next due poll in the
same way (running, it starts on the new list: its first network, or the one the policy chooses),
the same storage rules for the list, its entries and their strings, the same contexts.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. `networks` NULL → `OWLINK_ERR_NULL`;
4. `count` 0 or above `OWLINK_NETWORKS_MAX` → `OWLINK_ERR_NETWORKS`;
5. the first bad entry → `OWLINK_ERR_SSID`, `OWLINK_ERR_PASSWORD` or `OWLINK_ERR_UNSUPPORTED`;
6. the take fails → `OWLINK_ERR_LOCK`;
7. the give fails → `OWLINK_ERR_UNLOCK`: **recorded**;
8. `OWLINK_OK`: recorded.

Codes 1 to 6 record nothing: an earlier pending request stays.

**Where:** as `owlink_set_network()`.

## `owlink_set_networks_bssid()`

```c
owlink_result_t owlink_set_networks_bssid(owlink_t *m, const owlink_network_t *networks,
                                          const owlink_bssid_t *bssids, size_t count);
```

Changes the list of networks with their pins, given as
[`owlink_init_networks_bssid()`](#owlink_init_networks_bssid) takes them; otherwise as
[`owlink_set_networks()`](#owlink_set_networks), which is this with `bssids` NULL. The pins are
kept as a pointer and swapped in with the list, and the list's storage rules apply to them.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. `networks` NULL → `OWLINK_ERR_NULL`;
4. `count` 0 or above `OWLINK_NETWORKS_MAX` → `OWLINK_ERR_NETWORKS`;
5. the first bad entry (its SSID, its password, its pin, an open network) → `OWLINK_ERR_SSID`,
   `OWLINK_ERR_PASSWORD`, `OWLINK_ERR_BSSID` or `OWLINK_ERR_UNSUPPORTED`;
6. the take fails → `OWLINK_ERR_LOCK`;
7. the give fails → `OWLINK_ERR_UNLOCK`: **recorded**;
8. `OWLINK_OK`: recorded.

Codes 1 to 6 record nothing: an earlier pending request stays.

**Where:** as `owlink_set_network()`.

## `owlink_set_event_cb()`

```c
owlink_result_t owlink_set_event_cb(owlink_t *m, owlink_event_cb_t cb, void *user);
```

Sets the event callback `cb` (NULL: none), with `user`, passed back to it as its first argument
([`owlink_event_cb_t`](#owlink_event_cb_t)). It applies from the next transition: the events of
a transition (a `DISCONNECTED` and the event after it) go to the callback that was set when the
transition was committed.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL` (`cb` NULL is "no callback", not an error);
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. the take fails → `OWLINK_ERR_LOCK`: the old callback stays;
4. the give fails → `OWLINK_ERR_UNLOCK`: **the callback is set**;
5. `OWLINK_OK`.

**Where:** any task, the event callback; never an interrupt. It takes the lock.

## `owlink_set_history()`

```c
owlink_result_t owlink_set_history(owlink_t *m, owlink_history_entry_t *entries, size_t count);
```

Keeps the latest events in `entries`, an array of `count` entries the application owns, to
read later ([`owlink_get_history()`](#owlink_get_history)) or print
([`owlink_history_lines()`](#owlink_history_lines)): to explain a failure after the fact, from
a CLI command or a support log, or for code that sets its callback late. `count` 0 turns the
history off, as it is after `owlink_init()`.

```c
static owlink_history_entry_t history[16];     /* about 1.3 KB on a Cortex-M0+ */

result = owlink_set_history(&wifi, history, 16U);
```

- **What is kept:** every event as the callback gets it, the `DISCONNECTED` before another
  included, with its running number and the manager's clock
  ([`owlink_history_entry_t`](#owlink_history_entry_t)). A full history drops its oldest entry
  for each new one.
- **The numbers:** each event gets the next number, from 1, in the commit of its transition,
  whether a history is set or not: `owlink_event_t.number`, and `counters.events` for the
  latest. They wrap modulo 2^32 (after 4 billion events, 0 included once wrapped), so compare
  them by difference. `owlink_init()` starts them over; `stop()` and changes of networks keep
  them.
- **Recorded under the lock,** in the transition's commit, before any callback: inside a
  callback, the events of its transition are already numbered and kept. A commit retried after
  a failed take records them then, once. With no callback set they are kept all the same.
- **Each call empties the history,** the same array given again included; the numbering goes
  on. The array is swapped under the lock, so once the call returns (`OWLINK_OK` or
  `OWLINK_ERR_UNLOCK`) the manager no longer uses the old one, which may be reused at once:
  unlike a change of networks, nothing waits for a poll. The new array is kept as a pointer and
  written only by the polling task, under the lock; nothing is written into it before the next
  event.
- `owlink_init()` turns the history off, as it clears the lock and the callback.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. `count` not 0 and `entries` NULL → `OWLINK_ERR_NULL`;
4. `count` above `OWLINK_HISTORY_MAX` (65535) → `OWLINK_ERR_CONFIG`;
5. the take fails → `OWLINK_ERR_LOCK`: nothing changed;
6. the give fails → `OWLINK_ERR_UNLOCK`: **set**;
7. `OWLINK_OK`: set.

**Where:** any task, the event callback; never an interrupt. It takes the lock.

## `owlink_set_lock()`

```c
owlink_result_t owlink_set_lock(owlink_t *m, owlink_lock_fn_t fn, void *arg);
```

Guards the manager with the lock hook `fn`, passing it `arg`; NULL `fn`: no lock, as on bare
metal. Under an RTOS, when more than one task uses the manager, the application sets one: the
core and the ports know no RTOS, and a port takes no lock for the manager. Every function that
other tasks may call takes it ([the list](#a-failed-take-or-give)), and so does `owlink_poll()`
around the manager's own fields.

**The hook** (`owlink_lock_fn_t`, `bool fn(void *arg, bool lock)`): `fn(arg, true)` takes the
lock, waiting as long as it takes; `fn(arg, false)` gives it back; each returns true when done
and false when it failed. `arg` is the one given here, passed first as in every hook of the
API. The manager never nests it and never holds it across a port call or the event callback, so
a plain (non-recursive) mutex is enough; it is never taken from an interrupt. Port writers:
[docs/ports.md](ports.md#writing-a-port).

**OpenRTOSAL** (the submodule `lib/OpenRTOSAL`) has a lock of this shape (its
`rtosal_lock_fn_t`) for FreeRTOS, CMSIS-RTOS2, ThreadX, Zephyr, POSIX threads and Win32:
`rtosal_<rtos>_lock` passes in directly, with a mutex from its helpers. The README's
[Locks and waking](../README.md#locks-and-waking-rtos) has the whole setup.

```c
static rtosal_freertos_mutex_t mutex;          /* the lock, in your memory */
owlink_result_t result = owlink_set_lock(&wifi, rtosal_freertos_lock,
                                         rtosal_freertos_mutex_create_static(&mutex));

if (result != OWLINK_OK)
{
  /* OWLINK_ERR_LOCK: the mutex failed its trial (NULL, or no running task yet) */
}
```

**When:** after `owlink_init()` / `owlink_init_networks()`, which clear it, and before any other
task uses the manager: it takes no lock of its own. From a running task, once the kernel runs,
since an RTOS lets only a running task wait on a mutex; normally the task that will poll. Create
the mutex wherever you like. On ThreadX, for one, `tx_application_define()` runs before any
thread exists, so the trial take fails there (`TX_WAIT_ERROR`, so `OWLINK_ERR_LOCK`): create the
mutex there and call `owlink_set_lock()` at the start of the polling thread.

**The trial:** it tries the hook once, a take and then a give, and keeps it only when both
succeed, so a NULL or broken mutex gives an error at once instead of a manager that does
nothing later. On `OWLINK_ERR_LOCK` the old setting stays (the previous hook, or none after
`owlink_init()`), and the next calls take the old hook. After a failed give the hook's own lock
may be left held.

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. `fn` NULL → `OWLINK_OK`: no lock from now on;
4. the trial take (`fn(arg, true)`) fails → `OWLINK_ERR_LOCK` (the give isn't tried);
5. the trial give (`fn(arg, false)`) fails → `OWLINK_ERR_LOCK`: the hook isn't kept, and its
   lock may be left held;
6. `OWLINK_OK`: the hook is kept.

**When a take fails later,** the call changes nothing:

- `owlink_set_network()`, `owlink_set_networks()`, `owlink_set_event_cb()`, `owlink_start()`,
  `owlink_stop()`, `owlink_wake()` and the traffic reports return `OWLINK_ERR_LOCK`;
- `owlink_get_status()` returns `OWLINK_ERR_LOCK` with `*out` zeroed (`network_count` 0);
- `owlink_status_lines()` returns `OWLINK_ERR_LOCK` after one line,
  `Status      : unavailable (lock)`;
- `owlink_is_connected()` returns false;
- `owlink_poll()` skips only what needed the lock and retries it later
  ([`owlink_poll()`](#owlink_poll)).

A failed give after a successful take is `OWLINK_ERR_UNLOCK`, and the call's effect stands
([A failed take or give](#a-failed-take-or-give)).

## `owlink_start()`

```c
owlink_result_t owlink_start(owlink_t *m);
owlink_result_t owlink_stop(owlink_t *m);
```

`owlink_start()` requests running and `owlink_stop()` stopped. Each only records the request,
under the lock, and the last call wins; the next due `owlink_poll()` carries it out:

- **start**, from `IDLE`: `STARTED`, entering `STARTING`, which joins once the interface is up.
  The application brings the interface up once at boot, after the port's setup and before the
  first `owlink_start()` (the README's [Using it](../README.md#using-it));
- **stop**, from any other state: `leave()`, a `DISCONNECTED` when it was connected, then
  `STOPPED`, entering `IDLE`. The backoff and the escalation count start over, the next start
  begins on the first network, and the counters stay.

A pending change of networks is made in the commit of `STARTED` or `STOPPED`
([`owlink_set_network()`](#owlink_set_network)).

**Results, in order** (both functions):

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. the take fails → `OWLINK_ERR_LOCK`: nothing recorded;
4. the give fails → `OWLINK_ERR_UNLOCK`: **recorded**, carried out by the next due poll;
5. `OWLINK_OK`: recorded.

**Where:** any task, the event callback; never an interrupt. They take the lock.

## `owlink_poll()`

```c
uint32_t owlink_poll(owlink_t *m);
```

Runs the state machine and returns the milliseconds until it next needs to run. It never
waits: the caller waits that long, or calls it again sooner.

- **A due poll:** the requests first (a stop, a start, a change of networks), then the state's
  step: the link is read once (the port's `link_status()`), the transition the table gives is
  made with its port call (`join()`, `leave()`, `radio_restart()`, `scan_start()`), and its events
  are raised ([Transitions](../README.md#transitions)). In `SCANNING` it asks the port's
  `scan_poll()`; in `CONNECTED` it reads and starts the [health probes](#health-probes) and the
  [internet probe](#internet-probe), raises the internet probe's notices, and runs
  [roaming](#roaming)'s checks (`info()`, a roam scan); in `JOINING` after a roam it makes the
  roam's `join_bssid()` call once the old association has gone.
- **What it returns:** at most `poll_period_ms`, less when a state's timer (the start, join, scan
  or recovery timeout, the backoff), the probes (the next probe, or the timeout of the one in
  flight; at most 20 ms while an internet probe is in flight) or roaming (the next RSSI read or
  periodic scan, the end of a hold on a scan asked for, the timeout of the roam scan running)
  come sooner; 0 when it is due again at once. A call
  before that time only checks the wake flag and reads `now_ms()`, and returns the remaining
  time, so a superloop can call it on every pass. After `owlink_wake()` the next call runs at
  once.
- **A NULL or uninitialised `m`:** `OWLINK_DEFAULT_POLL_PERIOD_MS` (50), so a loop that waits
  what it returns never spins.
- **The event callback** runs inside it ([`owlink_event_cb_t`](#owlink_event_cb_t)).
- **Blocking:** the core never waits, but a port call can: each port says which of its SDK's
  calls block ([docs/ports.md](ports.md)).
- **The lock:** it takes the lock only around the manager's own fields, never across a port call or
  the callback: once per poll, for the wake flag and the requests, before it reads the time (a take
  can block, so the time read after it decides whether the poll is due and drives the step); once
  more in `CONNECTED`, for a traffic report, right after the link read; once more on a due poll in
  `IDLE` without a start when a change of networks is pending, to make it (with a start pending,
  `STARTED`'s commit makes it); and once per transition, and per internet notice, for its commit. An
  early poll takes it once, and none while a failed commit is kept.
- **A failed take:** when the poll's take fails there is no step and the wake flag stays set (read
  as not woken); a due poll returns `poll_period_ms`, an early one the remaining wait. When the
  report's take fails, the report stays queued and the step goes on. When the `IDLE` change's take
  fails, the change stays pending and is made at the next due poll. A transition or notice whose
  commit failed is kept and retried alone at the next due poll: no `join()`, `leave()` or
  `radio_restart()` is repeated and no failure's reason is lost. Its failed takes and gives are
  counted in `counters.lock_failures`, stored at its next successful take; a change it made before a
  failed give stands.

```c
for (;;)                                       /* the polling task, under FreeRTOS */
{
  if (rtosal_freertos_wait(owlink_poll(&wifi)))  /* woken early by the port's wake hook */
  {
    (void)owlink_wake(&wifi);
  }
}
```

**Where:** one task only, the one that polls (the superloop on bare metal): only
`owlink_poll()` changes the state, and it reads its own fields without the lock. Never from the
event callback or a port call (they run inside it), never from an interrupt.

## `owlink_wake()`

```c
owlink_result_t owlink_wake(owlink_t *m);
```

Says that something changed (the port saw a Wi-Fi or address event): the next `owlink_poll()`
runs the state machine at once instead of returning the remaining wait. Only recorded, under the
lock.

It is for an RTOS task that sleeps until the time `owlink_poll()` returned and is woken early by
a port's wake hook: once woken, the task calls `owlink_wake()`, then `owlink_poll()` (the loop
above). Without a hook, an event is seen at the next due poll, at most `poll_period_ms` later.

**The wake hook** (`owlink_wake_fn_t`, `void fn(void *arg)`) is the application's, given to a
port that sees Wi-Fi events: [`owlink_pico_w_set_wake()`](ports.md#owlink_pico_w_set_wake),
[`owlink_esp_idf_set_wake()`](ports.md#owlink_esp_idf_set_wake). The port calls it in its event
context, with the `arg` given with it. It must return at once, never block and never take the
manager's lock, so it is never `owlink_wake()` itself: it signals the polling task (a semaphore
or an event group), and that task then calls `owlink_wake()` and `owlink_poll()`. OpenRTOSAL's
`rtosal_<rtos>_wake` has its shape (`rtosal_wake_fn_t`) and pairs with `rtosal_<rtos>_wait`.
Port writers: [docs/ports.md](ports.md#writing-a-port).

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. the take fails → `OWLINK_ERR_LOCK`: not recorded;
4. the give fails → `OWLINK_ERR_UNLOCK`: **recorded**, the next `owlink_poll()` runs at once;
5. `OWLINK_OK`: recorded.

**Where:** any task, the event callback; never an interrupt, and never as the wake hook itself.
It takes the lock.

## `owlink_get_status()`

```c
owlink_result_t owlink_get_status(const owlink_t *m, owlink_status_t *out);
```

Copies the manager's status into `*out` ([`owlink_status_t`](#owlink_status_t)), in one locked
section. The transitions change the state and the counters in one locked section too, so the
copy never has the one without the other. The durations are worked out from the copy after the
lock is given back (it reads the port's `now_ms()`).

`*out` is zeroed first, every byte, whenever `out` isn't NULL. A status that wasn't read is all
zero: `network_count` 0, `state` `IDLE`. So `network_count` 0 means "not read", and the result
says why.

**Results, in order:**

1. `out` NULL → `OWLINK_ERR_NULL`, nothing written;
2. `*out` is zeroed, then: `m` NULL → `OWLINK_ERR_NULL`; not initialised →
   `OWLINK_ERR_NOT_INIT`; the take fails → `OWLINK_ERR_LOCK`. In all three `*out` stays zeroed;
3. the give fails → `OWLINK_ERR_UNLOCK`: **`*out` is filled**, a full and consistent copy;
4. `OWLINK_OK`: filled.

```c
owlink_status_t st;
owlink_result_t result = owlink_get_status(&wifi, &st);

if ((result == OWLINK_OK) || (result == OWLINK_ERR_UNLOCK))
{
  printf("%s on %s\n", owlink_state_name(st.state), st.ssid);   /* st was read */
}
```

**Where:** any task, the event callback; never an interrupt. It takes the lock.

## `owlink_get_info()`

```c
owlink_result_t owlink_get_info(const owlink_t *m, owlink_info_t *out);
```

Asks the port's `info()` for the connection details: the address, the RSSI, the channel and
the access point's BSSID, where the port has them ([`owlink_info_t`](#owlink_info_t)). They are
read live, without the manager's lock: across a change of networks they can belong to the other
network. A port shows the address only when its link reading would count it.

**Results, in order:**

1. `out` NULL → `OWLINK_ERR_NULL`, nothing written;
2. `*out` is zeroed, then: `m` NULL → `OWLINK_ERR_NULL`;
3. not initialised → `OWLINK_ERR_NOT_INIT`;
4. `OWLINK_OK`: the port's `info()` filled what it has.

It takes no lock, so it never returns `OWLINK_ERR_LOCK` or `OWLINK_ERR_UNLOCK`.

**Where:** any task the port's `info()` allows ([Where to call what](#where-to-call-what)), the
event callback; never an interrupt.

## `owlink_get_scan_entry()`

```c
owlink_result_t owlink_get_scan_entry(const owlink_t *m, uint16_t index,
                                      owlink_scan_entry_t *out);
```

Copies result `index` (from 0) of the port's latest scan into `*out`
([`owlink_scan_entry_t`](#owlink_scan_entry_t)): the scan the manager made before choosing a
network ([Choosing the network](#choosing-the-network)), or the one in progress. Like
`owlink_get_info()`, it asks the port without the manager's lock. The application can't start a
scan of its own.

```c
owlink_scan_entry_t entry;
uint16_t i = 0U;

while (owlink_get_scan_entry(&wifi, i, &entry) == OWLINK_OK)
{
  printf("%s %d dBm channel %u\n", (entry.ssid[0] != '\0') ? entry.ssid : "(hidden)",
         (int)entry.rssi_dbm, (unsigned int)entry.channel);
  i++;
}
```

- **What the port keeps:** one result per access point (BSSID), the stronger reading when one is
  seen twice, at most 16 (the strongest kept when there are more): the networks of the list and
  any others in range.
- **How long:** a scan's results stay until the next scan starts; `leave()`, `join()` and a
  connection keep them. A new scan clears them, and while it runs the port holds none or some of
  its results ([docs/ports.md](ports.md#scanning)).

**Results, in order:**

1. `out` NULL → `OWLINK_ERR_NULL`, nothing written;
2. `*out` is zeroed, then: `m` NULL → `OWLINK_ERR_NULL`;
3. not initialised → `OWLINK_ERR_NOT_INIT`;
4. the port can't scan → `OWLINK_ERR_UNSUPPORTED`;
5. no result at `index` → `OWLINK_ERR_NO_ENTRY`, `*out` zeroed;
6. `OWLINK_OK`: `*out` filled, its SSID terminated.

It takes no lock, so it never returns `OWLINK_ERR_LOCK` or `OWLINK_ERR_UNLOCK`.

**Where:** any task, the event callback; never an interrupt.

## `owlink_get_network_state()`

```c
owlink_result_t owlink_get_network_state(const owlink_t *m, size_t index,
                                         owlink_network_state_t *out);
```

Copies network `index`'s failures and cooldown into `*out`
([`owlink_network_state_t`](#owlink_network_state_t), [Cooldown](#cooldown)). Like
`owlink_get_status()`, it copies what it needs under the lock (the network's record, the list's
length and the clock) and works out the time left after the give, with the port's `now_ms()`.

```c
owlink_network_state_t ns;
size_t i = 0U;

while (owlink_get_network_state(&wifi, i, &ns) == OWLINK_OK)
{
  printf("network %u: %u failed, %s\n", (unsigned int)i, (unsigned int)ns.failures,
         ns.cooling ? "cooling" : "available");
  i++;
}
```

- **Cooldowns off** (`cooldown_ms` 0): every network reads 0 failures and not cooling.
- **A list of more than eight networks:** the manager tracks eight at once, and a network it
  doesn't track reads 0 failures and not cooling ([Cooldown](#cooldown)).

**Results, in order:**

1. `out` NULL → `OWLINK_ERR_NULL`, nothing written;
2. `*out` is zeroed, then: `m` NULL → `OWLINK_ERR_NULL`; not initialised →
   `OWLINK_ERR_NOT_INIT`; the take fails → `OWLINK_ERR_LOCK`. In all three `*out` stays zeroed;
3. under the lock, `index` past the list → `OWLINK_ERR_NO_ENTRY`, `*out` zeroed (checked there
   because the list can change);
4. the give fails → `OWLINK_ERR_UNLOCK`: **`*out` is filled** when `index` was in the list;
5. `OWLINK_OK`: filled.

**Where:** any task, the event callback; never an interrupt. It takes the lock.

## `owlink_get_history()`

```c
owlink_result_t owlink_get_history(const owlink_t *m, uint32_t after,
                                   owlink_history_entry_t *out);
```

Copies the oldest kept entry numbered after `after` into `*out`
([`owlink_history_entry_t`](#owlink_history_entry_t)). A reader starts from the number before
the oldest kept, `counters.events - history_count` from one `owlink_get_status()`, then passes
the latest number it read: it gets every event once, in order. One that fell behind (more events
than the history holds since its last read) gets the oldest kept, and the gap in the numbers
says how many it missed.

```c
static uint32_t seen;                          /* the latest number read */
owlink_status_t st;
owlink_history_entry_t e;
owlink_result_t result = owlink_get_status(&wifi, &st);  /* once, at start */

if ((result == OWLINK_OK) || (result == OWLINK_ERR_UNLOCK))     /* read: filled */
{
  seen = st.counters.events - st.history_count;
}

/* Then, each time round: */
while (owlink_get_history(&wifi, seen, &e) == OWLINK_OK)
{
  if (e.number != seen + 1U)
  {
    printf("%lu events not kept\n", (unsigned long)(e.number - seen - 1U));
  }
  printf("#%lu %s %s\n", (unsigned long)e.number, owlink_event_name(e.id), e.ssid);
  seen = e.number;
}
```

- **Which entry,** with `newest` = `counters.events`, `count` = `history_count` and
  `d = newest - after` (modulo 2^32): none when `count` or `d` is 0; the oldest kept, number
  `newest - count + 1`, when `d` is above `count`; else number `after + 1`.
- **Start from the status, not from 0:** from 0 works until the numbers wrap; while the kept
  numbers straddle the wrap, a reader started from 0 skips those up to and including 0.
- **After its own `owlink_init()`** the application starts its reader over from the status: an
  `after` kept from before reads as ahead, and gets the oldest kept, only while it is above the
  new numbers; below them it skips entries with no gap to show.
- **One entry per call,** under its own take of the lock: the lock is never held across a loop.
  `age_ms` is worked out after the give, with the port's `now_ms()`, as `owlink_get_status()`
  does.

**Results, in order:**

1. `out` NULL → `OWLINK_ERR_NULL`, nothing written;
2. `*out` is zeroed, then: `m` NULL → `OWLINK_ERR_NULL`; not initialised →
   `OWLINK_ERR_NOT_INIT`; the take fails → `OWLINK_ERR_LOCK`. In all three `*out` stays zeroed;
3. under the lock, no such entry (the history off or empty, or nothing newer) →
   `OWLINK_ERR_NO_ENTRY`, `*out` zeroed;
4. the give fails → `OWLINK_ERR_UNLOCK`: **`*out` is filled** when there was an entry, zeroed
   when not (an entry's `ssid` is never empty);
5. `OWLINK_OK`: filled.

**Where:** any task, the event callback; never an interrupt. It takes the lock.

## `owlink_is_connected()`

```c
bool owlink_is_connected(const owlink_t *m);
```

True in `CONNECTED` only. A predicate, not a result: it is false also when it can't tell (`m`
NULL, not initialised, or the lock's take failed), and `owlink_get_status()` says which. It takes
the lock and ignores a failed give (it returns what it read).

**Where:** any task, the event callback; never an interrupt.

## `owlink_report_no_traffic()`

```c
owlink_result_t owlink_report_no_traffic(owlink_t *m, uint32_t connection);
```

The application's own check (a probe of the gateway or of a host on the LAN) saw no traffic on
connection `connection`. A link can report connected and carry no traffic (a hung driver, an
access point that lost its own link): only the application's traffic shows it, so the
application checks and reports, and the manager rejoins and, after repeated failures, restarts
the radio. What to probe and how: the README's [Checking traffic](../README.md#checking-traffic).
For a ping of the gateway the manager can check by itself: [Health probes](#health-probes); the
reports are for the application's own checks, such as a DNS or HTTP request to a service on the
LAN.

**The connection's number:** `connection` names the connection the probe ran on: the `CONNECTED`
event's `connection`, or `owlink_status_t.connection` taken when the probe started (0 outside
`CONNECTED`). Every entry to `CONNECTED` gets a new number, from 1; `stop()` and changes of
networks don't restart the count, so an old number never comes back (until the count wraps,
after 2^32 − 1 connections; 0 is never a connection's number). `owlink_init()` starts it over.

**Recorded only while `CONNECTED` with that connection current:** `OWLINK_OK` means recorded,
queued for the next due `owlink_poll()`, not carried out yet. Outside `CONNECTED` the report is
`OWLINK_ERR_NOT_CONNECTED`. A probe that spanned a reconnect, even to the same network, is
`OWLINK_ERR_STALE`: nothing is recorded; probe again with the new number.

**Carried out** by the next due poll while the link still reads `UP`: `leave()`, `DISCONNECTED`
and `FAILED` with `OWLINK_REASON_NO_TRAFFIC`, then the backoff and a rejoin (with a list, of the
next network). When the link's own reading leaves `CONNECTED` first, the report ends with that
connection. `NO_TRAFFIC` counts towards a radio restart, and a connection made after it doesn't
reset that count until [`owlink_report_traffic_ok()`](#owlink_report_traffic_ok). The last
report wins: a later report about the connection replaces one not yet carried out.

The check must not hold up the polling task: start a request on one pass of the loop and look
for its answer on later ones, as here, or run it in a task of its own. `probe_due()`,
`probe_start()` and `probe_finished()` stand for the application's own request (a DNS query, an
HTTP `HEAD`), each returning at once:

```c
/* From the application's loop or task, each time round: */
static bool probing = false;
static uint32_t connection;
owlink_status_t st;
owlink_result_t result;
bool ok;

if (!probing && probe_due())                   /* every 30 s or so */
{
  (void)owlink_get_status(&wifi, &st);         /* not read: zeroed, so connection 0 */
  connection = st.connection;                  /* taken when the probe starts */
  if (connection != 0U)
  {
    probing = probe_start();                   /* sends a request, returns at once */
  }
}
else if (probing && probe_finished(&ok))       /* the reply came, or its 5 s timeout passed */
{
  probing = false;
  result = ok ? owlink_report_traffic_ok(&wifi, connection)
              : owlink_report_no_traffic(&wifi, connection);
  if ((result == OWLINK_ERR_NOT_CONNECTED) || (result == OWLINK_ERR_STALE))
  {
    /* not connected, or a new connection since: the next probe checks the current one */
  }
}
```

**Results, in order:**

1. `m` NULL → `OWLINK_ERR_NULL`;
2. not initialised → `OWLINK_ERR_NOT_INIT`;
3. the take fails → `OWLINK_ERR_LOCK` (checked before the state: a failing lock outside
   `CONNECTED` gives `OWLINK_ERR_LOCK`);
4. not `CONNECTED` → `OWLINK_ERR_NOT_CONNECTED`;
5. `connection` isn't the current connection's number → `OWLINK_ERR_STALE`;
6. `OWLINK_OK`: recorded.

A failed give after 4, 5 or 6 gives `OWLINK_ERR_UNLOCK`; the report is then recorded only in
case 6.

**Where:** any task, a port call, the event callback; on bare metal the superloop; never an
interrupt. It takes the lock.

## `owlink_report_traffic_ok()`

```c
owlink_result_t owlink_report_traffic_ok(owlink_t *m, uint32_t connection);
```

The application's check passed on connection `connection`: after a `NO_TRAFFIC` failure the
escalation count starts over, as connecting normally does. Report it whenever a probe passes
after a failed one (reporting every passing probe does no harm). The next due `owlink_poll()`
applies it right after it reads the link (a report made during that read counts), whatever the
reading.

It is numbered, recorded and checked as
[`owlink_report_no_traffic()`](#owlink_report_no_traffic): the same results in the same order,
the same contexts, and the last report wins.

## Health probes

With `health_period_ms` set (0, the default, turns them off) the manager checks the connection
itself. In `CONNECTED` it sends an ICMP echo (a ping) through the port every `health_period_ms` to
`health_target`, by default 0.0.0.0, the station's gateway. `health_failures` failed probes in a
row (2 by default) end the connection as a `NO_TRAFFIC` report does: `leave()`, `DISCONNECTED`,
`FAILED` with `OWLINK_REASON_NO_TRAFFIC`, the backoff and a rejoin, counting towards a radio
restart. An answered probe proves the connection, as `owlink_report_traffic_ok()` does.

```c
owlink_config_t cfg;

(void)owlink_config_defaults(&cfg);
cfg.health_period_ms = 30000U;                 /* a ping of the gateway every 30 s */
result = owlink_init(&wifi, &port, &cfg, SSID, PASSWORD);  /* UNSUPPORTED: the port can't */
```

- **The probe** is the port's ([docs/ports.md](ports.md#probes)): lwIP's raw API on the Pico SDK
  and arduino-pico (when lwIP has `LWIP_RAW`), `esp_ping` on ESP-IDF and Arduino ESP32, `+PING`
  on the UNO R4 (which holds `loop()` about 1 s per probe), a raw socket in MicroPython. Health
  on with a port that has none: `owlink_init()` and `owlink_init_networks()` return
  `OWLINK_ERR_UNSUPPORTED`.
- **When:** the first probe a period after `CONNECTED` is entered, each next one a period after
  the poll that read the previous one's result (on a port without a wake hook, up to a poll
  period after it ended). A probe starts only on a poll that reads the link `UP` and makes no
  transition. `owlink_poll()` returns no more than the time to the next probe, or to the
  timeout of the one in flight.
- **The timeout:** each due poll reads the probe before it applies `health_timeout_ms`, so a probe
  that ended keeps its result, even when read late; one still running past the timeout counts as
  failed. The timeout runs from when the port's `probe_start()` returned.
- **Skipped:** a probe the port couldn't send (no gateway, no buffer, the port's own limit) counts
  in `probes_skipped`, not as a failure, and is tried again a period later. A send error is a
  failed probe: that is the hung driver the probes are for.
- **Leaving `CONNECTED`** (for `RECOVERING` too) abandons the probe in flight and starts the count
  of failed probes over: a failure never carries into the next connection.
- **One poll in `CONNECTED`, in this order:** the link is read; the application's OK report
  proves the connection (and the count of failed probes starts over); the
  [internet probe](#internet-probe)'s result, whose pass does the same; then the probe's result: an
  answer proves the connection too, a failure adds one to the count; then the driver's rows win
  (a link that reads `JOINING`, `NO_IP`, `DOWN`, `FAILED` or `OFF`: the failure was counted, the
  transition is the driver's). Only with the link `UP` do the application's `NO_TRAFFIC` report, or
  the count reaching `health_failures`, rejoin with `NO_TRAFFIC`. So an OK report and a failed
  probe in the same poll leave a count of 1. The probes never touch the application's reports.
- **Counted** in `counters.probes` (sent, abandoned ones included), `probe_failures` (failed or
  timed out) and `probes_skipped`. They are stored at the polling task's next successful take of
  the lock, so a reading can lag one poll; at a `FAILED` event they are current.
  `owlink_status_t.health_on` says whether the probes are on, and the status lines add a `Health`
  line.
- **What it shows:** the gateway's answer shows that the link to the router carries traffic.
  The internet beyond it is the [internet probe](#internet-probe)'s to check; a server on the
  LAN stays the application's, through the traffic reports.

## Internet probe

With `inet_period_ms` set (0, the default, turns it off) the manager checks the internet beyond
the router while connected: a DNS query for `inet_host` (`OWLINK_INET_DNS`, the default), or an
HTTP GET of `inet_path` from `inet_host` (`OWLINK_INET_HTTP`) that passes when the server answers
`inet_status` (204, as Google's connectivity check answers). A dead upstream link, a DNS server
that doesn't answer (the DNS kind, or HTTP by name) and a captive portal's redirect (the HTTP
kind) all pass the gateway's [ping](#health-probes) but fail the internet probe. By default its
limit doesn't rejoin: the station stays connected and the manager raises
`OWLINK_EVENT_INTERNET_DOWN`.

```c
owlink_config_t cfg;

(void)owlink_config_defaults(&cfg);
cfg.inet_period_ms = 60000U;                   /* an HTTP probe every minute */
cfg.inet_kind = (uint8_t)OWLINK_INET_HTTP;
cfg.inet_host = "connectivitycheck.gstatic.com";
cfg.inet_path = "/generate_204";               /* answers 204 */
result = owlink_init(&wifi, &port, &cfg, SSID, PASSWORD);  /* UNSUPPORTED: the port can't */
```

- **No default host:** the application names one. Connectivity-check URLs suit HTTP:
  `connectivitycheck.gstatic.com` `/generate_204` answers 204; `www.msftconnecttest.com`
  `/connecttest.txt` and `captive.apple.com` `/hotspot-detect.html` answer 200 (set
  `inet_status` to 200). For DNS, a name the device needs. The strings are kept as pointers.
- **DNS:** a query of the manager's own (the port's, through the shared helpers in
  `owlink_map.h`) for the name's address, to `inet_dns_server` (0.0.0.0, the default: the
  station's DNS server from DHCP). Never the stack's resolver or its cache: a pass needs an
  answer now.
- **HTTP:** the host resolved the same way, or used as it is when it is a strict dotted IPv4
  address (four parts of 0 to 255, no leading zero); plain HTTP/1.1 on `inet_port` (80) with
  `Connection: close`. Only the status line is read, then the connection is closed. No TLS, no
  IPv6, no body check.
- **The ports:** lwIP's UDP and TCP on the Pico SDK and arduino-pico, non-blocking sockets on
  ESP-IDF, Arduino ESP32 and the MicroPython board links
  ([docs/ports.md](ports.md#internet-probes)); none on the UNO R4, whose bridge's DNS and TCP calls
  block. With the probe on, a port without the kind's two functions makes the init functions return
  `OWLINK_ERR_UNSUPPORTED`.

| Code | Kind | Means |
|---|---|---|
| 0 | DNS | an answer with an IPv4 address: a pass |
| 1 to 15 | DNS | the answer's RCODE (3: no such name): a failure |
| 100 to 599 | HTTP | the response's status: a pass when it is `inet_status` (a portal's redirect, 302, fails) |
| -1 | both | no answer: a timeout, a refused or reset connection, a close before any byte of the response, a connect or send that failed |
| -2 | both | no address: for DNS, an answer with RCODE 0 and no IPv4 address (NODATA); for HTTP, any DNS failure while it resolves its host, by its deadline included |
| -3 | both | a malformed response: a DNS answer to our query that doesn't parse; an HTTP status line that isn't `HTTP/1.x NNN`, a code outside 100 to 599, or a close before the line was decided |

- **When:** the first probe at the first poll that reads the link `UP` after `CONNECTED` is
  entered, so the internet state is known soon after a join or a roam; each next one
  `inet_period_ms` after the poll that read the previous one's result, or found the start
  refused. A probe starts only on a poll that reads the link `UP` and makes no transition, after
  the health probe's start. Not while a [roam scan](#roaming) runs, and no roam scan starts while
  an internet probe is in flight: a roam scan asked for starts at the first poll with neither
  probe in flight (at the latest, the later of their deadlines).
- **The timeout:** `inet_timeout_ms` (5000) for the whole probe: the query, the connection and
  the response, from when the port's start returned. The port decides the probe at the same
  deadline on its own clock and closes it (the lwIP HTTP module's connected PCB is aborted by its
  own callbacks within 500 ms), and may report its own result there (-2 while HTTP still
  resolves). Each due poll reads the probe before the timeout applies. While
  a probe is in flight `owlink_poll()` waits at most 20 ms (`OWLINK_INET_POLL_MS`), since the
  socket ports advance the probe at each read.
- **A pass** (DNS code 0, HTTP `inet_status`) proves the connection, as
  `owlink_report_traffic_ok()` does, and starts the count of failed probes over; the internet
  reads OK, with `OWLINK_EVENT_INTERNET_UP` if it didn't already.
- **A failure** adds one to the count. At `inet_failures` (2) in a row the internet reads down:
  `OWLINK_EVENT_INTERNET_DOWN`, still connected; the probes go on, the count keeps growing, and
  the next pass raises `INTERNET_UP`. With `inet_rejoin`, the limit instead ends the connection
  as `health_failures` does: `leave()`, `FAILED` with `NO_TRAFFIC`, a rejoin counting towards a
  radio restart, and no `INTERNET_DOWN`.
- **Skipped:** a probe the port couldn't start (no DNS server, no socket or PCB, both of the
  lwIP HTTP probe's slots still closing) counts in `inet_skipped`, not as a failure, and is
  tried again a period later.
- **The notices,** `INTERNET_UP` and `INTERNET_DOWN`, enter no state: raised in `CONNECTED`,
  the state, its time and the connection's number stay. `raw` carries the probe's code,
  `connection` the current connection's number, `ssid` the network in use, `reason` `NONE`; the
  [history](#owlink_set_history) keeps them. A notice comes on a poll that reads the link `UP`
  and makes no transition, before roaming's check; a change decided at a poll that leaves
  `CONNECTED` is dropped. When its take of the lock fails, it is kept and retried alone at the
  next due poll, as a transition's commit, and that poll does nothing else.
- **Leaving `CONNECTED`** abandons the probe in flight and starts the count over, and the
  internet reads `OWLINK_INTERNET_UNKNOWN` again, with no event: the `DISCONNECTED` says it.
- **One poll in `CONNECTED`, in this order:** the link read; the application's traffic report;
  the internet probe's result; the health probe's result; the driver's rows (a link that reads
  `JOINING`, `NO_IP`, `DOWN`, `FAILED` or `OFF`); the `NO_TRAFFIC` rejoins (the report, the
  health limit, the internet limit with `inet_rejoin`); with the link `UP` and staying, a notice,
  then roaming's check, then the probes due. So a pass read at a poll whose link reads `JOINING`
  proves the connection but raises no `INTERNET_UP`. The health probe and the internet probe
  each keep their own count; an internet pass, as an OK report, also starts the health count
  over, while a health answer leaves the internet count alone.
- **Counted** in `counters.inet_probes` (started), `inet_failures` (failed or timed out) and
  `inet_skipped`, stored at the polling task's next successful take of the lock, as the health
  probes' counters. `owlink_status_t.inet_on`, `inet_state` (`OWLINK_INTERNET_UNKNOWN`, `_OK`,
  `_DOWN`) and `inet_code` (the latest result's code, 0 before any), and the status lines add an
  `Internet` line.
- **MicroPython:** the same keywords (`inet_kind=owlink.INET_DNS` or `owlink.INET_HTTP`,
  `inet_dns_server=(a, b, c, d)`), `EVENT_INTERNET_UP` and `EVENT_INTERNET_DOWN`,
  `status()["inet_state"]` (`INTERNET_UNKNOWN`, `INTERNET_OK`, `INTERNET_DOWN`); the timers at
  most 2^28 ms. The board links run it where the build has `socket` and `select.poll()`; else
  the kind raises `ValueError`.

## Roaming

With `roam_rssi_dbm` or `roam_scan_ms` set (both 0, the default, turn it off) the manager looks
for a stronger access point while connected, and moves to it. Either trigger, or both, asks for
a **roam scan**:

- **The weak signal** (`roam_rssi_dbm`, a negative dBm value): the RSSI is read from the port's
  `info()` every `roam_check_ms` (5000 by default), the first time a period after `CONNECTED` is
  entered. Two reads below `roam_rssi_dbm` in a row ask for a scan; any other read (equal,
  stronger, or no RSSI) counts from 0 again.
- **The period** (`roam_scan_ms`): a scan is asked for `roam_scan_ms` after `CONNECTED` is
  entered, then `roam_scan_ms` after each roam scan's start.

```c
owlink_config_t cfg;

(void)owlink_config_defaults(&cfg);
cfg.roam_rssi_dbm = -75;            /* a roam scan when the RSSI reads below -75 dBm twice */
result = owlink_init(&wifi, &port, &cfg, SSID, PASSWORD);  /* UNSUPPORTED: the port can't */
```

- **The ports:** roaming needs the scan and `join_bssid`: the Pico SDK, ESP-IDF, Arduino ESP32
  and arduino-pico ports ([docs/ports.md](ports.md#roaming)). With roaming on, the UNO R4 and a
  port without either make the init functions return `OWLINK_ERR_UNSUPPORTED`; the MicroPython
  board links can't scan, so the twin raises `ValueError` there.
- **When a scan starts:** on a poll that reads the link `UP` and makes no other transition, once
  `roam_scan_min_ms` (60000) has passed since the latest roam scan's start (in this connection or an
  earlier one), and never while a [health](#health-probes) or [internet](#internet-probe) probe is
  in flight, since a scan can delay its reply. A start the port refuses (its own scan still running,
  after a `LINK_INTERRUPTED` for one) is retried `roam_check_ms` later (a poll period later with
  only the periodic trigger on), still asked for. While a roam scan runs no probe starts: a probe
  that came due starts at the poll that reads the scan's end. Due at the same poll, the scan comes
  first.
- **The scan** ends when the port reports it done or failed, or at `scan_timeout_ms` (which must
  not be 0 with roaming on). The port is asked before the timeout applies, so a scan that ended
  keeps its results however late the poll that reads it. Only one that reported done leads to a
  decision. While the radio scans off the station's channel, traffic pauses
  ([docs/ports.md](ports.md#roaming)).
- **The decision:** the current RSSI and access point from `info()` (without either, no move:
  the current access point couldn't be excluded), then the strongest candidate that reads at
  least `roam_margin_db` (8) dB above it; ties go to the earlier network in the list, then to
  the earlier scan result. With `OWLINK_ROAM_SAME_SSID` (the default) the candidates are the
  network in use's [eligible entries](#pinned-access-points) as `scan_bssid` defines them,
  whether or not `scan_bssid` is set: its SSID, a usable BSSID, open or secured as the network
  is. A pinned network in use never roams to another of its own access points. With
  `OWLINK_ROAM_LIST` the other networks of the list are candidates too, unless they are
  [cooling](#cooldown); a pinned one only through its pin. The current access point is never a
  candidate.
- **The move** is break-before-make: `leave()`, then `DISCONNECTED` and `JOINING`, both with
  reason `OWLINK_REASON_ROAMING`, the `JOINING` naming the target's BSSID. The roam's
  `join_bssid()`, to the target with its channel as a hint (which the cyw43 ports don't pass:
  [docs/ports.md](ports.md#bssid-joins)), comes once the old association has gone (the
  link stops reading `LEAVING`, or `leave_timeout_ms` after the move), as every join waits.
  The station is offline for that join and its DHCP: about 5 s on a Pico W (5.2 s measured,
  from the move to `CONNECTED`). Its `join_timeout_ms` runs from the
  `join_bssid()` call. A `join_bssid()` that can't start gives `leave()` and `FAILED` with
  `DRIVER_ERROR`, as any join.
- **A failed roam** (the first `FAILED` after the move): `failure_ssid` names the target's
  network, and the next join is a plain retry of the network the roam left, by SSID (or its
  pin), as after a drop. The failure counts towards no cooldown; the backoff and the escalation
  run by its reason, as for any failure. The failed target is skipped by the next 5 roam scans
  that report done (one that fails or times out uses none of the 5).
  If the retry fails too, the usual rules apply. Any other transition before that (a change of
  networks, `stop()`) ends the roam: nothing of it is acted on later.
- **Leaving `CONNECTED`** forgets a roam scan and a scan asked for; the triggers start over at
  the next entry. The port abandons its scan on the exits that call `leave()` or `join()`; on
  `LINK_INTERRUPTED`, the interface going off and a return from `RECOVERING`, the port's scan
  runs on and ends by itself, and the next roam scan's start may be refused meanwhile (and
  retried, as above).
- **Counted** in `counters.roams` (moves started) and `roam_scans` (roam scans started; stored at
  the polling task's next successful take of the lock, as the probes' counters).
  `owlink_status_t.roam_on` says whether roaming is on, and the status lines add a `Roaming`
  line. The events and the [history](#owlink_set_history) show a roam as `DISCONNECTED` and
  `JOINING` with `ROAMING`; a port's reading with that reason is taken as one without a reason.
- **What it isn't:** 802.11k/v/r. The manager's own scans and joins, break-before-make. On cyw43
  the firmware may also roam by itself ([docs/ports.md](ports.md#roaming)).
- **MicroPython:** the same, with `roam_scope=ROAM_SAME_SSID` or `ROAM_LIST`; `roam_check_ms`,
  `roam_scan_ms` and `roam_scan_min_ms` are at most 2^28 ms (3.1 days).

## `owlink_status_lines()`

```c
#include "owlink_status.h"

owlink_result_t owlink_status_lines(const owlink_t *m, owlink_line_fn emit,
                                    void *ctx);
```

Passes the status of `m` to `emit`, one line per call: `emit(ctx, line)`. Each line has no line
ending and is valid only during the call ([`owlink_line_fn`](#owlink_line_fn)); the password
never appears. It reads the status with `owlink_get_status()` and the connection details with
`owlink_get_info()`, and `emit` runs without the manager's lock. It formats with `snprintf()`
into a 128-byte line buffer on the stack, in its own file: a firmware that doesn't call it
doesn't link it. For example:

```text
State       : BACKOFF for 3 s
SSID        : MyNetwork
IP          : none
Last failure: AUTH_FAILED (code 202), 3 s ago
Hint        : check the password (a weak signal can cause this too)
Joins       : 2 attempts, 1 connected, 1 failures
Disconnects : 1
Restarts    : 0 radio restarts
Next retry  : in 1.4 s
```

| Line | When |
|---|---|
| `State       : <state> for <n> s` | always: the state's name and the whole seconds in it |
| `SSID        : <ssid>` | always: the network in use or tried next (with a choosing policy or cooldowns, outside `JOINING`, `CONNECTED` and `RECOVERING` the latest tried); with several networks `SSID        : <ssid> (<i> of <count>)`, its place in the list from 1 |
| `IP          : <a.b.c.d>`, or `IP          : none` | always, from the port's `info()` |
| `RSSI        : <n> dBm` | where the port reports it |
| `Channel     : <n>` | where the port reports it |
| `BSSID       : <aa:bb:cc:dd:ee:ff>` | where the port reports the access point the station is on, in lowercase hex |
| `Last failure: <REASON> (code <raw>), <n> s ago` | after a failure: its reason, the platform's code and its age; with several networks and its network known, `Last failure: <REASON> (code <raw>) on <ssid>, <n> s ago`; before any failure, `Last failure: none` |
| `Hint        : <text>` | after a failure that has one ([`owlink_reason_hint()`](#owlink_reason_hint)) |
| `Joins       : <a> attempts, <c> connected, <f> failures` | always |
| `Disconnects : <n>` | always |
| `Restarts    : <n> radio restarts` | always |
| `Health      : <n> probes, <f> failed, <s> skipped` | with the [health probes](#health-probes) on: sent, failed or timed out, skipped |
| `Cooldown    : <n> cooling, <c> cooldowns` | with [cooldowns](#cooldown) on: the networks cooling now, the cooldowns started |
| `Roaming     : <r> roams, <s> scans` | with [roaming](#roaming) on: the moves started, the roam scans started |
| `Internet    : <state>, <n> probes, <f> failed, <s> skipped` | with the [internet probe](#internet-probe) on: `unknown`, or `OK` or `down` with the latest result's kind and code (`(DNS 0)`, `(HTTP 204)`, `(HTTP 302)`; -1 to -3 by name: `(DNS no answer)`, `(HTTP no address)`, `(HTTP bad response)`), so one failure below the limit shows as `OK (HTTP 302)`; then the probes started, failed or timed out, skipped |
| `Lock        : <n> failures` | when the polling task's lock failed (`counters.lock_failures` above 0) |
| `Next retry  : in <s>.<tenths> s` | in `BACKOFF` |

**Results, in order:**

1. `m` or `emit` NULL → `OWLINK_ERR_NULL`, nothing emitted;
2. otherwise the result of `owlink_get_status()`:
   - `OWLINK_ERR_NOT_INIT`, after one line: `Status      : not initialised`;
   - `OWLINK_ERR_LOCK`, after one line: `Status      : unavailable (lock)`;
   - `OWLINK_ERR_UNLOCK` and `OWLINK_OK`, after every line (the status was read).

`owlink_get_info()`'s own result is ignored: details it couldn't read stay zeroed (`IP` none, no
`RSSI`, `Channel` or `BSSID` line).

**Where:** any task the port's `info()` allows ([Where to call what](#where-to-call-what)), the
event callback; never an interrupt. It takes the lock (in `owlink_get_status()`) and calls the
port's `info()` and `now_ms()`.

## `owlink_history_lines()`

```c
#include "owlink_status.h"

owlink_result_t owlink_history_lines(const owlink_t *m, owlink_line_fn emit, void *ctx);
```

Passes the [event history](#owlink_set_history) of `m` to `emit`, one line per call, as
[`owlink_status_lines()`](#owlink_status_lines) does: a header, then one line per kept entry,
oldest first. It is in `owlink_status.c`, linked only when called. Its frame is about 570 bytes
on a Cortex-M0+ (a 160-byte line buffer, an `owlink_status_t` and an entry), plus what
`snprintf()` uses. It reads the header with `owlink_get_status()` and each entry with
`owlink_get_history()`: the lock is taken once per line, plus once for the read that ends the
entries, and `emit` runs without it.
For example, with a history of 4:

```text
History     : 4 of 44 events
#41 125.3 s ago: JOINING Home (02:11:22:33:44:55)
#42 105.3 s ago: FAILED Home, JOIN_TIMEOUT (code 0), retry in 1.0 s
#43 104.1 s ago: JOINING Phone
#44 101.9 s ago: CONNECTED Phone, connection 3
```

| Line | When |
|---|---|
| `History     : <count> of <events> events` | first: the entries kept, and `counters.events` (the latest number, which wraps) |
| `History     : off` | without a history: the only line |
| `#<number> <s>.<tenths> s ago: <EVENT> <ssid>` | each entry, then where they apply: ` (<bssid>)` (a join to an access point), `, <REASON>` (a reason other than `NONE`; with ` (code <raw>)` on `FAILED` and `DISCONNECTED`), `, connection <n>` (`CONNECTED`), `, code <raw>` (`INTERNET_UP` and `INTERNET_DOWN`), `, retry in <s>.<tenths> s` (`FAILED`) |

- **Up to the newest at the header:** events that come during the dump wait for the next call,
  an entry overwritten during it is skipped (its number missing from the output), and a history
  set again ends the entries.

**Results, in order:**

1. `m` or `emit` NULL → `OWLINK_ERR_NULL`, nothing emitted;
2. `owlink_get_status()`'s `OWLINK_ERR_NOT_INIT`, after one line `History     : not initialised`;
   its `OWLINK_ERR_LOCK`, after one line `History     : unavailable (lock)`;
3. otherwise, after the header and the entries: `OWLINK_ERR_LOCK` when a take failed during
   them, after a last line `History     : unavailable (lock)`; else `OWLINK_ERR_UNLOCK` when a
   give failed, the header's included; else `OWLINK_OK`.

**Where:** any task, the event callback; never an interrupt. It takes the lock (once per line,
plus one) and calls the port's `now_ms()`.

## `owlink_reason_hint()`

```c
const char *owlink_reason_hint(owlink_reason_t reason);
```

What to check after a failure that needs the user, or NULL. The status lines show it as `Hint`.

| Reason | Hint |
|---|---|
| `OWLINK_REASON_AUTH_FAILED` | check the password (a weak signal can cause this too) |
| `OWLINK_REASON_AP_NOT_FOUND` | check that the access point is on and in range |
| `OWLINK_REASON_CONNECT_FAILED` | check the password and the access point |
| `OWLINK_REASON_JOIN_TIMEOUT` | check the password, the access point and the signal |
| `OWLINK_REASON_NO_TRAFFIC` | check the router, or the address the application checks |

A join timeout gets a hint because a platform that can't classify join failures (the UNO R4
WiFi) reports them all as `JOIN_TIMEOUT`. Every other reason, a value out of range included,
gives NULL. The strings are constants. **Where:** anywhere.

## `owlink_result_name()`

```c
const char *owlink_result_name(owlink_result_t result);
```

The code's name without its prefix: `"OK"` for `OWLINK_OK`, `"ERR_NULL"` for `OWLINK_ERR_NULL`,
and so on to `"ERR_BSSID"`; `"?"` for a value out of range, a negative one included. A
constant string. **Where:** anywhere.

## `owlink_state_name()`

```c
const char *owlink_state_name(owlink_state_t state);
```

The state's name without its prefix (`"IDLE"` for `OWLINK_STATE_IDLE`, `"STARTING"`, …), for
logs and the status lines; `"?"` for a value out of range, a negative one included. **Where:**
anywhere.

## `owlink_reason_name()`

```c
const char *owlink_reason_name(owlink_reason_t reason);
```

The reason's name without its prefix (`"NONE"` for `OWLINK_REASON_NONE`, `"AUTH_FAILED"`, …);
`"?"` for a value out of range, a negative one included. **Where:** anywhere.

## `owlink_event_name()`

```c
const char *owlink_event_name(owlink_event_id_t id);
```

The event's name without its prefix (`"STARTED"` for `OWLINK_EVENT_STARTED`, `"JOINING"`, …);
`"?"` for a value out of range, a negative one included. **Where:** anywhere.

## `owlink_config_check()`

```c
owlink_result_t owlink_config_check(const owlink_config_t *cfg);
```

The configuration checks `owlink_init()` makes that need no port, so a configuration can be
checked before it is stored or sent anywhere ([the store](storage.md) saves only what passes):

1. `cfg` NULL → `OWLINK_ERR_NULL`;
2. a value outside its [limits](#owlink_config_t) → `OWLINK_ERR_CONFIG`;
3. `OWLINK_OK`.

What it can't check without a port comes at `owlink_init()`: health probes, `scan_bssid`, roaming
or the internet probe's kind on a port that can't do them (`OWLINK_ERR_UNSUPPORTED`).
`owlink_init()` calls the same checks, so the two always agree. **Where:** anywhere: it touches
only `cfg`.

## `owlink_networks_check()`

```c
owlink_result_t owlink_networks_check(const owlink_network_t *networks,
                                      const owlink_bssid_t *bssids, size_t count);
```

The checks of a list (as `owlink_init_networks_bssid()` takes it; `bssids` NULL: no pins) that
need no port:

1. `networks` NULL → `OWLINK_ERR_NULL`;
2. `count` 0 or above `OWLINK_NETWORKS_MAX` → `OWLINK_ERR_NETWORKS`;
3. each entry in turn, the first bad one's code: its SSID (`OWLINK_ERR_SSID`), its password's
   length (`OWLINK_ERR_PASSWORD`), its pin (`OWLINK_ERR_BSSID`);
4. `OWLINK_OK`.

The port's own checks (`OWLINK_ERR_UNSUPPORTED`: a pin on a port without `join_bssid`, an open
network on one that can't join it) come at init and the setters. Those check each entry whole,
its port checks included, before the next: so there entry 0's unsupported pin comes before entry
1's bad SSID, which this function reports. **Where:** anywhere: it touches only its arguments.

## Types

### Macros

| Macro | Value | Meaning |
|---|---|---|
| `OWLINK_DEFAULT_POLL_PERIOD_MS` | 50 | `poll_period_ms`'s default, and what `owlink_poll()` returns for a NULL or uninitialised manager |
| `OWLINK_SSID_MAX_LEN` | 32 | the longest SSID, in bytes (IEEE 802.11); a longer one is `OWLINK_ERR_SSID`. The status's SSID fields hold `OWLINK_SSID_MAX_LEN + 1` bytes |
| `OWLINK_PASSWORD_MAX_LEN` | 64 | the longest password, in bytes (a WPA2 key as 64 hex digits); a longer one is `OWLINK_ERR_PASSWORD` |
| `OWLINK_NETWORKS_MAX` | 255 | the most networks a list holds; more, or none, is `OWLINK_ERR_NETWORKS` |
| `OWLINK_HISTORY_MAX` | 65535 | the most entries an [event history](#owlink_set_history) holds; more is `OWLINK_ERR_CONFIG` |
| `OWLINK_INET_PATH_MAX` | 128 | the longest `inet_path`, in bytes; longer is `OWLINK_ERR_CONFIG` |

### `owlink_config_t`

`owlink_config_defaults()` fills it; a NULL configuration in `owlink_init()` gives the same.
`owlink_init()` copies it, and an invalid value is `OWLINK_ERR_CONFIG`.

| Field | Default | Meaning | Valid |
|---|---|---|---|
| `poll_period_ms` | 50 | how often the link is read: `owlink_poll()`'s longest wait | not 0 |
| `start_timeout_ms` | 5000 | the longest time in `STARTING` without the interface up; then `FAILED` with `DRIVER_ERROR` | not 0 |
| `join_timeout_ms` | 20000 | the longest time in `JOINING` without an address; then `FAILED` with `DHCP_TIMEOUT` (associated), a failure this attempt met while the platform retries ([the link reading](ports.md#the-link-reading)), or `JOIN_TIMEOUT` | not 0 |
| `recovery_timeout_ms` | 20000 | the longest time in `RECOVERING` without the link back; then `FAILED` with `RECOVERY_TIMEOUT` | not 0 |
| `backoff_base_ms` | 1000 | the first retry delay | not 0, at most `backoff_max_ms` |
| `backoff_max_ms` | 30000 | the longest retry delay | at least `backoff_base_ms` |
| `jitter_pct` | 50 | each delay is drawn uniformly from the nominal ± this % | at most 100 |
| `restart_after_failures` | 5 | restartable failures before a radio restart | any; 0 = never |
| `leave_timeout_ms` | 300 | the longest a join waits while the port reads `LEAVING` | any; 0 = no wait |
| `select` | `OWLINK_SELECT_ORDER` | how each join chooses its network: list order, or a scan first (`OWLINK_SELECT_STRONGEST`, `OWLINK_SELECT_SEEN`): [Choosing the network](#choosing-the-network) | an `owlink_select_t` |
| `prefer_last` | false | the network that last connected first, while it is untried in the round | any |
| `scan_timeout_ms` | 10000 | the longest time in `SCANNING`, then the join goes ahead in list order; a [roam scan](#roaming)'s longest wait | not 0 with `STRONGEST`, `SEEN` or roaming on |
| `health_period_ms` | 0 | a [health probe](#health-probes) this often in `CONNECTED`; 0 = off | any; not 0 needs a port with a probe (else `OWLINK_ERR_UNSUPPORTED`) |
| `health_timeout_ms` | 5000 | a probe's longest wait | with health on: not 0, below `health_period_ms` |
| `health_failures` | 2 | failed probes in a row before a `NO_TRAFFIC` rejoin | with health on: at least 1 |
| `health_target` | 0.0.0.0 | the address probed (`uint8_t[4]`, `health_target[0]` the first number); 0.0.0.0: the station's gateway | any |
| `scan_bssid` | false | after a `STRONGEST` or `SEEN` scan, join the chosen network's strongest access point by its BSSID and channel ([Pinned access points](#pinned-access-points)) | any; true needs a port with `join_bssid` (else `OWLINK_ERR_UNSUPPORTED`) |
| `cooldown_ms` | 0 | a network's [cooldown](#cooldown) after `cooldown_failures` failed joins in a row; 0 = off | any (MicroPython: at most 2^28 ms) |
| `cooldown_failures` | 3 | failed joins in a row before a cooldown | with cooldowns on: at least 1 |
| `roam_rssi_dbm` | 0 | [roaming](#roaming)'s weak-signal trigger: a roam scan when the RSSI reads below this twice in a row (`int16_t`); 0 = off | 0, or negative; on (or `roam_scan_ms` on) needs a port with the scan and `join_bssid` (else `OWLINK_ERR_UNSUPPORTED`) |
| `roam_check_ms` | 5000 | how often the RSSI is read for it | with `roam_rssi_dbm` on: not 0 (MicroPython: at most 2^28 ms) |
| `roam_scan_ms` | 0 | roaming's periodic trigger: a roam scan this often; 0 = off | any (MicroPython: at most 2^28 ms) |
| `roam_scan_min_ms` | 60000 | the least time between two roam scans, whatever asked for them | any (MicroPython: at most 2^28 ms) |
| `roam_margin_db` | 8 | how much stronger, in dB, a candidate must read than the current access point (`uint8_t`) | any |
| `roam_scope` | `OWLINK_ROAM_SAME_SSID` | where roaming may move (an `owlink_roam_t`): `OWLINK_ROAM_SAME_SSID`, another access point of the network in use; `OWLINK_ROAM_LIST`, also another network of the list | an `owlink_roam_t`, also with roaming off |
| `inet_period_ms` | 0 | an [internet probe](#internet-probe) this often in `CONNECTED`; 0 = off | any (MicroPython: at most 2^28 ms); on needs a port with the kind's functions (else `OWLINK_ERR_UNSUPPORTED`) |
| `inet_kind` | `OWLINK_INET_DNS` | the probe (an `owlink_inet_t`): `OWLINK_INET_DNS`, a DNS query; `OWLINK_INET_HTTP`, an HTTP GET | an `owlink_inet_t`, also with the probe off |
| `inet_host` | NULL | the name to resolve (DNS), or the server (HTTP: a name or a strict dotted IPv4 address); kept as a pointer | with the probe on: a name of 1 to 253 bytes, labels of 1 to 63 letters, digits and `-` (not first or last) joined by `.`, no trailing dot; for HTTP also four decimal parts of 0 to 255 with no leading zero; for DNS never such an address |
| `inet_path` | NULL | HTTP: the path to GET; kept as a pointer | HTTP: from `/`, at most `OWLINK_INET_PATH_MAX` (128) bytes of visible ASCII, no `#` |
| `inet_port` | 80 | HTTP: the server's TCP port (`uint16_t`) | HTTP: not 0 |
| `inet_status` | 204 | HTTP: the status that passes (`uint16_t`) | HTTP: 100 to 599 |
| `inet_dns_server` | 0.0.0.0 | the DNS server asked, for both kinds (`uint8_t[4]`, `[0]` the first number); 0.0.0.0: the station's own, from DHCP | any |
| `inet_timeout_ms` | 5000 | the whole probe's longest wait | with the probe on: not 0, below `inet_period_ms` |
| `inet_failures` | 2 | failed probes in a row before the internet reads down | with the probe on: at least 1 |
| `inet_rejoin` | false | at that limit, a `NO_TRAFFIC` rejoin instead of `INTERNET_DOWN` | any |

- **Backoff:** the delay before the next attempt is drawn from nominal ± `jitter_pct` %, with
  nominal = min(`backoff_max_ms`, `backoff_base_ms` × 2^n) and n the earlier failures since the
  last connection, `stop()` or change of networks: 1, 2, 4, 8, 16, 30, 30 s… by default, each
  ±50 %. A `FAILED` event carries the delay in `retry_ms`.
- **Escalation:** `JOIN_TIMEOUT`, `ASSOC_FAILED`, `DHCP_TIMEOUT`, `RECOVERY_TIMEOUT`,
  `DRIVER_ERROR` and `NO_TRAFFIC` count towards `restart_after_failures`; when the count reaches
  it, the manager calls the port's `radio_restart()` after the backoff (`RADIO_RESTARTED`). The
  count starts over on connecting (after a `NO_TRAFFIC` failure, only once traffic is reported
  OK), after each restart, on `stop()` and on a change of networks. The rest:
  [Transitions](../README.md#transitions).
- **`LEAVING`:** a port reads `OWLINK_LINK_LEAVING` while its `leave()` of an association hasn't
  finished: the driver hasn't yet handled the disassociation, whose late event would end a join
  started now. Where a join is due (`STARTING`, and `BACKOFF` once its delay is over) the manager
  holds the join until the reading changes or `leave_timeout_ms` has passed. The wait is a state
  the manager polls, never a delay. The port's next `join()` ends `LEAVING`; where no join is
  due, `LEAVING` reads as `DOWN`.

Left at 0, the fields added in 0.9.0 (`select` to `health_target`) keep 0.8.0's behaviour: list
order, no scan, no health probes. Those added in 0.10.0 keep 0.9.x's: joins by SSID, no
cooldowns (`cooldown_failures` 0 is valid while `cooldown_ms` is 0). Those added in 0.12.0
(`roam_rssi_dbm` to `roam_scope`) keep 0.11.0's: no roaming (`roam_check_ms` 0 is valid while
`roam_rssi_dbm` is 0). Those added in 0.13.0 (`inet_period_ms` to `inet_rejoin`) keep 0.12.0's:
no internet probe (the host, the path and the rest are checked only with it on).

### Choosing the network

With the default `select`, `OWLINK_SELECT_ORDER`, no `prefer_last` and no cooldowns, the
manager goes through the list in order ([`owlink_init_networks()`](#owlink_init_networks)).
With `OWLINK_SELECT_STRONGEST`, `OWLINK_SELECT_SEEN`, `prefer_last` or `cooldown_ms`, joins go
in rounds: a round tries each network at most once, and each join chooses among the networks
that are **available**, untried in the round and not [cooling](#cooldown):

1. with `prefer_last`, the network that last connected, if it is available (forgotten on a
   change of networks);
2. else by `select`:
   - `OWLINK_SELECT_ORDER`: the next available network in list order, from where list order
     would go next; so `prefer_last` alone keeps list order whenever the last connected isn't
     picked;
   - `OWLINK_SELECT_STRONGEST`: after a scan, the available networks it saw, strongest first,
     then the unseen ones in list order;
   - `OWLINK_SELECT_SEEN`: after a scan, the available networks it saw in list order, then the
     unseen ones in list order;
3. none available, but some untried and cooling: the one whose cooldown ends soonest
   ([Cooldown](#cooldown)).

- **The scan** (the state `SCANNING`, the event `OWLINK_EVENT_SCANNING`) runs at most once per
  round, just before a choice, and only with `STRONGEST` or `SEEN`, a port that can scan
  ([docs/ports.md](ports.md#scanning)), no network picked by `prefer_last`, and at least two
  networks available. With `scan_bssid` neither of the last two applies: one untried network,
  cooling or not, is enough ([Pinned access points](#pinned-access-points)). It ends when the
  port reports it done or failed, or at `scan_timeout_ms`; then the join starts. Only a scan
  that reported done counts. After a scan that failed, timed out or couldn't start, and on a
  port that can't scan, the round goes in list order. A hidden network never shows in a scan:
  it is tried with the unseen ones. A network is seen through its eligible entries only (a
  pin's, for one).
- **A round starts** on `STARTED`, `NETWORK_CHANGED`, `RADIO_RESTARTED` and `INTERFACE_OFF`; when
  no network is available and either some network isn't cooling or every network has been
  tried; and on `CONNECTED`, with the connected network counted as tried.
  So after a connection, a failure other than `NO_TRAFFIC` retries the same network, with no
  choice and no scan, unless its backoff ends in a radio restart or with the interface off,
  which start a new round; if that join fails, the next join chooses among the others. After
  `NO_TRAFFIC` the round never picks the same network again.
- **The interface going off in `SCANNING`** is a failure (`FAILED` with `DRIVER_ERROR`, no
  `leave()`: the interface is off), with the backoff and the escalation; the next choice scans
  again.
- **What the status shows:** outside `JOINING`, `CONNECTED` and `RECOVERING`, the latest network
  tried (the list's first before any join), since the next join chooses; with cooldowns, `ORDER`
  too. `STARTED` and `NETWORK_CHANGED` name the list's first network, though the first join may
  go to another; `JOINING` names the network chosen.
- [`owlink_get_scan_entry()`](#owlink_get_scan_entry) reads the scan's results.

#### Pinned access points

Without a pin the driver picks the access point of the SSID it joins (ESP-IDF's default fast
scan takes the first one it finds, not the strongest). Two settings name one, both through the
port's optional `join_bssid()` ([docs/ports.md](ports.md#bssid-joins)):

- **A pin** ([`owlink_init_networks_bssid()`](#owlink_init_networks_bssid)): the network is
  joined to that access point only, by every join and with every policy, a plain retry
  included. A join that chooses, after a scan of the round that reported done and saw the
  pinned access point, carries its channel as a hint; any other join, channel 0 (unknown).
- **`scan_bssid`** (off by default): after a `STRONGEST` or `SEEN` scan that reported done, an
  unpinned network is joined to the strongest of its access points the scan saw, by BSSID and
  channel; one the scan didn't see is joined by SSID. With `ORDER` it changes nothing. It is off
  by default because a join by BSSID can't fall back to another access point of the SSID.

A network's **eligible entries** decide everything a scan does for it: whether it is seen, its
rank under `STRONGEST` (its strongest eligible entry's RSSI) and the access point it is joined
to.

| Network | Its eligible entries |
|---|---|
| pinned | the pinned BSSID, with the network's SSID or a hidden one ("") |
| unpinned, with `scan_bssid` | its SSID, a BSSID that is neither all zero nor a group address, open or secured as the network is: open for a NULL password, secured for one of at least one character, either for "" |
| unpinned, without `scan_bssid` | its SSID, as in 0.9.0 |

- **One network with `scan_bssid`:** the rule "two networks available" would never scan for a
  single SSID, the case `scan_bssid` is for. With it a round scans whenever a choice has one
  candidate, and a `prefer_last` pick doesn't skip the scan (it takes its access point from
  it). So with one network a scan, about 1 to 3 s, comes before every join that chooses. A
  plain retry after a connection makes no choice and never scans.
- **`scan_bssid` on a port without `join_bssid`** is refused (`OWLINK_ERR_UNSUPPORTED`), also
  where it would change nothing (`ORDER`, or a port that can't scan).
- **The `JOINING` event** names the access point the join targets (`has_bssid`, `bssid`);
  `owlink_get_info()` names the one the station is on, where the port reports it.
- **On cyw43 a pin holds for the join only:** the driver's own rejoins go by SSID and the
  firmware may roam, so on the Pico SDK, arduino-pico and MicroPython rp2 the station can end
  up on another access point of the SSID ([docs/ports.md](ports.md#bssid-joins)).
- **MicroPython:** the board links join a pin, but can't scan, so `scan_bssid` does nothing on
  them.

#### Cooldown

With `cooldown_ms` set (0, the default, turns it off) a network that keeps failing is rested:
after `cooldown_failures` failed joins in a row (3 by default) it **cools** for `cooldown_ms`,
and the choice skips it while another network is available.

```c
owlink_config_t cfg;

(void)owlink_config_defaults(&cfg);
cfg.cooldown_ms = 300000U;              /* a network that failed 3 joins in a row: 5 min off */
result = owlink_init_networks(&wifi, &port, &cfg, networks, 3U);
```

- **What counts:** a failure in `JOINING`, a join that didn't connect (`AUTH_FAILED`,
  `AP_NOT_FOUND`, `ASSOC_FAILED`, `CONNECT_FAILED`, `DHCP_TIMEOUT`, `JOIN_TIMEOUT`, or any other
  reason a port reports there), except `DRIVER_ERROR` (the driver, not the network); and
  `NO_TRAFFIC`. A failure after a connection (`LINK_LOST`, `RECOVERY_TIMEOUT`, a port's reason)
  and the failures of `STARTING` and `SCANNING` don't count.
- **The cooldown** starts when the count reaches `cooldown_failures`; the count then starts
  over, and `counters.cooldowns` counts one. It ends `cooldown_ms` later, on the manager's
  clock.
- **Cleared,** the count and the cooldown: when the network connects, unless a `NO_TRAFFIC`
  was counted for it since its last reset (that waits for traffic proven on it); on proven
  traffic (an OK report or an answered [health probe](#health-probes), applied at the polling
  task's next take of the lock, so a reading can lag one poll); for every network on `stop()`
  and on a change of networks. A radio restart clears the networks whose latest counted
  failure was one a restart answers (`JOIN_TIMEOUT`, `ASSOC_FAILED`, `DHCP_TIMEOUT`,
  `NO_TRAFFIC`): a hung driver's timeouts say little about the networks. One whose latest was
  `AUTH_FAILED`, `AP_NOT_FOUND` or `CONNECT_FAILED` keeps its count and its cooldown.
- **Every network cooling:** the untried one whose cooldown ends soonest goes next (ties: list
  order), its cooldown ignored for that join. So each cooling network is tried once per round,
  soonest first, and the manager never waits longer than its backoff: with one network a
  cooldown changes nothing. A plain retry after a connection ignores cooldowns too.
- **Cooldowns make joins go in rounds,** also with `ORDER`, which keeps list order while nothing
  cools.
- **Eight networks at a time** (`OWLINK_COOLDOWN_SLOTS`): a list of up to eight is tracked
  exactly. With more, a counted failure of a network the manager doesn't track takes a free
  place if there is one; else that of the tracked network not cooling (a cooldown that ended
  included) with the fewest failures or, all eight cooling, of the one whose cooldown ends
  soonest: that network loses its count, or its cooldown.
- **What shows it:** [`owlink_get_network_state()`](#owlink_get_network_state) for one network,
  `owlink_status_t.cooldown_on` and `networks_cooling`, `counters.cooldowns`, and a `Cooldown`
  status line.
- **MicroPython:** `cooldown_ms` is at most 2^28 ms (3.1 days), as the twin's other timers.

### `owlink_status_t`

What [`owlink_get_status()`](#owlink_get_status) copies.

| Field | Meaning |
|---|---|
| `state` | the state ([`owlink_state_t`](#owlink_state_t)) |
| `time_in_state_ms` | the time in that state |
| `has_failure` | a failure has happened since `owlink_init()` |
| `last_reason`, `last_raw` | the latest failure (the latest entry to `BACKOFF`): its reason and the platform's code |
| `failure_age_ms` | the time since the latest failure; 0 without one |
| `next_retry_ms` | in `BACKOFF`, the time to the next attempt (0 once due); else 0 |
| `counters` | [`owlink_counters_t`](#owlink_counters_t) |
| `ssid` | a copy of the network in use or tried next; with a choosing policy or cooldowns, outside `JOINING`, `CONNECTED` and `RECOVERING` the latest tried ([Choosing the network](#choosing-the-network)) |
| `network` | its index in the list, from 0 |
| `network_count` | the networks in the list, 1 or more; 0 when the status wasn't read |
| `failure_ssid` | a copy of the latest failure's network; "" when unknown (after a change of networks) or before any failure |
| `network_change_pending` | a change of networks is recorded and not carried out yet ([storage](#owlink_set_network)) |
| `connection` | in `CONNECTED`, the connection's number, which a traffic report names ([numbering](#owlink_report_no_traffic)); 0 in every other state |
| `health_on` | the [health probes](#health-probes) are on (`health_period_ms` not 0) |
| `cooldown_on` | [cooldowns](#cooldown) are on (`cooldown_ms` not 0) |
| `networks_cooling` | the networks in a cooldown now |
| `history_capacity` | the [event history](#owlink_set_history)'s entries; 0 when it is off |
| `history_count` | the events it keeps now |
| `roam_on` | [roaming](#roaming) is on (`roam_rssi_dbm` or `roam_scan_ms` not 0) |
| `inet_on` | the [internet probe](#internet-probe) is on (`inet_period_ms` not 0) |
| `inet_state` | what it says in this connection (an `owlink_internet_t`): `OWLINK_INTERNET_UNKNOWN` (not `CONNECTED`, or in this connection no pass and fewer than `inet_failures` failures in a row yet), `OWLINK_INTERNET_OK` (a probe passed, and fewer than `inet_failures` have failed in a row since), `OWLINK_INTERNET_DOWN` (`inet_failures` failed in a row, no pass since) |
| `inet_code` | the latest result's [code](#internet-probe), kept across connections; 0 before any. Stored at the polling task's next successful take of the lock |

The durations are 64-bit, on the manager's clock: milliseconds since `owlink_init()`, made by
adding up the differences between `now_ms()` readings, so it runs on past `now_ms()`'s 2^32 wrap
(49.7 days) and a state can last any time. The timers use the same clock. Between polls,
`owlink_get_status()` adds the time since the poll's latest successful take of the lock, which
stores the clock up to a `now_ms()` reading made just before it: so that time must stay under
49.7 days.

### `owlink_counters_t`

Counts since `owlink_init()`; `stop()` and changes of networks keep them.

| Field | Counts |
|---|---|
| `join_attempts` | join attempts started (`JOINING` events) |
| `join_successes` | `JOINING` that ended in `CONNECTED` |
| `failures` | entries to `BACKOFF` (`FAILED` events) |
| `disconnects` | exits from `CONNECTED` |
| `radio_restarts` | radio restarts: code in another task that must react to one watches this |
| `lock_failures` | the polling task's lock takes and gives that failed (the hook returned false), early calls of `owlink_poll()` included; stored at its next successful take, so a reading can lag |
| `failures_by_reason` | failures by reason, indexed by `owlink_reason_t` (`OWLINK_REASON_COUNT` entries) |
| `has_connected` | it has connected since `owlink_init()` |
| `last_connect_ms` | the manager's clock at the latest entry to `CONNECTED` |
| `probes` | [health probes](#health-probes) sent, abandoned ones included; stored at the polling task's next successful take, as the next two |
| `probe_failures` | health probes that failed or timed out |
| `probes_skipped` | health probes the port couldn't send (no gateway, no buffer) |
| `cooldowns` | [cooldowns](#cooldown) started |
| `events` | events raised: the latest event's number, wrapping at 2^32 ([numbers](#owlink_set_history)) |
| `roams` | [roams](#roaming) started (moves to a stronger access point) |
| `roam_scans` | roam scans started; stored at the polling task's next successful take, as `probes` |
| `inet_probes` | [internet probes](#internet-probe) started; stored at the polling task's next successful take, as `probes` and the next two |
| `inet_failures` | internet probes that failed or timed out |
| `inet_skipped` | internet probes the port couldn't start (no DNS server, no socket or PCB) |

### `owlink_info_t`

What [`owlink_get_info()`](#owlink_get_info) reads from the port. It zeroes the structure first:
a flag left false means the port doesn't report that detail, or has none now.

| Field | Meaning |
|---|---|
| `has_ip`, `ip[4]` | the address, in network order: `ip[0]` is the first number |
| `has_rssi`, `rssi_dbm` | the signal, in dBm |
| `has_channel`, `channel` | the channel |
| `has_bssid`, `bssid[6]` | the access point the station is on: its MAC address, `bssid[0]` first |

### `owlink_scan_entry_t`

One scan result, from [`owlink_get_scan_entry()`](#owlink_get_scan_entry).

| Field | Meaning |
|---|---|
| `ssid` | the network's name, terminated (`OWLINK_SSID_MAX_LEN + 1` bytes); "" for a hidden network |
| `bssid[6]` | the access point's MAC address |
| `rssi_dbm` | the signal, in dBm |
| `channel` | the channel |
| `open` | no password needed |

### `owlink_network_t`

One network: `ssid`, and `password` (NULL for an open network), as `owlink_init()` takes them.
The strings are kept as pointers, so they must stay as they are while the manager uses them
([`owlink_init_networks()`](#owlink_init_networks), [`owlink_set_network()`](#owlink_set_network)).

### `owlink_bssid_t`

```c
typedef struct { uint8_t addr[6]; } owlink_bssid_t;
```

An access point's MAC address, `addr[0]` first, pinning a network to it
([`owlink_init_networks_bssid()`](#owlink_init_networks_bssid)); all zero: no pin, any access
point. A group address (`addr[0] & 1`) is refused with `OWLINK_ERR_BSSID`.

### `owlink_network_state_t`

What [`owlink_get_network_state()`](#owlink_get_network_state) copies.

| Field | Meaning |
|---|---|
| `failures` | failed joins in a row that count ([Cooldown](#cooldown)), since the network's latest reset or the start of its latest cooldown |
| `cooling` | the network is in a cooldown now |
| `cooldown_left_ms` | the time left in the cooldown; 0 when not cooling |

### `owlink_state_t`

| State | Meaning |
|---|---|
| `OWLINK_STATE_IDLE` | not started |
| `OWLINK_STATE_STARTING` | waiting for the interface to come up (at start, and after a radio restart) |
| `OWLINK_STATE_JOINING` | association, authentication and DHCP |
| `OWLINK_STATE_CONNECTED` | joined with an address |
| `OWLINK_STATE_RECOVERING` | the link was interrupted; the driver rejoins or renews the address by itself |
| `OWLINK_STATE_BACKOFF` | waiting before the next attempt |
| `OWLINK_STATE_SCANNING` | a scan before choosing the network to join ([Choosing the network](#choosing-the-network)) |

`OWLINK_STATE_COUNT` is the number of states. The transitions:
[Transitions](../README.md#transitions).

### `owlink_reason_t`

Why the manager left a state, kept apart from the state itself, with the platform's raw code
beside it.

| Reason | When | Counts towards a restart | Hint |
|---|---|---|---|
| `OWLINK_REASON_NONE` | no failure | | |
| `OWLINK_REASON_AUTH_FAILED` | a wrong password, or a weak signal | no | yes |
| `OWLINK_REASON_AP_NOT_FOUND` | no access point with the SSID | no | yes |
| `OWLINK_REASON_ASSOC_FAILED` | the access point refused the association | yes | no |
| `OWLINK_REASON_CONNECT_FAILED` | a join failure the platform can't classify (also a failure without a usable reason, or a link reported lost, before the join finished) | no | yes |
| `OWLINK_REASON_DHCP_TIMEOUT` | associated, but no address within `join_timeout_ms` | yes | no |
| `OWLINK_REASON_JOIN_TIMEOUT` | no association within `join_timeout_ms` | yes | yes |
| `OWLINK_REASON_LINK_LOST` | an established link dropped (the link reads `DOWN`, or a failure without a usable reason); also `LINK_INTERRUPTED`'s reason when the driver rejoins | no | no |
| `OWLINK_REASON_IP_LOST` | the address went while the link stayed: `LINK_INTERRUPTED`'s reason, DHCP renews | no | no |
| `OWLINK_REASON_RECOVERY_TIMEOUT` | the driver's own recovery didn't finish within `recovery_timeout_ms` | yes | no |
| `OWLINK_REASON_DRIVER_ERROR` | the driver refused a call (`join()` couldn't start), or the interface didn't come up within `start_timeout_ms` or went off | yes | no |
| `OWLINK_REASON_NO_TRAFFIC` | the application saw no traffic on the connection ([`owlink_report_no_traffic()`](#owlink_report_no_traffic)), or `health_failures` [health probes](#health-probes) failed in a row | yes | yes |
| `OWLINK_REASON_ROAMING` | a move to a stronger access point ([Roaming](#roaming)): the reason of its `DISCONNECTED` and `JOINING`, never a failure. A port's reading with it is taken as one without a reason | no | no |

`AUTH_FAILED`, `AP_NOT_FOUND` and `CONNECT_FAILED` never restart anything and leave the count as
it is. `OWLINK_REASON_COUNT` is the number of reasons (13). A new reason is added at the end.

### `owlink_event_t`

An event, passed to the [callback](#owlink_event_cb_t): one per transition, each implying the state
it enters, except the [internet probe](#internet-probe)'s notices `INTERNET_UP` and `INTERNET_DOWN`,
which enter none; leaving `CONNECTED` also raises `DISCONNECTED` first. `CONNECTED` is the only
event that means connected. The fields that don't apply to an event are `NONE` / 0.

| Field | With | Else |
|---|---|---|
| `id` | the event (`owlink_event_id_t`, below) | |
| `reason` | `FAILED`: the failure. `LINK_INTERRUPTED`: `LINK_LOST` (the driver rejoins) or `IP_LOST` (DHCP renews). `JOINING`: `ROAMING` for a [roam](#roaming)'s. `DISCONNECTED`: the reason of the event that follows (`NONE` before `STOPPED` and `NETWORK_CHANGED`, `ROAMING` before a roam's `JOINING`) | `NONE` |
| `raw` | `FAILED`, and the `DISCONNECTED` before it: the platform's code. `INTERNET_UP` and `INTERNET_DOWN`: the probe's [code](#internet-probe) | 0 |
| `retry_ms` | `FAILED`: the time until the next attempt | 0 |
| `connection` | `CONNECTED`: the connection's number for the traffic reports, a new one on every entry. `INTERNET_UP` and `INTERNET_DOWN`: the current connection's | 0 |
| `has_bssid`, `bssid[6]` | `JOINING`, when the join targets an access point: a pin, with `scan_bssid` the scan's ([Pinned access points](#pinned-access-points)), or a roam's target | false, all zero |
| `number` | every event: its running number, from 1, as the [history](#owlink_set_history) keeps it (`counters.events` is the latest) | |
| `ssid` | every event, never NULL: `STARTED` and `NETWORK_CHANGED` the list's first network (with a choosing policy the first join may go to another); `JOINING` the network the join started on; every other event the network the manager was on when the transition began (`FAILED` the one that failed, `STOPPED` and a `DISCONNECTED` the one it left); a notice the network in use. A copy, valid only during the callback | |

The events (`owlink_event_id_t`; `OWLINK_EVENT_COUNT` is their number):

| Event | When | Enters |
|---|---|---|
| `OWLINK_EVENT_STARTED` | `start()` carried out, from `IDLE` | `STARTING` (the interface wait) |
| `OWLINK_EVENT_JOINING` | a join attempt started (`join()` or `join_bssid()` called; when it couldn't start, a `FAILED` with `DRIVER_ERROR` follows at once); a [roam](#roaming)'s, from `CONNECTED` after its `DISCONNECTED`, makes its `join_bssid()` call once the old association has gone | `JOINING` |
| `OWLINK_EVENT_CONNECTED` | joined with an address, from `JOINING` or `RECOVERING` | `CONNECTED` |
| `OWLINK_EVENT_LINK_INTERRUPTED` | in `CONNECTED` the link or the address went, and the driver recovers by itself: a disconnect, not a failure | `RECOVERING` |
| `OWLINK_EVENT_FAILED` | a failure | `BACKOFF`, until `retry_ms` has passed |
| `OWLINK_EVENT_RADIO_RESTARTED` | repeated failures restarted the radio, after the backoff (already done when the event comes) | `STARTING` |
| `OWLINK_EVENT_INTERFACE_OFF` | the backoff ended with the interface off | `STARTING` |
| `OWLINK_EVENT_STOPPED` | `stop()` carried out | `IDLE` |
| `OWLINK_EVENT_DISCONNECTED` | left `CONNECTED`, the "went offline" edge: raised just before the event of the transition that left it (`LINK_INTERRUPTED`, `FAILED`, `STOPPED`, `NETWORK_CHANGED` or a roam's `JOINING`), with its reason and raw. A `RECOVERING` that then fails raises none: the link was already down | (none of its own) |
| `OWLINK_EVENT_NETWORK_CHANGED` | a change of networks carried out while running | `STARTING`, on the new list |
| `OWLINK_EVENT_SCANNING` | a scan started before choosing the network ([Choosing the network](#choosing-the-network)) | `SCANNING`, until the scan ends; then `JOINING` |
| `OWLINK_EVENT_INTERNET_UP` | the [internet probe](#internet-probe) passed while the internet didn't read OK: the first pass of a connection, or the first after `INTERNET_DOWN` | none: the manager stays `CONNECTED` |
| `OWLINK_EVENT_INTERNET_DOWN` | `inet_failures` internet probes failed in a row (without `inet_rejoin`) | none: the manager stays `CONNECTED` |

### `owlink_event_cb_t`

```c
typedef void (*owlink_event_cb_t)(void *user, const owlink_event_t *event);
```

The event callback, set with [`owlink_set_event_cb()`](#owlink_set_event_cb). It is called once
per event, from inside `owlink_poll()`, in the task that calls `owlink_poll()`, with the lock
released and after the port call the transition makes (so on `RADIO_RESTARTED` the radio has
already been restarted). `event`, and the string its `ssid` points to, are valid only during the
call: copy what you keep. `user` is the one given to `owlink_set_event_cb()`.

It runs in the polling task, so it only logs, sets state or calls the manager's thread-safe
functions (the requests, the traffic reports, `owlink_get_status()`); it never drives something
another task owns (a CLI session, a socket), and it never calls `owlink_poll()`. A request it
makes waits for the next due poll.

```c
static void on_wifi_event(void *user, const owlink_event_t *ev)
{
  (void)user;
  switch (ev->id)
  {
  case OWLINK_EVENT_CONNECTED:              /* online: ev->connection for the traffic reports */
    break;
  case OWLINK_EVENT_DISCONNECTED:           /* offline: ev->reason says why */
    break;
  case OWLINK_EVENT_FAILED:
    printf("WIFI FAILED reason=%s code=%ld retry_ms=%lu ssid=%s\n",
           owlink_reason_name(ev->reason), (long)ev->raw, (unsigned long)ev->retry_ms, ev->ssid);
    break;
  default:                                  /* log only */
    break;
  }
}
```

### `owlink_history_entry_t`

One event as the [history](#owlink_set_history) keeps it, copied by
[`owlink_get_history()`](#owlink_get_history): 80 bytes on a Cortex-M0+, 88 on x86-64.

| Field | Meaning |
|---|---|
| `number` | the event's running number (`owlink_event_t.number`) |
| `at_ms` | the manager's clock when it happened: ms since `owlink_init()` |
| `age_ms` | the time since, worked out by `owlink_get_history()` |
| `id`, `reason`, `raw`, `retry_ms`, `connection` | the event's ([`owlink_event_t`](#owlink_event_t)) |
| `ssid` | a copy of the event's SSID, terminated; never empty |
| `has_bssid`, `bssid[6]` | `JOINING` to an access point: that access point; else false, all zero |

### `owlink_line_fn`

```c
typedef void (*owlink_line_fn)(void *ctx, const char *line);
```

Receives one status line from [`owlink_status_lines()`](#owlink_status_lines), with the `ctx`
given there: no line ending, valid only during the call.

### `owlink_t`

The manager. Caller-owned, so it can be static; its fields are private (read them with
`owlink_get_status()`). A running manager must not be copied.

### Port-facing types

`owlink_port_t`, the link reading (`owlink_link_t`, `owlink_link_status_t`) and the hook types
(`owlink_lock_fn_t`, `owlink_wake_fn_t`) are for port writers:
[docs/ports.md](ports.md#writing-a-port), and the README's
[Port contract](../README.md#port-contract-owlink_port_t). In short:

- A port fills `owlink_port_t`: seven required functions (`join`, `leave`, `link_status`,
  `radio_restart`, `now_ms`, `rand32`, `info`), `no_open_networks`, the optional scan functions
  (`scan_start`, `scan_poll`, `scan_entry`: all three or none) and probe functions
  (`probe_start`, `probe_read`: both or none), the internet probe's pairs (`dns_start` and
  `dns_read`, `http_start` and `http_read`: each both or none; the starts take an
  `owlink_inet_probe_t`: [docs/ports.md](ports.md#internet-probes)), the optional `join_bssid`
  ([docs/ports.md](ports.md#bssid-joins)), and a `ctx` passed back to each as its first
  argument. `owlink_init()` copies it. The manager calls them from `owlink_poll()`, except
  `now_ms()` (also from `owlink_init()`, `owlink_get_status()`, `owlink_get_network_state()` and
  `owlink_get_history()`), `info()` (from `owlink_get_info()`, and from `owlink_poll()` with
  roaming on) and `scan_entry()` (also from `owlink_get_scan_entry()`), and never with
  its lock held. A port knows no RTOS and takes no lock for the manager. The scan and probe
  contracts: [docs/ports.md](ports.md#scanning), [docs/ports.md](ports.md#probes),
  [docs/ports.md](ports.md#internet-probes).
- `link_status()` fills an `owlink_link_status_t`: the link (`OWLINK_LINK_OFF`, `DOWN`,
  `JOINING`, `NO_IP`, `UP`, `FAILED`, `LEAVING`), a `reason` with `FAILED` (with `JOINING`, a
  failure this attempt already met while the platform retries by itself, taken as the attempt's
  result if the join times out: [the link reading](ports.md#the-link-reading)), and `raw`, the
  platform's own code, which the status lines show.
  `LEAVING`: under [`owlink_config_t`](#owlink_config_t).
- The lock hook: [`owlink_set_lock()`](#owlink_set_lock). The wake hook:
  [`owlink_wake()`](#owlink_wake).
