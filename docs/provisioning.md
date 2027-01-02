# OpenWiFiLink provisioning

Provisioning lets a person give the device a network without rebuilding the firmware:

- **From a phone:** the device starts an access point of its own (`OpenWiFiLink-XXXX`), the
  phone joins it, and a setup page pops up (a captive portal): the person picks the network
  from a list, types its password, and taps **Connect**.
- **From a computer:** through [Improv Wi-Fi](https://www.improv-wifi.com/) on a serial port,
  from a browser page that speaks Improv or from `tools/owlink_improv.py`.

The device **tries** the network first, and saves it through the [store](storage.md) only when
it joins; a network that doesn't join is never saved, and the device keeps what it had.

The page can also carry the application's own settings ([fields](#fields): an MQTT server, a
device name), saved in the same record as the networks; list the
[saved networks](#the-saved-networks) with **Up**, **Down**, **Forget** and **Forget all**; and
take the application's [title, colours, logo and texts](#customisation).

The handler is an extension of its own (`src/extensions/provisioning/`): its own object, its own
poll and its own events. It drives the manager only through the manager's public functions, so
the manager doesn't change and doesn't know it exists. It runs on every port (the Pico SDK,
ESP-IDF, the Arduino ESP32 core, arduino-pico, the UNO R4 WiFi) and in the MicroPython twin.
Back to the [README](../README.md).

- [Using it](#using-it)
- [The setup](#the-setup), [`owlink_prov_init()`](#owlink_prov_init),
  [the functions](#the-functions), [configuration](#configuration)
- [Sessions and tries](#sessions-and-tries), [events](#events), [status](#status),
  [results](#results)
- [Fields](#fields), [the saved networks](#the-saved-networks),
  [customisation](#customisation) and [texts](#texts)
- [The web server, DNS and DHCP](#the-web-server-dns-and-dhcp), [Improv](#improv),
  [the Improv serial port](#the-improv-serial-port)
- [The provisioning port](#the-provisioning-port) and the platforms:
  [Pico SDK](#pico-sdk), [ESP-IDF](#esp-idf), [Arduino](#arduino)
- The network interfaces ([lwIP](#lwip), [sockets](#sockets)), [the ring](#the-ring),
  [the RP2040 and RP2350 UART driver](#the-rp2040-and-rp2350-uart-driver)
- [Tracing](#tracing), [the switches](#the-switches),
  [memory and code size](#memory-and-code-size), [security](#security),
  [field notes](#field-notes), [MicroPython](#micropython), [building it in](#building-it-in)

## Using it

The Pico SDK example ([examples/pico/provisioning](../examples/pico/provisioning)), cut to the
provisioning parts. The store gives the networks saved earlier, if any; with nothing saved the
manager isn't initialised yet, and the handler initialises it with the first network it tries
(then calls the `ready` hook), and the application starts a session itself.

```c
#include "owlink.h"
#include "owlink_pico_w.h"
#include "extensions/storage/owlink_store.h"
#include "extensions/storage/pico_sdk/owlink_store_pico_flash.h"
#include "extensions/provisioning/owlink_prov.h"
#include "extensions/provisioning/pico_sdk/owlink_prov_pico.h"

static owlink_t s_wifi;
static owlink_config_t s_app_config; /* the firmware's configuration */
static owlink_store_t s_store;
static owlink_store_data_t s_data;
static owlink_store_pico_flash_t s_flash;
static owlink_prov_t s_prov;
static owlink_prov_pico_t s_pico;

static void on_ready(owlink_t *m, void *user) /* the handler initialised the manager */
{
  (void)user;
  (void)owlink_set_event_cb(m, wifi_event, NULL);
}

int main(void)
{
  owlink_store_backend_t backend;
  owlink_port_t port;
  owlink_prov_port_t pport;
  owlink_prov_serial_t serial;
  owlink_prov_config_t pcfg;
  owlink_prov_setup_t setup = {0};
  owlink_result_t stored;
  bool saved;

  stdio_init_all();
  (void)owlink_config_defaults(&s_app_config);
  (void)owlink_store_pico_flash(&backend, &s_flash, OWLINK_STORE_PICO_FLASH_OFFSET);
  stored = owlink_store_open(&s_store, &backend, NULL, NULL, &s_data);
  saved = (stored == OWLINK_OK);
  (void)cyw43_arch_init();
  (void)owlink_pico_w_port(&port);
  if (saved)
  {
    (void)owlink_init_networks_bssid(&s_wifi, &port,
                                     s_data.has_config ? &s_data.config : &s_app_config,
                                     s_data.networks, s_data.bssids, s_data.count);
  }
  cyw43_arch_enable_sta_mode();
  if (saved)
  {
    (void)owlink_start(&s_wifi);
  }

  (void)owlink_prov_pico_port(&s_pico, &pport);
  (void)owlink_prov_config_defaults(&pcfg);
  pcfg.ap_password = "owlink-setup";
  pcfg.cant_connect_ms = 60000U; /* a session after a minute without a connection */
  pcfg.timeout_ms = 600000U;     /* 10 minutes, when there's a list to go back to */
  setup.m = &s_wifi;
  setup.port = &port;
  setup.config = s_data.has_config ? &s_data.config : &s_app_config;
  setup.networks = saved ? s_data.networks : NULL;
  setup.bssids = saved ? s_data.bssids : NULL;
  setup.count = saved ? s_data.count : 0U;
  setup.store = ((stored == OWLINK_OK) || (stored == OWLINK_ERR_NO_ENTRY)) ? &s_store : NULL;
  setup.prov_port = &pport;
  setup.serial = (owlink_prov_serial_pico_usb(&serial) == OWLINK_OK) ? &serial : NULL;
  setup.cfg = &pcfg;
  setup.ready = on_ready;
  if (owlink_prov_init(&s_prov, &setup) == OWLINK_OK)
  {
    (void)owlink_prov_set_event_cb(&s_prov, prov_event, NULL);
    if (!saved)
    {
      (void)owlink_prov_start(&s_prov); /* nothing saved: a session at once */
    }
    for (;;) /* nothing blocks: the handler right after the manager, on every pass */
    {
      (void)owlink_poll(&s_wifi);
      (void)owlink_prov_poll(&s_prov);
    }
  }
  return 0;
}
```

**The calling rule:** call `owlink_prov_poll()` right after every `owlink_poll()`, in the same
task and the same loop, whatever either returned. Every handler function is called from that
task (the handler has no lock), never from an interrupt. A loop that sleeps sleeps the smaller
of the two returned waits. So the handler sees a join's failure in the same pass as the manager
recorded it, and its requests to the manager are carried out at the manager's very next poll.

**The configuration at the next boot:** a provisioning save stores a configuration only when
one was stored already, so a board provisioned from nothing loads `has_config` false and the
library's defaults in `data.config`. Initialise the manager, and the setup's `config`, with
`data.has_config ? &data.config : &app_config` (the firmware's own configuration), never
`&data.config` alone. [docs/storage.md](storage.md#applying-a-save) says the same.

## The setup

`owlink_prov_setup_t` names what the handler works with. It is read by `owlink_prov_init()` and
not kept (the structures it points to are, as below).

| Field | What |
|---|---|
| `m` | the manager: initialised, or not yet when nothing is saved |
| `port`, `config` | the manager's port (copied: its init, its scan, its clock) and configuration (kept; NULL: the defaults). The handler uses `config` to initialise the manager itself, and reads its `restart_after_failures` |
| `networks`, `bssids`, `count` | the list the manager was initialised with; `count` 0 exactly when it isn't initialised. Read, never written; kept for giving back, so keep it unchanged |
| `store` | the store, opened by the application, with a record or with nothing stored (NULL, or an open that failed: no saving, no [fields](#fields), no [saved networks](#the-saved-networks) on the page). Every save is an [edit](storage.md#edit) of the current record, so the handler needs nothing of what the open loaded |
| `prov_port` | the platform's [provisioning port](#the-provisioning-port) (copied) |
| `serial` | Improv's [serial port](#the-improv-serial-port) (copied; NULL: no Improv) |
| `cfg` | the [configuration](#configuration) (copied; NULL: `owlink_prov_config_defaults()`'s) |
| `ready`, `ready_user` | called once, right after the handler initialised the manager itself, where the application sets the manager's event callback, lock and history |

- **One owner for the networks:** while the handler is initialised it is the only one that
  changes the manager's networks. The manager has no getter for its list, so the handler keeps
  track: the setup's list, then every list it gives.
- **The list at init:** with a store that opened, the handler reads the stored values (for the
  [fields](#fields)) and, when the manager is initialised, the stored list: that list is then the
  page's, with its buttons. Otherwise the setup's list is shown, without buttons, until the
  first save.
- **One task for the store:** a store serves one task (its open, reload, save and edit share one
  record buffer), so while the handler is initialised the application's own store calls (a save,
  an erase) are made from the polling task, between polls. Every handler save edits the current
  record, so a try that joins keeps what the application saved; the page shows such a save at the
  next network action ("the list changed") or the next boot.

## `owlink_prov_init()`

```c
owlink_result_t owlink_prov_init(owlink_prov_t *p, const owlink_prov_setup_t *setup);
```

Checks `setup` and sets `p` up in `OFF`. `p` is cleared first, so on a refusal it is left
uninitialised (calling it again on a running handler with a bad setup stops that handler). The
checks, in order:

1. `OWLINK_ERR_NULL`: `p`, `setup`, `m`, `port` or `prov_port` is NULL, or `networks` is NULL
   with `count` above 0.
2. `OWLINK_ERR_PORT`: a function the enabled ways in need is missing. With `web` on:
   `ap_start`, `ap_stop`, `ap_address`, `net` and its eight required functions (`ended` may be
   NULL), and `mac` when `ap_ssid` is NULL. With `improv` on: `chip`.
3. The manager's state, read with `owlink_get_status()`: `OWLINK_ERR_LOCK` is returned as is
   (nothing set up: call again). `count` must be 0 exactly when the manager isn't initialised,
   else `OWLINK_ERR_CONFIG` (an initialised manager given back an empty list would stop, and an
   uninitialised one can't be given a list). A list passes
   [`owlink_networks_check()`](api.md#owlink_networks_check) (its codes).
4. `OWLINK_ERR_CONFIG`: a value out of its [range](#configuration), or no way in (`web` off and
   no `serial` with a `write`), or a `serial` whose `write` is NULL.
5. `OWLINK_ERR_CONFIG`: a [field](#fields), the title, a colour, the logo or a
   [text](#texts) that breaks its rule.

## The functions

| Function | What |
|---|---|
| `owlink_prov_config_defaults(cfg)` | both ways in, no can't-connect session, no session timeout ([defaults](#configuration)) |
| `owlink_prov_start(p)` | asks for a session: nothing saved, or the application asks (a button held at boot, a menu) |
| `owlink_prov_stop(p)` | asks for the session's end |
| `owlink_prov_poll(p)` | carries out what is due; returns the ms until it needs to run again |
| `owlink_prov_improv_input(p, data, len)` | Improv's bytes, when the serial port has no `read()`: copied into a 300-byte buffer (bytes past it dropped; the parser resynchronises) |
| `owlink_prov_set_event_cb(p, cb, user)` | the [event](#events) hook (NULL: none) |
| `owlink_prov_get_status(p, out)` | a copy of the [status](#status) |
| `owlink_prov_value(p, key)` | a [field](#fields)'s value as stored: NULL when absent or not known, "" when empty |

Start, stop and `improv_input` only record a request or copy bytes; the poll carries them out,
and events are raised only from the poll. So all three may be called from the handler's own
event callback.

**What the poll returns:** 0 only when the next poll acts at once (a queued Improv packet that
can be written, or a start or stop to carry out). Otherwise `poll_period_ms` while there is work
(a session, a try, a refused packet waiting, requests still owed to the manager), and in `OFF`
the time until the can't-connect count could be reached, at most 1000 ms. Whenever Improv is on
with a serial port, in every state, it returns at most 250 ms: Improv clients give up on a device
whose state packet doesn't come within 1 s of their request, and the reply takes the poll that
reads the command and the next one. An application that feeds `owlink_prov_improv_input()`
itself reads its port on every pass of the loop.

## Configuration

`owlink_prov_config_t`, from `owlink_prov_config_defaults()`:

| Field | Default | Range | What |
|---|---|---|---|
| `ap_ssid` | NULL | 1 to 32 bytes | the access point's name; NULL: `OpenWiFiLink-XXXX`, the last two bytes of the station's MAC in hex |
| `ap_password` | NULL | 8 to 63 bytes | WPA2; NULL: an open access point |
| `ap_channel` | 0 | 0 to 13 | 0: chosen by the handler ([below](#sessions-and-tries)), else the platform's default |
| `web` | true | | the access point and the setup page |
| `improv` | true | | Improv on the serial port |
| `cant_connect_ms` | 0 | 0, or 10 000 to 86 400 000 | a session after this long without a connection while the manager runs; 0: off. Needs `timeout_ms`, and with `web` on `ap_password`, else anyone who jams the router could open a session and give the board their own network |
| `timeout_ms` | 0 | 0, or 30 000 to 86 400 000 | a session that receives no working network ends after this long, when there is a list to give back; 0: never |
| `try_timeout_ms` | 30000 | 5000 to 300 000 | a try's limit; a try Improv started is cut to 28 s, inside the browser client's 30 s wait |
| `ap_linger_ms` | 15000 | 0 to 60 000 | after a try joins, the access point stays this long, so the page shows the result; at least 30 s when it had to change channel |
| `poll_period_ms` | 50 | 10 to 1000 | the poll's wait while there is work (it also paces the setup page's reads) |
| `start_on_give_back` | true | | a give-back also starts the manager; false: the application starts it |
| `device_name`, `firmware_name` | NULL | at most 48 bytes | Improv's device info; NULL: "OpenWiFiLink" |
| `firmware_version` | NULL | at most 48 bytes | NULL: the library's version (`OWLINK_PROV_VERSION`) |
| `url` | NULL | at most 128 bytes, never exactly 7 | sent by Improv when a try joins; NULL: none |
| `fields`, `field_count` | NULL, 0 | 0 to `OWLINK_PROV_FIELDS_MAX` | the page's [fields](#fields) |
| `check`, `check_user` | NULL | | the application's check of the fields' values |
| `page_title` | NULL | at most 48 bytes of UTF-8 | NULL: "Wi-Fi setup" ([customisation](#customisation)) |
| `accent`, `accent_dark` | NULL | a CSS colour, 1 to 24 bytes | NULL: the built-in blues; `accent_dark` NULL: `accent` |
| `logo_svg` | NULL | 10 to 2048 bytes, `<svg` to `</svg>` | NULL: none |
| `text`, `text_count` | NULL, 0 | 0 to `OWLINK_PROV_TEXT_COUNT` | the page's [texts](#texts); NULL: English |

The port's `chip` is also at most 48 bytes, and the device info's four strings together never
make exactly 4 bytes (see [No length byte of 10](#improv)).

## Sessions and tries

**States** (`owlink_prov_state_t`):

| State | What |
|---|---|
| `OFF` | no session; Improv still listens (a network it sends is tried without an access point) |
| `STOPPING` | a session asked for: waiting until the manager reads `IDLE` |
| `ACTIVE` | a session: the access point and the page up (with `web` on), waiting for a network |
| `TRYING` | a network received, the manager joining it |
| `LINGER` | it joined: the access point stays `ap_linger_ms` for the page, then goes |

**A session** starts on `owlink_prov_start()` (reason `APP`) or after `cant_connect_ms` without a
connection while the manager runs (reason `CANT_CONNECT`); the handler never starts one by
itself, so with nothing saved the application calls `owlink_prov_start()`, as the examples do.
`STARTED` is raised at once, the handler stops the manager
and waits in `STOPPING` until it reads `IDLE`, so the handler is the radio's only user. Then
`ACTIVE`: the access point starts, the setup page opens on its address, and a scan fills the
page's list (where the port can scan).

**The access point's channel:** a board has one radio, so where the access point stays up while
the station joins (the Pico SDK, ESP-IDF, Arduino ESP32, MicroPython on a Pico W), it moves to
the station's channel when the station joins a network on another one, and a phone may not
follow it there: the page then loses the board. So with `ap_channel` 0:

1. **The channel of the board's last connection** this boot, when there is one: the handler
   reads the station's channel from the manager's [`owlink_get_info()`](api.md#owlink_get_info)
   when a connection begins, and again when a session begins while connected (a roam may have
   moved it). The access point starts at once on it, and the session's scan runs with it up. The
   board usually joins that network again, so nothing moves.
2. **Else the scan's channel:** the session scans first and starts the access point on the
   channel of the strongest network found, or of the strongest network the board already knows
   (the setup's or saved list) when one is in range: usually the network the person picks. A
   network Improv sends meanwhile is tried at once, without the access point.

In the C, a page fetched before the session's scan ends (with the first rule) shows no list
until it does: the person reloads it, or taps **Scan again**. When the station still joins on
another channel (or the access point's channel isn't known), the access point lingers at least
30 s after the join instead of `ap_linger_ms`, so the phone has time to find it again; a setup
network that didn't move lingers `ap_linger_ms`.

**A session ends** on `owlink_prov_stop()`, on `timeout_ms`, when `LINGER` is over, when a try
joins while no access point runs, or when the access point or the page doesn't start within 5 s
(at the session's start, or restarting after a failed try); `STOPPED` is always its last event.
While there is nothing to give back (nothing saved and no network joined yet, or the saved
networks all forgotten), `timeout_ms` doesn't end it, so a board with no network stays
reachable; `owlink_prov_stop()` still does.
`owlink_prov_start()` during `LINGER` ends that session and begins a new one. A session that ends
without a network that joined gives the previous list back.

**A network received** (the page's form or Improv's command 0x01) is checked as a save checks it
(an SSID of 1 to 32 bytes, a password of 0 to 64, empty meaning open, no NUL byte); a bad one is
refused (the page says why; Improv's error 0x01). An open network on a port that can't join one
(`no_open_networks`: arduino-pico) is refused too (Improv's error 0x03). One received in
`STOPPING`, during a try, in `LINGER`, while the manager still has a change of networks to carry
out, while a request to it is owed (its lock refused it), or before a reading has confirmed
that the manager holds the last list the handler gave it, is refused as busy (Improv's error
0xFF; the page says "busy: a network is being tried" for the first four, "busy, try again" for
the last two). From the page, the [fields](#fields) are then checked. A good one starts the try
at once: `TRYING` and the `TRYING` event.

- Where the access point can't run beside the station (`ap_with_sta` false: arduino-pico, the
  UNO R4, MicroPython on an ESP32), a try from the page first sends a final page ("joining; this
  setup network goes away now; if it comes back, the network didn't work"), waits until the
  phone has it, then stops the access point; an Improv try stops it at once.
- The manager joins the candidate alone: initialised with it if it wasn't (then the `ready`
  hook), else given it and started.

**Retries:** a failure that passes (`ASSOC_FAILED`, `CONNECT_FAILED`, `DHCP_TIMEOUT`, `LINK_LOST`,
`DRIVER_ERROR`) is left to the manager, which joins again after its own backoff (about 1, 2, then
4 s with the default configuration's jitter). The handler ends the try after 4 joins, or at the
failure that reaches `restart_after_failures` (each failure counted), before the manager's
backoff ends in a radio restart, which would take the access point down: with
`restart_after_failures` 1 there is no retry. Ending the try stops the manager in a session, and
outside one gives the previous list back. A
wrong password (`AUTH_FAILED`), no such network (`AP_NOT_FOUND`) or the manager's whole join
timeout (`JOIN_TIMEOUT`) fail the try at once. The try's own limit (`try_timeout_ms`, 28 s for
Improv) holds throughout.

**A try that joins**, with a store: the handler saves with one
[`owlink_store_edit()`](storage.md#edit) of the current record: the candidate put first (the
same SSID removed, the networks past the store's limit dropped), the other networks with their
pins, the stored configuration (none stored: none saved) and the stored values kept, and for a
try from the page the [fields](#fields)' values set: `SAVED`, then `VALUES` for a page try
whose fields were shown. When the edit fails, or without a store, the handler keeps the
candidate alone and raises `CONNECTED` with `saved` false and the store's result; the next try
that joins edits again, so nothing stored is lost. The manager stays connected on the
candidate; it gets the saved list only when it next leaves `CONNECTED`, since a change of
networks while connected rejoins. Improv then sends state Provisioned and the RPC result (with
`url`). In a session: `LINGER` where the access point still runs, else the session ends at once.

**A try that fails** raises `FAILED` with why (`owlink_prov_fail_t`): `JOIN` (the manager's
reason and raw code), `TIMEOUT`, `REFUSED` (init or set refused it, with the result) or
`ABANDONED` (the session ended during the try). Improv sends error 0x03, then state Ready. In a
session the manager stays stopped and the handler returns to `ACTIVE`, starting the access point
again where it was stopped (with a fresh address: arduino-pico's can change); outside a session
the previous list is given back.

**Giving back** the previous list (the setup's list, or the handler's own once a try has joined)
means `owlink_set_networks_bssid()` with it and, with `start_on_give_back` true, `owlink_start()`;
an empty previous list (after **Forget all**) leaves the manager stopped, with the list it had.
An application that calls `owlink_start()` then would join the forgotten networks: after
`NETWORKS`, it reloads the store between polls (not in the callback) into a buffer of its own
that the manager isn't borrowing, never into the data it initialised the manager with.

**The manager's lock:** each request the handler makes may fail to take the manager's lock
(`OWLINK_ERR_LOCK`). The handler keeps its requests in a short ordered list and issues them
again at each poll until they are taken; `requests_owed` in the status counts them. An
application that wants the manager stopped after a give-back sets `start_on_give_back` false,
or waits until `requests_owed` reads 0 before its own `owlink_stop()`. With a lock whose takes
can time out, the manager's own poll may run when the handler's calls couldn't; the rule that a
try never restarts the radio holds when the handler's status read and stop take the lock in the
poll right after the failure, always so with the default no-op lock.

## Events

`owlink_prov_event_t`, raised from `owlink_prov_poll()` only, to the hook set with
`owlink_prov_set_event_cb()`:

| Event | When | Fields |
|---|---|---|
| `STARTED` | a session began | `reason`: `APP` or `CANT_CONNECT` |
| `TRYING` | a network is tried | `ssid` |
| `SAVED` | it joined and was saved | `ssid`, `saved` true |
| `CONNECTED` | it joined but wasn't saved | `ssid`, `result` (the store's; `OWLINK_OK` without a store) |
| `FAILED` | it didn't join | `ssid`, `fail`, `join_reason` and `raw` (for `JOIN`), `result` (for `REFUSED`) |
| `STOPPED` | a session ended, always last | `result` (`OWLINK_ERR_PLATFORM` when the access point or the page didn't start within 5 s) |
| `VALUES` | the [fields](#fields)' values were saved, or weren't | `result` (the store's) |
| `NETWORKS` | the [saved networks](#the-saved-networks) were changed, or weren't | `result` (the store's) |

Which events a write raises, in order:

| What ran | Events |
|---|---|
| A try joined | `SAVED` or `CONNECTED`; then `VALUES` with the same result when it was a page try whose fields were shown (even if no value changed); none for an Improv try, or when the fields were hidden |
| Save settings | `VALUES`, any result |
| Up, Down, Forget | `NETWORKS`, any result, except Forget's erase (next row) |
| Forget of the only stored network (it erases), or Forget all | one `NETWORKS`, with the erase's result |
| A busy or malformed request, a refused form or Save settings, a confirmation page | none |

`ssid` is never a password. The hook may call `owlink_prov_start()`, `owlink_prov_stop()` and
`owlink_prov_improv_input()`; they are carried out at the next poll. The manager's own events
(`WIFI CONNECTED`, `INTERNET_UP`) still come through its own callback.

## Status

`owlink_prov_get_status()` copies `owlink_prov_status_t`:

| Field | What |
|---|---|
| `state`, `reason` | the state, and why the session began (`NONE` for a try Improv began outside one) |
| `ssid` | the latest network tried (never a password) |
| `fail`, `fail_reason`, `fail_raw`, `fail_result` | the latest try's failure (`NONE`: none) |
| `saved`, `store_result` | whether the latest network that joined was saved, and the store's result; a successful Save settings sets them too |
| `scan_count` | the networks in the page's list |
| `requests_owed` | manager requests not yet taken (a lock refused them) |
| `improv_state` | Improv's state (2 Ready, 3 Provisioning, 4 Provisioned) |

## Results

The handler and its ports return the library's [result codes](api.md#results):

| Code | From |
|---|---|
| `OWLINK_ERR_NULL` | every function given a NULL `p`, `out`, `cfg` or required setup pointer; the ports' and serial ports' setup given NULL |
| `OWLINK_ERR_NOT_INIT` | `owlink_prov_start()`, `_stop()`, `_improv_input()`, `_set_event_cb()` and `_get_status()` on a handler not initialised; `owlink_prov_esp_idf_port()` without the access point netif |
| `OWLINK_ERR_PORT` | `owlink_prov_init()`: a port function the enabled ways in need is missing |
| `OWLINK_ERR_CONFIG` | `owlink_prov_init()`: a value out of range, no way in, a list that doesn't match the manager's state, or a field, title, colour, logo or text that breaks its rule; a serial port without room for a packet, stdio's UART or a UART already taken (`owlink_prov_uart_rp2_init()`), a UART number out of range or a USB-Serial-JTAG driver already installed (`owlink_prov_serial_esp_idf()`); `owlink_ring_init()` with a size that isn't a power of two |
| `OWLINK_ERR_LOCK` | `owlink_prov_init()`: the manager's status read failed to take its lock (call again) |
| `OWLINK_ERR_UNSUPPORTED` | a serial port this build lacks (`owlink_prov_serial_pico_usb()` without USB stdio, USB-Serial-JTAG on a chip without it, the Arduino `HardwareSerial` overload before ESP32 core 4.0); the sockets interface where sockets aren't built |
| `OWLINK_ERR_PLATFORM` | the RP2040/RP2350 UART driver with no free spin lock; `owlink_prov_serial_esp_idf()` when ESP-IDF refuses to install the UART or USB-Serial-JTAG driver; `STOPPED`'s result when the access point or the page didn't start within 5 s |

## Fields

The setup page can ask for the application's own settings, saved in the store's record beside
the networks (its [values](storage.md#values)), so a power cut never keeps one without the
other. The Pico SDK example's two:

```c
static const owlink_prov_field_t s_fields[] = {
    {"name", "Device name", OWLINK_PROV_FIELD_TEXT, 32U, true, "e.g. lamp-1"},
    {"mqtt", "MQTT server", OWLINK_PROV_FIELD_TEXT, 63U, false, "e.g. broker.local"}};

/* In the poll, never blocking: NULL accepts; a message refuses, shown for field *bad. */
static const char *check_fields(void *user, const char *const values[], uint8_t count,
                                uint8_t *bad)
{
  /* values[0] is the device name: letters, digits and '-', not first */
  ...
}

pcfg.fields = s_fields;
pcfg.field_count = 2U;
pcfg.check = check_fields;
```

| `owlink_prov_field_t` | What |
|---|---|
| `key` | the store's key: 1 to 15 bytes of `a-z`, `0-9` and `_`, each field's own |
| `label` | shown above the input, at most 48 bytes of UTF-8; NULL: the key |
| `type` | `OWLINK_PROV_FIELD_TEXT`, `_PASSWORD` (never written back), `_NUMBER` (ASCII digits only) or `_CHECKBOX` ("1" or "0") |
| `max_len` | 1 to 63 bytes |
| `required` | must not be empty; not on a checkbox, which always sends "1" or "0" |
| `placeholder` | the input's grey hint, at most 48 bytes of UTF-8; NULL: none |

`owlink_prov_init()` refuses a bad key, type or length, a key twice, a label or placeholder too
long or not UTF-8, `required` on a checkbox, and `fields` NULL with a count
(`OWLINK_ERR_CONFIG`). At most `OWLINK_PROV_FIELDS_MAX` fields ([the switches](#the-switches)).

- **Shown only with a store that opened** (with a record, or with nothing stored), and only
  while the stored values are known: a store read that failed hides the fields and
  **Save settings** until a later read or save succeeds, so empty inputs never overwrite stored
  values. Without a store, Wi-Fi provisioning works as without fields.
- **The form:** the fields follow the password, prefilled with the stored values, except a
  `PASSWORD` field: it is never prefilled, and left empty it keeps the stored value (its input is
  `required` in the browser only while nothing is stored).
- **The checks**, after the busy check and the form's own (the network's name), field by field
  in order, the first failure answering: a bad escape, or a checkbox sending anything but "1"
  ("the form was malformed"); over 63 bytes or over `max_len` ("too long"); not UTF-8 ("not
  valid text"); a `NUMBER` with anything but digits ("digits only"); a required field empty (a
  `PASSWORD` field passes when a value is stored). Then `check`, then the network's own checks.
  A refusal answers a page with the field's label and the message ("Not tried: Device name:
  required.", and **Back**).
- **`check(user, values, count, bad)`** gets the values in field order (a checkbox "1" or "0", an
  empty `PASSWORD` field as the stored value, or "" with none) and returns NULL to accept, else a
  static message, with `*bad` the field it is about. The handler sets `*bad` to `count` first: an
  index left as it is, or out of range, shows the message without a label. It runs in the poll,
  so it never blocks.
- **Saving:** a try from the page that joins saves the values with the network in one
  [edit](storage.md#edit) (an empty `PASSWORD` field left as stored); a try that fails saves
  nothing, and an Improv try (Improv has no fields) keeps the stored values. Keys that aren't
  fields (an older firmware's) stay while there is room, and go last first when the values need
  it; 6 fields always fit.
- **Save settings:** a second button, shown when there are fields and the page's list of saved
  networks is the store's and not empty. It saves the values alone (the networks stay), answers
  "Settings saved." and lingers `ap_linger_ms` (at least 5 s) before the session ends and the
  networks go back to the manager. Refused (not in `ACTIVE`, busy, a check, the store): the
  page says why, and the session goes on. A request that asks for it where it isn't shown (a
  stale tab) is refused the same way.
- **Reading them:** `owlink_prov_value(p, key)`, from the polling task, gives the stored value:
  NULL when the key is absent or the values aren't known, "" when empty. It is current at the
  `VALUES` event, and after the page's saved networks are reloaded or erased. The examples print
  the values at boot and on `VALUES`.

## The saved networks

The setup page lists the saved networks by name (HTML-escaped, in the order the manager uses,
at most the store's limit, then "and K more" for a longer setup list). While the list is the
store's and `OWLINK_PROV_NETWORK_EDIT` is 1, each row has **Up** (not the first), **Down** (not
the last) and **Forget**, and the list ends with **Forget all**. The order matters to
`OWLINK_SELECT_ORDER`, `OWLINK_SELECT_SEEN`, and `OWLINK_SELECT_STRONGEST` for networks the scan
didn't see.

- **The request:** `POST /networks` with `action` (`up`, `down`, `forget`), `i` (the row),
  `seq` (the sequence of the list the page showed) and `tok`, or `action=clear` and `tok`. `tok`
  is a number drawn at init (the port's `rand32`, else the clock), so a page from before a
  reboot is refused. Numbers are 1 to 10 digits, nothing else.
- **The checks, in order:** a body too long; `tok` missing or not the current one ("the list
  changed"); busy (not in `ACTIVE`, a change pending, a request owed, the last list
  unconfirmed: "busy, try again"); the page's list not the store's ("the
  list changed"); a field missing or malformed; then **Forget all**, or **Forget** on the only
  network, without `confirm=1` answers a confirmation page ("This erases every saved network, the
  configuration and the settings.", with **Erase**), and nothing else happens.
- **The edit:** Up, Down and Forget are [edits](storage.md#edit) of the record whose sequence the
  page showed (a pin moves with its network; the configuration and values stay). Rows are matched
  by position and sequence, never by name. Done: 303 to `/`, the page shows the new list.
  `OWLINK_ERR_STALE` (the record changed since the page was made): "the list changed", and the
  handler reads the store again, so the next page shows what is stored. Another refusal: the page
  says why, nothing changes.
- **Forget all** erases the store whatever it holds (the
  [erase](storage.md#erase)); **Forget** of the only stored network erases it too, but only when
  the record is still the one the page showed, so a stale tab never erases a newer list.
- **The manager** is given the new list at once, still stopped for the session; until a reading
  shows it took the list, the next request is busy. After an erase it is given nothing (it
  refuses an empty list): it stays stopped with its old list, and the session no longer ends on
  `timeout_ms` (see [giving back](#sessions-and-tries)).
- **A page still being sent** from a list about to be rewritten is cut off first (its
  connection closed), so no page mixes two lists; the person reloads it.
- Anyone on the setup network can forget networks, as anyone there can add one: set
  `ap_password`.

## Customisation

| Setting | Rule | What |
|---|---|---|
| `page_title` | at most 48 bytes of UTF-8 | the pages' title and heading; NULL: "Wi-Fi setup" |
| `accent` | a CSS colour of 1 to 24 bytes of `#`, letters, digits, `(`, `)`, `,`, `.`, `%` and space | buttons and links; NULL: the built-in blue |
| `accent_dark` | the same | in dark mode; NULL: `accent` (both NULL: the built-in blues) |
| `logo_svg` | 10 to 2048 bytes, from `<svg` to `</svg>`, no `<script` in any case | shown above the title, written as given (the application's markup, never a user's) |
| `text`, `text_count` | see [texts](#texts) | every text on the pages |

`owlink_prov_init()` refuses one that breaks its rule (`OWLINK_ERR_CONFIG`). Every text and value
is HTML-escaped when written (attribute-escaped in a `value=`). The logo and the two colours are
written as given: the colours' characters keep them inside the style block.

### Texts

`text` is an array of `text_count` strings indexed by `owlink_prov_text_t` (`owlink_web.h`),
each at most 256 bytes of UTF-8 (`OWLINK_PROV_TEXT_MAX`). An entry that is NULL, or past
`text_count`, is the built-in English; a shorter array keeps the rest English. The ids are only
ever appended to, so an array stays valid across versions. A text around a value is split in
two: `_BEFORE` and `_AFTER`, or the name of the part.

| Ids | English |
|---|---|
| `LANG` | `en` (the page's `lang`) |
| `INTRO`, `NONE_FOUND` | "Choose the network this device should join.", "No networks found nearby: …" |
| `NETWORK`, `OTHER`, `NETWORK_NAME` | "Network", "Other network…", "Network name" |
| `PASSWORD`, `PASSWORD_HINT`, `SHOW_PASSWORD`, `OPEN` | "Password", "Empty for an open network", "Show password", "open" |
| `CONNECT`, `SAVE_SETTINGS`, `SCAN_AGAIN` | "Connect", "Save settings", "Scan again" |
| `SAVED_NETWORKS`, `UP`, `DOWN`, `FORGET`, `FORGET_ALL` | "Saved networks", "Up", "Down", "Forget", "Forget all" |
| `MORE_BEFORE`, `MORE_AFTER` | "and ", " more" |
| `JOINING_BEFORE`, `JOINING_AFTER`, `TAKES` | "Joining ", "…", "This takes up to half a minute." |
| `CONNECTED_BEFORE`, `AS`, `SAVED`, `UNSAVED`, `CLOSES` | "Connected to ", " as ", ", and saved.", ", but not saved.", "This setup network closes shortly; …" |
| `FAILED_BEFORE`, `TRY_AGAIN`, `NOTHING_YET`, `BACK` | "Couldn't join ", "Try again", "No network tried yet.", "Back" |
| `SETTINGS_SAVED` | "Settings saved." |
| `FINAL_AFTER`, `GOES_AWAY` | ".", "This setup network goes away now. …" (the final page) |
| `NOT_TRIED`, `NOT_SAVED` | "Not tried: ", "Not saved: " (a refusal's lead) |
| `CONFIRM`, `ERASE` | "This erases every saved network, the configuration and the settings.", "Erase" |
| `MALFORMED`, `TOO_LONG`, `NO_NAME`, `TRYING`, `BUSY` | "the form was malformed", "a field is too long", "no network name", "busy: a network is being tried", "busy, try again" |
| `NOT_VALID`, `NO_OPEN`, `TIMEOUT`, `ENDED`, `LIST_CHANGED` | "not a valid network", "this device can't join an open network", "not joined in time", "setup ended", "the list changed" |
| `REQUIRED`, `FIELD_LONG`, `DIGITS`, `NOT_TEXT`, `STORE_FAILED` | "required", "too long", "digits only", "not valid text", "the store failed" |

Each id is `OWLINK_PROV_TEXT_` and the name above; `owlink_web.c` holds the full English. The
MicroPython twin takes `strings`, a dict by the lowercase names (`{"connect": "Verbinden"}`).

## The web server, DNS and DHCP

The handler serves the setup page, answers DNS and (on the Pico SDK) runs a DHCP server, all
through the platform's network interface (`owlink_prov_net_t`: `open`, `close`, `accept`, `recv`,
`send`, `end`, the optional `ended`, `udp_recv` and `udp_send`). Everything is bound to the
access point only, so the page can't be reached from the home network, and nothing is served
once provisioning is over: to change the network later, start a session (a button, a menu) or
use Improv.

**The pages** (`owlink_web.{h,c}`; HTTP/1.0, `Connection: close`, always a `Content-Length`, and
`Cache-Control: no-store` on every page; no JavaScript needed, a little used where there is some):

| Request | Answer |
|---|---|
| `GET /` | the setup page: the logo and title; the [saved networks](#the-saved-networks) with their buttons; a **Network** dropdown of the networks found, strongest first, each with a lock or "open" and the signal's bars; **Other network…** at its end reveals a box for a name that isn't listed (with no list the box alone, required); **Password** with **Show password**; the [fields](#fields); **Connect**, and **Save settings** where it applies; **Scan again** |
| `POST /save` | the form (`application/x-www-form-urlencoded`: `ssid` the network chosen, `other` the typed name, used only when no listed network is chosen, `password`, and the fields `f0` to `f5`; `+` and `%XX` decoded, `%00` or a bad escape refused): the network received, then 303 to `/status`; where the access point can't stay up (`ap_with_sta` false), the final page instead; a refused network or field: a page saying why. With `save` (the **Save settings** button): the values alone, then the status page's "Settings saved." |
| `POST /networks` | a [saved network's action](#the-saved-networks): 303 to `/`, a confirmation page, or a page saying why; the 404 with `OWLINK_PROV_NETWORK_EDIT` 0 |
| `GET /status` | the try's state: joining (a spinner), connected (the station's address) and saved, connected but not saved, or failed and why with **Try again**. While joining, the page fetches `/status` again every 2 s in the background (each fetch given up after 4 s) and replaces its card until the outcome comes, so a fetch held up while the board joins is simply tried again; without JavaScript it reloads every 2 s |
| `GET /scan` | a scan requested, then 303 to `/` |
| `GET /favicon.ico`, `/apple-touch-icon.png`, `/apple-touch-icon-precomposed.png` | 404 with no body (a redirect would send the whole page for each icon) |
| anything else, or another `Host:` | 302 to `http://<access point>/`, which makes a phone's captive-portal check (`/generate_204`, `/hotspot-detect.html`, `/connecttest.txt`) open the page |

- The pages use a light card layout with dark mode; every SSID and text shown is HTML-escaped,
  and no password is ever written back.
- **Connections:** up to 3 at once (`OWLINK_PROV_WEB_SLOTS`: a phone opens its portal check, the
  page and the icon together); a fourth is refused by the port. The 3 share **one request
  buffer**, read one request at a time, as WiFiManager's server does; a connection needs it only
  while its request is read, since pages are written as they are sent. Each poll, the holder
  reads on, then the waiting connections are offered the buffer in turn, several requests in a
  poll when they are complete.
- **Limits:** a request whose first byte came 5 s ago and isn't complete is answered 400, and the
  next connection gets the buffer. A connection that sends nothing (a browser's spare
  preconnection) never holds the buffer, and is closed unanswered 10 s after it was accepted: an
  answer there would be read by the browser as the answer to the next tap. Headers are read as a
  stream, keeping only the request line (a path of at most 64 bytes), `Host` and
  `Content-Length`; a line over 256 bytes is answered 400. A body over `OWLINK_WEB_BODY_MAX`
  (1664 bytes by default: 512, and 192 a field) is read to its end and answered with a page saying
  a field is too long. A response not taken within 5 s is dropped.
- **Sizes:** each poll sends up to 2 KB a connection. The setup page is 2.7 KB without a list,
  4.6 KB with 16 networks, and about 11.6 KB with 16 networks, 8 saved, 6 full fields and a 2 KB
  logo, in plain letters; escaping (a `"` is written `&quot;`) can bring that to about 23 KB.
  The others are 2.1 to 2.7 KB, plus the logo, which every page carries. On a Pico W a
  poll that sends a page takes at most about 14 ms.
- The `Host` comparison ignores a `:port`, and a request without `Host` counts as the access
  point's own, so a client that sends none is never redirected in a loop.

**DNS** (UDP 53): every A query is answered with the access point's address (TTL 60), other
types with no record; a phone's captive-portal lookups then reach the page.

**DHCP** (`owlink_dhcpd.{h,c}`, the Pico SDK only; the other platforms' access points bring
their own): 4 leases from `.16`, an hour each, keyed by MAC; the router and DNS options are the
access point's address. No option 114 (RFC 8910 names a captive-portal API over HTTPS, which the
board can't serve).

**The final page's delivery** (`ap_with_sta` false): once the page is taken, the handler `end()`s
the connection and waits until the interface's `ended()` reads 1 (lwIP: the client closed), or a
fixed 1500 ms where `ended` is NULL (sockets, WiFiS3), at most 5 s, before it stops the access
point.

## Improv

Improv Wi-Fi over serial (`owlink_improv.{h,c}`): the handler speaks it on any serial port the
application gives it.

- **Commands:** 0x01 send Wi-Fi settings (a try, also outside a session, then state Provisioned
  and an RPC result with `url`, or error 0x03 then Ready); 0x02 current state (when Provisioned,
  also the RPC result); 0x03 device info (firmware name and version, the port's `chip`, the
  device name); 0x04 scanned networks (one result per network, SSID, RSSI and `YES`/`NO` for a
  password, then an empty result). Any other command: error 0x02. Every command is first
  answered with error 0x00.
- **0x04 in `ACTIVE`**, on a port that scans, waits for the scan it asks for (at most 10 s from
  the command), then answers from the list. In `STOPPING` and `LINGER` it answers at once from
  the list as it is (empty in `STOPPING`, since each session starts with a fresh list; the
  session's in `LINGER`); outside a session, during a try, or on a port without a scan, the empty
  result at once.
- **Framing:** each packet goes out as `"\n" + packet + "\n"` in one `write()`, since the browser
  client looks for a packet at the start of a line and other tasks' log output may have left one
  open. The input parser restarts on any byte that doesn't fit, so log text and newlines pass; a
  bad checksum is error 0x01.
- **No length byte of 10:** the browser client resets its line on a byte 10 while it reads a
  packet's header, so no packet has 10 bytes of data: scan results write the RSSI with at least
  3 characters (`-09`), and `owlink_prov_init()` refuses a `url` of exactly 7 bytes and a device
  info whose data would be 10 bytes.
- **Pacing:** at most one packet a poll; a refused `write()` keeps the packet for the next poll,
  and one refused for 2 s is dropped with the rest of its reply, so a port nobody reads never
  stalls Improv.
- **`tools/owlink_improv.py`** is a client for a computer: `state`, `info`, `scan`,
  `wifi=SSID` (the password from `OWLINK_WIFI_PASSWORD`, else asked for without echo),
  `wifi:0` / `wifi:1` from a `wifi_credentials.h`, `bad:N` (a wrong password) and `wait:S`.
  `--mask` hides every SSID and BSSID in its output (a password is never printed), and
  `--no-reset` opens the port with DTR and RTS released, for ESP32 boards that wire them to EN
  and IO0. It needs `pyserial`.

```sh
python tools/owlink_improv.py COM17 state info scan
python tools/owlink_improv.py /dev/ttyUSB0 --no-reset wifi=MyNetwork
```

## The Improv serial port

The handler never touches a UART: the setup's `serial` (`owlink_prov_serial_t`) gives it

- `write(ctx, data, len)`: takes the whole packet or nothing, never waits;
- `read(ctx, buf, len)`: the bytes there now (NULL: the application feeds
  `owlink_prov_improv_input()` instead).

Every byte value can appear in a packet, so the port must be binary (no CR/LF translation).
**The receive rule:** a port whose receive buffer drops bytes when full holds at least 512
bytes, more than the largest packet (265), so a packet that arrives between two polls (up to
250 ms apart) is never cut. Ports that push back instead (TinyUSB's CDC, the UNO R4's `Serial`)
need nothing. Each platform offers ready ones:

| Platform | Port | Notes |
|---|---|---|
| Pico SDK | `owlink_prov_serial_pico_usb()` | USB stdio; [below](#pico-sdk) |
| Pico SDK, arduino-pico | `owlink_prov_uart_rp2_init()` | a hardware UART; [the driver](#the-rp2040-and-rp2350-uart-driver) |
| ESP-IDF | `owlink_prov_serial_esp_idf()` | a UART or USB-Serial-JTAG; [below](#esp-idf) |
| Arduino | `owlink_prov_serial_arduino()` | a `Stream`, and on the ESP32 `HardwareSerial` and `HWCDC` overloads; [below](#arduino) |
| MicroPython | stdin/stdout, or a `machine.UART` | [below](#micropython) |

## The provisioning port

`owlink_prov_port_t` is what each platform supplies:

| Field | What |
|---|---|
| `ap_start(ctx, ssid, password, channel)` | starts the access point; false: it didn't (the handler undoes it with `ap_stop()` and retries for 5 s, then ends the session with `OWLINK_ERR_PLATFORM`) |
| `ap_stop(ctx)` | stops it |
| `ap_address(ctx, ip)` | its address, read after every start |
| `mac(ctx, mac)` | the station's MAC, for the default name |
| `chip` | Improv's device info: "RP2040", "ESP32-S3", ... |
| `ap_with_sta` | the station can join while the access point runs |
| `dhcp` | the handler runs its own DHCP server (only the Pico SDK's port) |
| `net` | the setup page's [network interface](#lwip) |

| Platform | Access point | Network interface | DHCP | `ap_with_sta` |
|---|---|---|---|---|
| Pico SDK | `cyw43_arch_enable_ap_mode()`, 192.168.4.1, on the [kept or first scan's channel](#sessions-and-tries) | [lwIP](#lwip) | the handler's | yes |
| ESP-IDF | `WIFI_MODE_APSTA`, 192.168.4.1, at 20 MHz, on the kept or first scan's channel | [sockets](#sockets) | ESP-IDF's | yes |
| Arduino ESP32 | `WiFi.softAP()`, at 20 MHz, on the kept or first scan's channel | sockets | the core's | yes |
| arduino-pico | `WiFi.softAP()` | lwIP | the core's | no |
| UNO R4 WiFi | `WiFi.beginAP()` | WiFiS3 | the module's | no |
| MicroPython | `network.WLAN(network.AP_IF)`; on the Pico W on the kept channel, else the scan's (`scan=True`) | sockets | the firmware's | yes on the Pico W, no on the ESP32 ([below](#micropython)) |

`close()` comes before every `ap_stop()`, and `open()` with a fresh `ap_address()` after every
`ap_start()`, since a stopped access point's netif or sockets are gone.

### Pico SDK

`src/extensions/provisioning/pico_sdk/owlink_prov_pico.{h,c}`: link `owlink_prov_pico`
(`ports/pico_w/CMakeLists.txt`) beside `owlink_pico_w`, and call
`owlink_prov_pico_port(&ctx, &port)` after `cyw43_arch_init()`.

- **The access point** runs beside the station. Bringing a netif up makes it lwIP's default, so
  after the access point starts and after it stops, the port makes the station's netif the
  default again: the board's own traffic keeps using the station.
- **The setup page** runs over lwIP's raw API ([lwIP](#lwip)), with the handler's DHCP server.
- **The channel:** a scan result's channel is the access point's control channel (the driver's
  record's `ctl_ch`; the driver itself gives a 40 MHz access point's centre channel), and the
  port's `info()` reports the station's channel (while no scan of the port's runs), so the
  [kept channel](#sessions-and-tries) works and a setup network that didn't move lingers
  `ap_linger_ms`. [ports.md](ports.md#pico-w-scan-and-probe) has the details, and
  `OWLINK_DEBUG_SCAN_TRACE` prints each result's record ([tracing](#tracing)).
- **The chip can stall a phone's traffic at the join:** as the station joins, even on the access
  point's own channel, a phone on the setup network may get nothing through for up to about
  30 s, then recovers (seen on some joins, not all). The phone's status page then catches up
  only if the access point is still there: the examples set `ap_linger_ms` to 60000.
- **lwIP's heap:** each response holds up to a full segment (`TCP_MSS`) of lwIP's heap until the
  phone acknowledges it. The example sets `MEM_SIZE` to 16384 (the Pico SDK examples' 4000 held
  two, and a page then waited while a join delayed the phone's acknowledgements), and
  `MEMP_NUM_TCP_PCB` 10 and `MEMP_NUM_UDP_PCB` 8 for the page's connections beside the probes.
- **Improv over USB:** `owlink_prov_serial_pico_usb()` writes through USB stdio alone
  (`stdio_usb.out_chars()`, no CR translation, not to UART stdio) and only when a host holds the
  port open (`stdio_usb_connected()`: DTR set) and TinyUSB's transmit FIFO has room for the whole
  packet; it reads with `stdio_usb.in_chars()`. With no host, every packet is refused and each
  reply dropped after 2 s. Define
  `CFG_TUD_CDC_TX_BUFSIZE` of at least 256 (the example: 1024, and `CFG_TUD_CDC_RX_BUFSIZE` 256;
  the SDK's default 64 would refuse every packet over 64 bytes): below 256 the call returns
  `OWLINK_ERR_CONFIG`; without USB stdio, `OWLINK_ERR_UNSUPPORTED`. Nothing else may print
  through USB stdio from another task while Improv uses it (a print between the room check and
  the write would wait and cut the packet).
- **Improv on a hardware UART:** [the driver](#the-rp2040-and-rp2350-uart-driver); the example's
  `owlink_provisioning_uart` target uses `uart1` on GP4 (TX) and GP5 (RX), with no stdio.
- **The presets** `pico-w-provisioning` and `pico2-w-provisioning` build both targets.

### The RP2040 and RP2350 UART driver

`src/extensions/provisioning/serial/owlink_prov_uart_rp2.{h,c}`: an interrupt-driven serial port
on a hardware UART, for the Pico SDK (`OWLINK_PROV_UART_RP2`, set by `owlink_prov_pico`) and
arduino-pico, where the core's `SerialUART` doesn't buffer transmits.

```c
static owlink_prov_uart_rp2_t s_uart;
owlink_prov_serial_t serial;
owlink_result_t r = owlink_prov_uart_rp2_init(&s_uart, &serial, uart1, 4U, 5U, 115200U);
```

- A 1024-byte transmit and a 512-byte receive ring inside the driver (static). The UART's
  interrupt moves received bytes into the receive ring (full: dropped and counted,
  `owlink_prov_uart_rp2_stats()`) and refills the 32-byte FIFO from the transmit ring; `write()`
  puts a whole packet in the ring or refuses it, never waiting for the line.
- The refill and the interrupt's mask or unmask are made together under a hardware spin lock, so
  `write()` and `read()` may run on either core, under FreeRTOS SMP too; init on the core that
  should take the interrupt.
- The RX pin is pulled up, so an unconnected pin idles high instead of reading noise.
- Init refuses the UART stdio uses (`PICO_DEFAULT_UART` under `LIB_PICO_STDIO_UART`) and a UART
  already taken with `OWLINK_ERR_CONFIG`; with no free spin lock, `OWLINK_ERR_PLATFORM`.
  `owlink_prov_uart_rp2_deinit()` masks the interrupts, removes the handler and gives the spin
  lock back.
- On arduino-pico, don't `begin()` that `Serial1` or `Serial2` too: both would claim the UART's
  interrupt.

### ESP-IDF

`src/extensions/provisioning/esp_idf/owlink_prov_esp_idf.{h,c}`, built by the `owlink`
component. The order of the setup calls matters:

```c
esp_netif_t *sta = owlink_esp_idf_create_sta_netif();    /* the station's first */
esp_netif_t *ap = owlink_prov_esp_idf_create_ap_netif(); /* instead of the default AP call */
ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
(void)owlink_esp_idf_port(&port);
(void)owlink_prov_esp_idf_port(&s_prov_ctx, &pport);    /* OWLINK_ERR_NOT_INIT without ap */
```

`owlink_prov_esp_idf_create_ap_netif()` wraps `esp_netif_create_default_wifi_ap()` and returns
NULL until the station's netif exists: creating the access point's first would register
ESP-IDF's default handlers ahead of the station port's.

- **The access point** runs beside the station (`WIFI_MODE_APSTA`, WPA2 or open, at most 4
  clients) at 20 MHz, and the mode goes back to `WIFI_MODE_STA` when it stops. At ESP-IDF's
  default 40 MHz a router was seen never to answer the station's authentication, 4 attempts of
  4, while at 20 MHz it joined at once. It starts on the channel of the board's last connection,
  else on the first scan's ([the access point's channel](#sessions-and-tries)); `info()` gives
  the joined access point's primary channel.
- **The setup page** runs over [sockets](#sockets); DHCP is ESP-IDF's.
- **Improv:** `owlink_prov_serial_esp_idf(&s, &serial, kind, uart_num)` on any `UART_NUM_x`
  (configured first: `uart_param_config()`, `uart_set_pin()`; the console's already is) or on
  USB-Serial-JTAG.
  - The driver is installed with a 1024-byte transmit and a 512-byte receive ring when it isn't
    installed yet. A UART driver already installed needs a transmit ring with 486 bytes free
    (after at most 100 ms of draining), else `OWLINK_ERR_CONFIG` (ESP-IDF's console helper
    installs one with none). A USB-Serial-JTAG driver already installed (by the application, or
    esp_console's REPL) is refused with `OWLINK_ERR_CONFIG`: its owner may read Improv's input.
  - When the port carries the console, stdio is switched to the driver, so stdio's line-ending
    conversions never touch Improv's bytes and log lines go through the same ring, between
    packets, never inside one: a UART when it is `CONFIG_ESP_CONSOLE_UART_NUM`, USB-Serial-JTAG
    whenever `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED` is set (the primary console, or the
    secondary one ESP-IDF 6.1 adds by default on the S3, C3 and C6).
  - A UART write is made only when the ring has 2 × (packet + 32) bytes free, so the driver
    doesn't wait for the handler's own packets. Other tasks logging through the same UART can
    take that room first; the write then waits for their output (typically a few tens of ms).
    A UART nothing else logs to, USB-Serial-JTAG, or the log level at None avoids it.
- **The example** ([examples/esp-idf/provisioning](../examples/esp-idf/provisioning), preset
  `esp-idf-provisioning`) polls the manager and the handler from one task, keeps the store in
  NVS, starts a session on the BOOT button (GPIO0, GPIO9 on the C-series), and uses
  USB-Serial-JTAG for Improv where it is the console, else the console UART.

### Arduino

`owlink_prov_arduino_port(&port)` fills the port for the board's core (the Arduino ESP32 core,
arduino-pico, the UNO R4), and `owlink_prov_serial_arduino(&serial, stream)` gives Improv a
stream the sketch has begun. A sketch includes `<owlink_arduino.h>` first, then
`"extensions/provisioning/arduino/owlink_prov_arduino.h"`. The example
([examples/arduino/provisioning](../examples/arduino/provisioning)) runs on all three.

#### Arduino ESP32

- **The access point:** `WiFi.softAP(ssid, password, channel or 1, 0, 4)` beside the station,
  then `WiFi.AP.bandwidth()` to 20 MHz (as on [ESP-IDF](#esp-idf)); stopped with `WiFi.AP.end()`.
  `softAP()` waits for the access point's start event (a few ms, at most 1 s): a bounded wait
  inside the poll. The setup page runs over [sockets](#sockets). `info()` gives the joined access
  point's primary channel (`esp_wifi_sta_get_ap_info()`), which the core's background scan
  doesn't move, for the [kept channel](#sessions-and-tries).
- **Improv on a UART:** the `HardwareSerial` overload (core 4.0 or later; earlier cores get
  `OWLINK_ERR_UNSUPPORTED`). Call `setTxBufferSize(1024)` and `setRxBufferSize(512)` before
  `begin()`: core 4.0 starts a UART with no transmit ring, and the overload refuses one with
  under 486 bytes free (`OWLINK_ERR_CONFIG`). On `Serial0` (the console UART) it switches the
  console to the driver; keep the Core Debug Level at None, since `log_x` writes straight into
  the FIFO.
- **Improv on USB-Serial-JTAG** (the S3, C3, C6 with `USBMode=hwcdc`): the `HWCDC` overload,
  with the same two buffer calls before `begin()`; nothing else may print meanwhile
  (`esp_log_level_set("*", ESP_LOG_NONE)`, no `printf`).
- TinyUSB's `USBCDC` (USB CDC on boot with `ARDUINO_USB_MODE` 0: the S2, an S3 in OTG mode) has
  a 64-byte FIFO and isn't supported for Improv; the example then uses `Serial0`.

#### arduino-pico

- **The access point stops for each try** (`ap_with_sta` false): the core's
  `WiFi.disconnect()` turns access point plus station into access point only, and the next join
  would then start an access point named as the router, with its password. So the port's
  `softAPdisconnect(true)` comes before every try, and the handler starts the access point again
  only once the manager is stopped. Its address can change between 192.168.4.1 and
  192.168.42.1, so it is read after every start.
- **The setup page** runs over [lwIP](#lwip), each operation inside the core's `LWIPMutex`, or
  under FreeRTOS through `__lwip()`. DHCP is the core's.
- **Improv:** USB `Serial` through the `Stream` overload (written when TinyUSB's FIFO has room for
  the packet); the hardware UARTs through [the driver](#the-rp2040-and-rp2350-uart-driver), since
  `SerialUART` doesn't buffer transmits.
- **No open networks:** the core's station port can't join one (`no_open_networks`), so the
  handler refuses an open network with a reason, even though the page's password box says it may
  be left empty.

#### UNO R4

- **One mode at a time** (`ap_with_sta` false): `WiFi.beginAP()` starts the access point and
  `WiFi.end()` stops it (resetting the module), so the access point goes down for each try.
- **The setup page** runs over WiFiS3's `WiFiServer`, `WiFiClient` and `WiFiUDP`, each call a
  serial round trip to the module (one that hangs stalls up to 10 s, as the probes do). DHCP is
  the module's.
- **No scan list:** the module's scan blocks, so the person types the network's name.
- **Improv:** `Serial` or `Serial1` through the `Stream` overload. The core's `UART::write()`
  waits until the transfer ends, so each packet blocks while it is sent (at most about 18 ms at
  115200, as every `Serial.print()` there does).

## The network interfaces

### lwIP

`src/extensions/provisioning/lwip/owlink_prov_lwip.{h,c}` (Pico SDK, arduino-pico): a listening
TCP PCB, 3 connections and UDP PCBs for DNS and DHCP, all bound to the access point's netif
(`tcp_bind_netif()`, `udp_bind_netif()`, DHCP replies by `udp_sendto_if()`).

- **One unit in lwIP's context:** every operation runs through the platform's `run(fn, arg)`
  hook (Pico SDK: `cyw43_arch_lwip_begin()` / `_end()`), since lwIP's callbacks touch the same
  slots. The receive callback never refuses data: each slot keeps its pbuf chain, and `recv()`
  copies out, frees what it consumed and only then calls `tcp_recved()`.
- **No TIME_WAIT on the board:** `end()` waits until everything sent is acknowledged, then for
  the client's FIN, and closes (a passive close), so port 80 can be bound again at once and no
  reset loses a page the client hasn't read. No FIN within 2 s of the last acknowledgement, or
  no close within 5 s of `end()`, aborts the connection, as `close()` does. Callbacks are cleared
  before every close or abort.
- A slot is free again only once `ended()` has read 1 for it, so a closed slot is never handed to
  a new connection.
- **UDP:** lwIP keeps no datagrams, so the interface queues 4 per service (the newest dropped
  when full), freed at `close()`.
- **Counts:** `owlink_prov_lwip_stats(&l, &out)` gives the connections accepted, refused (all 3
  busy), closed (the client first), aborted and reset since init, read inside lwIP's context.

### Sockets

`src/extensions/provisioning/esp_idf/owlink_prov_sockets.{h,c}` (ESP-IDF, Arduino ESP32; Linux for
the host test N03): non-blocking BSD sockets, a listening socket (`SO_REUSEADDR`), 3 connections
and a UDP socket for DNS, bound to the access point's address. No DHCP service (the platforms
bring their own). `end()` drains what the client still sends, then closes; `ended` is NULL, so
the handler waits a fixed 1500 ms before stopping the access point after a final page. A datagram
larger than the buffer is dropped (`MSG_TRUNC`).

## The ring

`src/extensions/provisioning/serial/owlink_ring.{h,c}`: a single-producer, single-consumer ring
on storage the caller gives (a power-of-two size): `owlink_ring_put()` (all or nothing),
`owlink_ring_get()`, `owlink_ring_used()`, `owlink_ring_free()`. The head is written only by the
writer and the tail only by the reader, with acquire and release atomics under GCC and Clang and
`volatile` with barriers under MSVC, so a writer and a reader on two cores, or an interrupt and a
task, need no lock.

## Tracing

`OWLINK_DEBUG_PROV_TRACE` (0 by default: no trace code, no `printf`) prints a line for each web
request and what it was answered, each response dropped and each idle connection closed, each
state change, the access point's channel and each refused start, each network action and
settings save with the store's result, each page closed because its list was rewritten, and each
Improv command, through `OWLINK_DEBUG_PRINTF` (`printf` unless defined):

```
PROV state: ACTIVE -> TRYING
PROV ap: up on channel 4
PROV web 0: GET /status host=192.168.4.1 -> status
PROV web 1: GET /favicon.ico host=192.168.4.1 -> 404
PROV web 2: idle, closed
PROV web 0: dropped, not taken in 5000 ms
PROV networks: down 0 -> OK
PROV settings: saved -> OK
PROV ap: open() refused on 192.168.4.1
PROV improv: command 0x01
```

`OWLINK_DEBUG_SCAN_TRACE` (0 by default, the same rules) is the CYW43 ports' (the Pico SDK and
arduino-pico): for each scan that completes, one line per result (the first 32) with its
record's version and length, the control channel read from it (0 when the record's version or
length doesn't allow the read), the driver's channel and the channel kept, and its RSSI; no SSID
or BSSID. The callback records them and the port's scan poll prints them, after its lock, at
the poll that sees the scan end; an abandoned scan prints nothing.

```
SCAN: version 109 length 508 ctl 4 chanspec 6 -> channel 4 rssi -52
SCAN: 3 more not shown
```

- **Pico SDK example:** configure with `-DOWLINK_DEBUG_PROV_TRACE=ON` (it then also prints the
  lwIP connection counts and the devices on the access point when they change) and
  `-DOWLINK_DEBUG_SCAN_TRACE=ON`, best in a build directory of their own (`-B`), since CMake
  keeps an option's value in the cache. Elsewhere, add the definition to the target that
  compiles the port.
- **ESP-IDF:** add `OWLINK_DEBUG_PROV_TRACE=1` to the build's compile definitions, in the
  project's `CMakeLists.txt` before `project()`: `idf_build_set_property(COMPILE_DEFINITIONS
  "OWLINK_DEBUG_PROV_TRACE=1" APPEND)` (for the repository's presets, which build through the
  root `CMakeLists.txt`, there).
- **Arduino:** arduino-cli's build properties, for C and C++ alike. It keeps only the last value
  given for a property, so every define goes in one value. On arduino-pico, set the board's
  Debug Port too (`dbgport=Serial` in the FQBN, or Tools > Debug Port): without it the core drops
  `printf` output.

  ```sh
  F="-DOWLINK_DEBUG_PROV_TRACE=1 -DOWLINK_DEBUG_SCAN_TRACE=1"
  arduino-cli compile --fqbn rp2040:rp2040:rpipicow:dbgport=Serial \
    --build-property "compiler.c.extra_flags=$F" --build-property "compiler.cpp.extra_flags=$F" \
    examples/arduino/provisioning
  ```

- **MicroPython:** `Prov(..., trace=print)` gives the same `PROV` lines (with the exception for a
  refused access point start).
- The lines go to the same port as Improv when that is the console; Improv clients skip them.

## The switches

Build-wide defines: every file that includes the handler or the store must see the same value,
since they change structures' sizes, so never a `#define` in a sketch or one source file.

| Define | Default | What |
|---|---|---|
| `OWLINK_PROV_FIELDS_MAX` | 6; 0 on the UNO R4 WiFi | the most [fields](#fields), 0 to 6. 0: no fields, no Save settings, none of their RAM |
| `OWLINK_PROV_NETWORK_EDIT` | 1 | 1: the [saved networks](#the-saved-networks)' buttons and a second list buffer. 0: the names only, `POST /networks` answered 404, one list buffer |
| `OWLINK_STORE_NETWORKS_MAX` | 4; 2 on the UNO R4 WiFi | the networks kept in RAM and saved, 1 to 8 ([storage.md](storage.md#how-many-networks)) |
| `OWLINK_WEB_BODY_MAX` | 512 + 192 × `OWLINK_PROV_FIELDS_MAX` | the form's body buffer |

- **The root CMake project** (`add_subdirectory()`, the host tests) and **the ESP-IDF
  component** have cache variables for the first three (`-DOWLINK_PROV_FIELDS_MAX=2`, `idf.py
  -DOWLINK_STORE_NETWORKS_MAX=2 build`), passed to every file that uses the library, and only
  when set: empty keeps the headers' defaults.
- **Pico SDK:** the libraries compile inside the application's target, so
  `target_compile_definitions(app PRIVATE OWLINK_PROV_FIELDS_MAX=2)` reaches every file.
- **Arduino:** with arduino-cli, the `compiler.c.extra_flags` and `compiler.cpp.extra_flags`
  build properties, every define in one value each, as for [tracing](#tracing).
- `OWLINK_WEB_BODY_MAX` has no cache variable: a compile definition, where the others go.

## Memory and code size

- `owlink_prov_t` on a Cortex-M0+ (x86-64 in brackets), by [switches](#the-switches):

  | Build | Bytes |
  |---|---|
  | the defaults: 6 fields, editing on, 4 networks | 8332 (9016) |
  | no fields, editing on, 4 networks | 6264 |
  | 6 fields, editing off, 4 networks | 7376 |
  | the UNO R4 WiFi's: no fields, editing on, 2 networks | 5816 (6416) |

  It holds the candidates, the list buffers (one or two `owlink_store_data_t`, 956 bytes each at
  4 networks), with fields the stored values (482) and the try's (384), the one request buffer
  (1832 bytes with 6 fields, 680 without), Improv's input and reply queue, the scan list and the
  DNS/DHCP buffers. The store adds its record buffer ([storage.md](storage.md#how-many-networks)).
  The RP2040/RP2350 UART driver adds its rings (1.5 KB).
- Code at `-Os` on a Cortex-M0+: the handler about 15.6 KB, the pages 10.9 KB (most of it the
  page text), Improv 0.7 KB, DHCP 0.9 KB, the ring 0.2 KB; plus the platform's port and interface.
- Nothing blocks but the store's writes (a flash erase and write): on a Pico W a save from the
  page about 45 ms, **Forget all** about 70 ms (both slots erased). Then the platforms' bounded
  exceptions above (ESP32 `softAP()`, the UNO R4's round trips and serial writes, MicroPython's
  station reset on rp2, and its blocking scan with `scan=True`).

## Security

- An open access point sends the network's password over the air in clear, and HTTP has no TLS:
  set `ap_password`, and open a session only when needed. `cant_connect_ms` requires both an
  `ap_password` (with the page on) and a `timeout_ms`.
- The servers listen only on the access point, and only during a session; nothing is served on
  the home network.
- Anyone on the setup network can forget the saved networks, reorder them or change the
  [fields](#fields)' values, as anyone there can add a network: `ap_password` protects the page.
  A `PASSWORD` field's value is never written back to the page.
- The logo is written as given: it is the application's markup, never a user's.
- Improv needs a cable to the chosen serial port.

## Field notes

- **A router may ignore a board that just reset.** When a board disappears mid-connection (a
  reset, a flash), some routers ignore its authentication for about 10 s, longer after many
  attempts. The manager's backoff gets through; within a try, the [retries](#sessions-and-tries)
  are spaced by the same backoff for that reason.
- **The Windows Wi-Fi list lags.** Windows keeps listing an access point for 1 to 2 minutes after
  it stops; a phone's list shows the truth sooner.
- **Phones' captive checks differ:** an Android phone may ask `connectivitycheck.gstatic.com`,
  or, on some makers' builds, `captive.apple.com`; an iPhone `captive.apple.com`. Every such
  request gets the 302 to the page. Each reload of the status page also asks for the page's
  icon, answered 404.
- **A cyw43 board's first joins after boot** often fail with `ASSOC_FAILED`; the retries cover
  them.
- **Phones may not follow a channel change.** When an ESP32's access point moved from channel 1
  to the router's channel 3 as the station joined, a phone stayed associated but got nothing
  through for the rest of the session, and the page froze; started on channel 3, the same phone
  saw the result. Hence [the channel choice](#sessions-and-tries).
- **A 40 MHz router's channel:** a Pico W next to a router at 40 MHz (control channel 4) saw its
  access point start on channel 6, the centre the driver reports, and move to 4 at the join. The
  C ports now read the control channel, and keep the last connection's; MicroPython can't read
  it (see [MicroPython](#micropython)).
- **A browser's spare connections:** phones' browsers open a connection ahead of the next tap and
  send nothing on it. Answered 400 after 10 s, that answer was read as the tap's: a first tap of
  **Forget** or **Down** showed "Bad request". Such a connection is now closed unanswered.
- **The Pico W stalls the phone at the join** for up to about 30 s on some joins
  ([Pico SDK](#pico-sdk)); the 60 s linger in the examples covers it.

## MicroPython

`micropython/owlink_prov.py` is the twin: the same states, tries, saves, events, Improv and pages
(byte for byte with the C, with 6 fields, editing on and the store's 4 networks), over the
access point `ap` and non-blocking sockets with `select.poll()`.

```python
import network
import owlink, owlink_prov, owlink_store

store = owlink_store.Store(owlink_store.FileBackend())
data = store.data                    # None when nothing is saved
sta = network.WLAN(network.STA_IF)
sta.active(True)
link = owlink.link_for(sta)
wifi = None
if data is not None:
    wifi = owlink.OWLink(link, networks=data.networks, **(data.config or APP_CONFIG))
    wifi.start()
prov = owlink_prov.Prov(link, wifi=wifi, networks=data.networks if data else None,
                        config=APP_CONFIG, ready=lambda w: w.set_event_cb(on_wifi),
                        store=store, ap_password="owlink-setup", cant_connect_ms=60000,
                        timeout_ms=600000, sta=sta)
if wifi is None:
    prov.start()
while True:
    if prov.wifi is not None:
        prov.wifi.poll()
    prov.poll()
```

- **`Prov(link, wifi=None, config=None, ready=None, store=None, networks=None, ...)`** takes the
  C configuration as keywords (`ap_ssid`, `ap_password`, `ap_channel`, `web`, `improv`,
  `cant_connect_ms`, `timeout_ms`, `try_timeout_ms`, `ap_linger_ms`, `poll_period_ms`,
  `start_on_give_back`, `device_name`, `firmware_name`, `firmware_version`, `url`, `chip`), plus
  `ap`, `sta`, `serial` (a `machine.UART`; None: stdin/stdout), `trace`, `platform` (None:
  `sys.platform`), `reset_sta_after_ap` (None: true on the cyw43 path), `http_port` and
  `dns_port`, `kbd_intr`, and the modules and clock the tests inject (`socket_mod`, `select_mod`,
  `now_ms`, `ticks_diff`). With `wifi` None the first try builds the `OWLink` from `link`, the
  candidate and `config`, exposes it as `prov.wifi` and calls `ready(wifi)` once.
- **The page's keywords:** `fields` (a list of dicts with the C's keys: `key`, `label`, `type`
  (`owlink_prov.FIELD_TEXT` ...), `max_len`, `required`, `placeholder`), `check` (called with
  the values in field order; returns None to accept, or `(message, index)`), `page_title`,
  `accent`, `accent_dark`, `logo_svg` and `strings` ([texts](#texts)).
- **`poll()`, `start()`, `stop()`, `improv_input(data)`, `set_event_cb(fn)`, `status()`** (a
  dict), **`value(key)`** (a field's stored value), and `close()`, which stops the access point
  and gives Ctrl-C back. `EVENT_VALUES` and `EVENT_NETWORKS` carry `ev.result`.
- **Improv on the REPL's port** turns Ctrl-C off (`micropython.kbd_intr(-1)`, since 0x03 is
  Ctrl-C) until `close()`: save the example as `main.py` and reset the board to run it.
- **`ap_with_sta`** (None: True on the Pico W and Pico 2 W, False on the ESP32): True keeps the
  access point up while the station joins, as the C ports do, so the page shows the result. It
  then holds lwIP's default route: the station reaches only its own subnet until the session
  ends, so the manager's internet probe may fail meanwhile. At the session's end
  the access point stops and the station is reset (`sta.deinit()`, then `active(True)`) so its
  netif is lwIP's default again; that reloads the chip's firmware inside `poll()`, a bounded
  exception, and the manager joins again (a few seconds). False stops the access point for each
  try (the final page). The ESP32 stays False: the C ESP32 ports run their access point at
  20 MHz because a router ignored the station at 40 MHz, and MicroPython's ESP32 `WLAN` has no
  bandwidth setting; True there is untested.
- **`scan`** (False by default): True runs MicroPython's blocking `WLAN.scan()` (about 0.7 s on
  a Pico W, inside `poll()`) at a session's start, on **Scan again** and for Improv's 0x04, and
  fills the page's list as the C does (the same 16-entry buffer, strongest first). False: no
  scan, and the person types the name. The connections' clocks skip the scan's time.
- **The channel** (`ap_with_sta` True, `ap_channel` 0): the station's channel at its last
  connection this boot, else with `scan=True` the scan's rule. MicroPython can't read a 40 MHz
  router's control channel (its `scan()` gives the centre channel), so before the board's first
  connection, next to such a router, or with the scan off, the access point moves at the join:
  set `ap_channel` to the router's channel, or the router to 20 MHz. The example lingers 60 s.
- **The platform** comes from the access point's driver: `CYW43` is the Pico W and Pico 2 W path,
  `WLAN` with `sys.platform` "esp32" the ESP32 path; anything else raises `ValueError`.
- **Compile the modules first.** A Pico W can't compile `owlink.py` and `owlink_prov.py` in its
  heap (`MemoryError`): run `mpy-cross owlink.py` (and the same for `owlink_store.py` and
  `owlink_prov.py`) and copy the `.mpy` files. On the Pico W and Pico 2 W, use MicroPython 1.25
  or later.
- **An ESP32 needs PSRAM** (or the modules frozen into the firmware): loading them takes
  ESP-IDF's free RAM from about 93 KB to 35 KB, and the access point then fails on some boots with
  `OSError('WiFi Out of Memory')`.

## Building it in

- **The root CMake project** (the host tests, `add_subdirectory()`) builds two libraries:
  `owlink_core` (the manager and the sources no [switch](#the-switches) changes: Improv, DHCP,
  the ring) and `owlink` (that, plus the store, `owlink_prov.c` and `owlink_web.c`, with the
  switches). Applications link `owlink`.
- **Pico SDK:** link `owlink_prov_pico` (`ports/pico_w/CMakeLists.txt`): it adds the handler, the
  store, the lwIP interface, the port and the UART driver, with `OWLINK_PROV_PICO`,
  `OWLINK_PROV_LWIP` and `OWLINK_PROV_UART_RP2`.
- **ESP-IDF:** the `owlink` component builds the handler, the port and the sockets interface
  (`esp_driver_uart` and `esp_driver_usb_serial_jtag` in its `PRIV_REQUIRES`).
- **Arduino:** the IDE compiles `src/` whole; each platform file compiles to nothing on the
  others (the sockets interface to an `owlink_prov_sockets_init()` that returns
  `OWLINK_ERR_UNSUPPORTED`).
- Every file includes by its path from `src/`
  (`"extensions/provisioning/owlink_prov.h"`), so a build needs only `src/` on its include path.
