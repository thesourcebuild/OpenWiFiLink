# OpenWiFiLink: Embedded Wi-Fi connection manager

One state machine owns the station's Wi-Fi connection: it joins, backs off with jitter after
a failure, waits for the driver's own recovery, and restarts the radio after repeated
failures that a restart can help with. It never reboots the board. Nothing else in the
firmware reconnects, so there is one owner.

With a list of networks it moves to the next one when a join fails. When the application's
own check sees no traffic on a link that still reports connected, it rejoins, and a hung
driver that keeps "connecting" still reaches the radio restart. The network can be changed
while it runs.

- **Core:** `src/owlink.{h,c}`, plain C99 with static memory (MISRA C:2012 rules 15.5
  and 17.2: one `return` per function, no recursion). Runs from a bare-metal superloop or
  an RTOS task.
- **Port rules:** `src/owlink_map.{h,c}`, the platforms' codes and the ports' rules
  as pure functions.
- **Status lines:** `src/owlink_status.{h,c}`, the status as text lines for a
  console, a log or a CLI command.
- **Ports:** `ports/pico_w` (Pico SDK), `ports/esp_idf` (ESP-IDF), and the Arduino port in
  `src/` (the Arduino ESP32 core, arduino-pico and the UNO R4 WiFi).
- **MicroPython twin:** `micropython/owlink.py`, for the cyw43 (Pico W, Pico 2 W) and
  ESP32 drivers: the same states, transitions, reasons, backoff, escalation and status lines.
- **Tests:** `tests/test_owlink.c` and `tests/test_owlink.py` implement every
  row of [SCENARIOS.md](SCENARIOS.md).

It keeps the connection; it doesn't provision. The SSID and password come from the
application, and `owlink_set_network()` hands it new ones at runtime (after provisioning,
or from a CLI command).

In the code it is `owlink` (OpenWiFiLink): the files, the functions and the types start
with `owlink_`, the macros and constants with `OWLINK_`, and the MicroPython class is
`owlink.OWLink`.

## Getting it

| Platform | How |
|---|---|
| Pico SDK | `add_subdirectory(<OpenWiFiLink>/ports/pico_w owlink)` after `pico_sdk_init()`, then link `owlink_pico_w` and a `pico_cyw43_arch_lwip_*` library (`_threadsafe_background` bare metal, `_sys_freertos` under FreeRTOS). Under FreeRTOS also `add_subdirectory(<OpenWiFiLink>/lib/OpenRTOSAL rtosal)` and link `rtosal_freertos`: the lock and the wake |
| ESP-IDF | `set(EXTRA_COMPONENT_DIRS <OpenWiFiLink>/ports/esp_idf/owlink)` before `project()`, then add `owlink` to `main`'s `REQUIRES`. For the lock and the wake also `<OpenWiFiLink>/lib/OpenRTOSAL` in `EXTRA_COMPONENT_DIRS` and `OpenRTOSAL` in `REQUIRES` |
| Arduino | the repository is an Arduino library (see **Arduino IDE** below), then `#include <owlink_arduino.h>` |
| MicroPython | copy `micropython/owlink.py` to the board |
| CMake, a port of your own | `add_subdirectory(<OpenWiFiLink>)`, then link `OpenWiFiLink::owlink` (the core, the port rules and the status lines; no tests). Under an RTOS also OpenRTOSAL's adapter: `OpenRTOSAL::<name>` ([Locks and waking](#locks-and-waking-rtos)) |

As a git submodule: `git submodule add https://github.com/thesourcebuild/OpenWiFiLink.git`.
OpenWiFiLink has two submodules of its own, needed only under an RTOS:
[OpenRTOSAL](https://github.com/thesourcebuild/OpenRTOSAL) (`lib/OpenRTOSAL`, the lock and
the wake: the ESP-IDF example, the Pico FreeRTOS example and the threaded test) and
Raspberry Pi's FreeRTOS kernel (`lib/FreeRTOS-Kernel`, the Pico FreeRTOS example). The
library, the ports and the bare-metal examples need neither: `git submodule update --init
lib/OpenRTOSAL` (and `lib/FreeRTOS-Kernel` for the Pico FreeRTOS example) when you do.

### Arduino IDE

1. Install the board's core: Arduino ESP32 core 3.0 or later, arduino-pico (Pico W /
   Pico 2 W) or Arduino UNO R4 Boards (UNO R4 WiFi).
2. Put the repository in your Arduino `libraries` folder as `OpenWiFiLink`, with
   `git clone https://github.com/thesourcebuild/OpenWiFiLink.git` there or
   **Sketch → Include Library → Add .ZIP Library**. The IDE builds only `src/`, so the
   other folders don't get in the way.

   | OS | Folder |
   |---|---|
   | Windows | `Documents\Arduino\libraries\OpenWiFiLink\` |
   | macOS | `~/Documents/Arduino/libraries/OpenWiFiLink/` |
   | Linux | `~/Arduino/libraries/OpenWiFiLink/` |

3. Open **File → Examples → OpenWiFiLink → arduino → basic** and set `WIFI_SSID` and
   `WIFI_PASSWORD`.
4. Select the board and port, upload, and open the Serial Monitor at 115200 baud.

## Examples

Each one joins your network, logs every event (`WIFI FAILED reason=AUTH_FAILED code=202
retry_ms=1430 ssid=MyNetwork`), and prints the status lines every 30 s.

| Example | Board | Build |
|---|---|---|
| [examples/arduino/basic](examples/arduino/basic) | ESP32, Pico W / Pico 2 W, UNO R4 WiFi | Arduino IDE: **File → Examples → OpenWiFiLink → arduino → basic**; set `WIFI_SSID` and `WIFI_PASSWORD` in the sketch |
| [examples/pico/basic](examples/pico/basic) | Pico W (`pico_w`), Pico 2 W (`-DPICO_BOARD=pico2_w`), bare metal | in its folder `cmake -B build -G Ninja`, then `cmake --build build`, and copy `build/owlink_basic.uf2` to the board; or from the root, preset `pico-w` / `pico2-w` |
| [examples/pico/freertos](examples/pico/freertos) | Pico W, Pico 2 W, under FreeRTOS | as `basic`, after `git submodule update --init lib/FreeRTOS-Kernel lib/OpenRTOSAL` (the kernel and the lock and wake adapters; see **Building from the repository root**), giving `owlink_freertos.uf2`; or from the root, preset `pico-w-freertos` / `pico2-w-freertos` |
| [examples/esp-idf/basic](examples/esp-idf/basic) | ESP-IDF targets with WiFi | after `git submodule update --init lib/OpenRTOSAL`, in its folder `idf.py set-target <target>`, then `idf.py build flash monitor`; or from the root, preset `esp-idf` |
| [examples/micropython/asyncio_basic.py](examples/micropython/asyncio_basic.py) | MicroPython on Pico W / Pico 2 W, ESP32 | copy it with `micropython/owlink.py` and your `wifi_credentials.py` to the board; it also checks traffic with an HTTP `HEAD` to a LAN server |

The Pico SDK and ESP-IDF examples take the network from `wifi_credentials.h`: copy
`wifi_credentials.example.h` to `wifi_credentials.h` next to it and set your network there.
git ignores that file; without it the build stops with an `#error` saying so. The
MicroPython example does the same with `wifi_credentials.example.py` and
`wifi_credentials.py`.

## Building from the repository root

`CMakePresets.json` names each build, so `cmake --preset`, `idf.py --preset`, CMake Tools
and the ESP-IDF and Pico VS Code extensions build from the repository's own folder. The
example folders still build on their own as well.

| Preset | Builds | Output |
|---|---|---|
| `desktop` | the `owlink` library and the tests, with the host's compiler (MSVC `/W4 /WX`; GCC or Clang with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion` and more, as errors) | `build/desktop-<host>/` |
| `sanitize` | as `desktop`, with ASan and UBSan (GCC or Clang: Linux, macOS, WSL) | `build/sanitize/` |
| `pico-w`, `pico2-w` | `examples/pico/basic` | `build/pico-w/examples/pico/basic/owlink_basic.uf2` |
| `pico-w-freertos`, `pico2-w-freertos` | `examples/pico/freertos` | `build/pico-w-freertos/examples/pico/freertos/owlink_freertos.uf2` |
| `esp-idf` | `examples/esp-idf/basic` | `build/esp-idf/owlink_basic.bin` |

The library and its tests (on Linux, macOS or WSL, `sanitize` runs them under the
sanitizers):

```sh
cmake --preset desktop
cmake --build --preset desktop
ctest --preset desktop
```

The Pico W / Pico 2 W. Ninja must be on the PATH: the Pico extension puts its own only in
the terminals of a folder it configured, so otherwise add
`-DCMAKE_MAKE_PROGRAM=<path to ninja>` to the first command. The presets take the Pico SDK
of `PICO_SDK_PATH`, or else the SDK, toolchain and picotool the Raspberry Pi Pico VS Code
extension installs (`cmake/pico_vscode.cmake`; keep its versions equal to the extension's
block in both Pico examples' `CMakeLists.txt`).

```sh
cmake --preset pico-w
cmake --build --preset pico-w
```

Under FreeRTOS the Pico SDK has the integration but not the kernel. OpenWiFiLink pins
Raspberry Pi's kernel, the version it is tested with, as the shallow submodule
`lib/FreeRTOS-Kernel`: fetch it once. `FREERTOS_KERNEL_PATH` (`-D` or the environment)
names another kernel instead.

```sh
git submodule update --init lib/FreeRTOS-Kernel lib/OpenRTOSAL
cmake --preset pico-w-freertos
cmake --build --preset pico-w-freertos
```

ESP-IDF, in ESP-IDF's environment (a terminal that ran its export script, or the ESP-IDF
extension). A plain `idf.py build` at the root picks the same preset, the first one.

```sh
git submodule update --init lib/OpenRTOSAL
idf.py --preset esp-idf set-target esp32
idf.py --preset esp-idf build flash monitor
```

`OWLINK_RTOSAL_DIR` (`-D`) names another copy of OpenRTOSAL; under ESP-IDF its folder must be
named `OpenRTOSAL`, since ESP-IDF names the component after it.

In VS Code, open the repository's folder: CMake Tools offers these presets. A project that
adds OpenWiFiLink with `add_subdirectory()` gets only the library, and an ESP-IDF project
that holds the repository in its `components/` still uses `ports/esp_idf/owlink` alone.
Presets of one machine go in `CMakeUserPresets.json`, which git ignores.

## States

| State | Meaning |
|---|---|
| `IDLE` | not started |
| `STARTING` | waiting for the interface to come up (at start, and after a radio restart) |
| `JOINING` | association, authentication and DHCP |
| `CONNECTED` | joined with an address |
| `RECOVERING` | link interrupted; the driver rejoins or renews the address by itself |
| `BACKOFF` | waiting before the next attempt |

The reason (why a state was left) is kept apart from the state, with the platform's raw
code: `AUTH_FAILED` (a wrong password or a weak signal), `AP_NOT_FOUND`, `ASSOC_FAILED`,
`CONNECT_FAILED` (unclassified), `DHCP_TIMEOUT`, `JOIN_TIMEOUT`, `LINK_LOST`, `IP_LOST`,
`RECOVERY_TIMEOUT`, `DRIVER_ERROR`, `NO_TRAFFIC` (the application's check saw no traffic).

## Transitions

The link is read once per due `owlink_poll()`. Rows are checked top to bottom; the
first match wins; an input not listed keeps the state. Each transition raises one event
(`owlink_event_t`, see **Events** under Using it). A transition out of `CONNECTED`
raises `DISCONNECTED` first, then its own event. The requests come first: stop, start, a
change of networks; a change is carried out in the commit of `STOPPED`, `STARTED` or
`NETWORK_CHANGED` (the latest request, also one made during that poll's `leave()`; one
made after the commit, also from that transition's callbacks, waits for the next due poll).

| State | Input | Next state, and the port call | Event | Reason |
|---|---|---|---|---|
| any but `IDLE` | stop requested | `IDLE`, `leave()` (a pending change of networks made) | `STOPPED` | — |
| `IDLE` | start requested | `STARTING` (a pending change of networks made) | `STARTED` | — |
| `IDLE` | change of networks requested | `IDLE` (the change made) | — | — |
| any but `IDLE` | change of networks requested | `STARTING`, `leave()` (the change made) | `NETWORK_CHANGED` | — |
| `STARTING` | `LEAVING`, less than `leave_timeout_ms` in the state | (stays: the join waits) | — | — |
| `STARTING` | not `OFF` | `JOINING`, `join()` | `JOINING` | — |
| `STARTING` | `start_timeout_ms` over | `BACKOFF` | `FAILED` | `DRIVER_ERROR` |
| `JOINING` | `join()` returned false | `BACKOFF`, `leave()` | `FAILED` | `DRIVER_ERROR` |
| `JOINING` | `UP` | `CONNECTED` | `CONNECTED` | — |
| `JOINING` | `FAILED` | `BACKOFF`, `leave()` | `FAILED` | the port's reason; `LINK_LOST` becomes `CONNECT_FAILED` |
| `JOINING` | `join_timeout_ms` over | `BACKOFF`, `leave()` | `FAILED` | `DHCP_TIMEOUT` if `NO_IP`; else the reason a `JOINING` reading carries (a failure the platform still shows, MicroPython ESP32); else `JOIN_TIMEOUT` |
| `CONNECTED` | traffic reported OK for this connection | (taken before the link is read; after a `NO_TRAFFIC` failure the escalation count starts over) | — | — |
| `CONNECTED` | `JOINING` / `NO_IP` | `RECOVERING` | `LINK_INTERRUPTED` | `LINK_LOST` / `IP_LOST` (a disconnect, not a failure) |
| `CONNECTED`, `RECOVERING` | `DOWN` | `BACKOFF`, `leave()` | `FAILED` | `LINK_LOST` |
| `CONNECTED`, `RECOVERING` | `FAILED` | `BACKOFF`, `leave()` | `FAILED` | the port's reason |
| `JOINING`, `CONNECTED`, `RECOVERING` | `OFF` | `BACKOFF` | `FAILED` | `DRIVER_ERROR` |
| `CONNECTED` | `UP`, no traffic reported for this connection | `BACKOFF`, `leave()` | `FAILED` | `NO_TRAFFIC` |
| `RECOVERING` | `UP` | `CONNECTED` | `CONNECTED` | — |
| `RECOVERING` | `recovery_timeout_ms` over | `BACKOFF`, `leave()` | `FAILED` | `RECOVERY_TIMEOUT` |
| `BACKOFF` | delay over, restart due | `STARTING`, `radio_restart()` | `RADIO_RESTARTED` | — |
| `BACKOFF` | delay over, `OFF` | `STARTING` | `INTERFACE_OFF` | — |
| `BACKOFF` | delay over, `LEAVING`, less than `leave_timeout_ms` since | (stays: the join waits) | — | — |
| `BACKOFF` | delay over | `JOINING`, `join()` | `JOINING` | — |

`LEAVING` is a port's reading while its `leave()` of an association hasn't finished (the
driver hasn't handled the disassociation, whose late event would end a join started now).
The manager holds the next join while it lasts, up to `leave_timeout_ms` (300), polling: it
never blocks, and `poll()` keeps returning a wait above 0. Where no join is due (`JOINING`,
`CONNECTED`, `RECOVERING`) it is read as `DOWN`.

Every entry to `BACKOFF` is a failure. Every failure with the interface up calls `leave()`,
so no driver keeps joining by itself during the backoff; the two with the interface off
(the `STARTING` timeout, and `OFF` itself) have nothing to leave. The `DOWN` that follows
our own `leave()` or radio restart lands in `BACKOFF`, `STARTING` or `IDLE`, which don't
read it as a failure.

**Networks:** a `FAILED` from `JOINING` and a `NO_TRAFFIC` failure move to the next network
of the list (round robin); any other failure after a connection (`LINK_LOST`,
`RECOVERY_TIMEOUT`, a `FAILED` reading) retries the same network first. `stop()` returns to
the first network, and so does a change of networks.

**Backoff:** `nominal = min(backoff_max_ms, backoff_base_ms << n)`, the delay drawn
uniformly from `nominal ± jitter_pct %`: 1, 2, 4, 8, 16, 30, 30 s… with ±50 % by default.
`n` resets once connected, on `stop()` and on a change of networks.

**Escalation:** `JOIN_TIMEOUT`, `ASSOC_FAILED`, `DHCP_TIMEOUT`, `RECOVERY_TIMEOUT`,
`DRIVER_ERROR` and `NO_TRAFFIC` count towards `restart_after_failures`; on reaching it,
after the backoff, the manager calls `radio_restart()`. `AUTH_FAILED`, `AP_NOT_FOUND` and
`CONNECT_FAILED` never restart anything and leave the count as it is. The count resets once
connected, after each restart, on `stop()` and on a change of networks: at most one restart
per `restart_after_failures` restartable failures, all of them since the last connection,
restart or start. The count spans the networks of a list. After a `NO_TRAFFIC` failure a
connection is unproven: connecting no longer resets the count (a hung driver "connects" on
every rejoin) until the application reports traffic OK for a connection; the backoff still
resets.

## Using it

```c
static owlink_t wifi;
owlink_port_t port;

owlink_pico_w_port(&port);                               /* 1. the port */
owlink_init(&wifi, &port, NULL, SSID, PASSWORD);         /* NULL: the default config */
owlink_set_event_cb(&wifi, on_wifi_event, NULL);         /* optional: log, notify */
cyw43_arch_enable_sta_mode();                            /* 2. the boot bring-up */
owlink_start(&wifi);
for (;;)
{
  uint32_t wait_ms = owlink_poll(&wifi);                 /* 3. bare metal: every pass */
  /* RTOS: rtosal_<rtos>_wait(wait_ms), owlink_wake() when woken (see Locks and waking) */
}

static void on_wifi_event(void *user, const owlink_event_t *ev)
{
  switch (ev->id)
  {
  case OWLINK_EVENT_CONNECTED:              /* online: start servers, publish */
    break;
  case OWLINK_EVENT_DISCONNECTED:           /* offline: stop publishing; ev->reason says why */
    break;
  case OWLINK_EVENT_FAILED:                 /* ev->reason, ev->raw, ev->retry_ms */
    break;
  case OWLINK_EVENT_RADIO_RESTARTED:        /* undo what the restart reset */
    break;
  default:                                  /* log only */
    break;
  }
}
```

- **Bring-up:** the application brings the interface up once at boot, after the port is
  initialised (an event-driven port registers its handlers there) and before
  `owlink_start()`. After an escalation the port does it in `radio_restart()`.
- **`poll()`** returns the time until it next needs to run: at most `poll_period_ms`, less
  when a timer ends sooner. It never waits, and the core does all the timing on its own
  clock. It limits its own rate: an early call only reads the clock and returns the
  remaining time, so a superloop can call it on every pass. After `owlink_wake()` (safe from
  any task) the next call runs at once: an RTOS task that blocks until the returned time
  calls it when the port's wake hook wakes it early on a Wi-Fi event (see
  [Locks and waking](#locks-and-waking-rtos)).
- **Requests:** `start()` / `stop()` only set one field under the lock (the application's,
  see [Locks and waking](#locks-and-waking-rtos); none on bare metal; the last call wins);
  the next due `poll()` carries it out. Safe from any task and from the callback. So are
  `owlink_set_network()` / `owlink_set_networks()` and the traffic reports (below), also from
  a port call; on bare metal, call them from the superloop, not an interrupt.
- **Events:** `cb(user, const owlink_event_t *ev)`, one per transition (the
  table's Event column), and the application does `switch (ev->id)`:
  - `STARTED`: `start()` carried out; waiting for the interface.
  - `JOINING`: a join attempt started.
  - `CONNECTED`: joined with an address. Every other event means not connected.
  - `LINK_INTERRUPTED`: the link (`LINK_LOST`) or the address (`IP_LOST`) went; the driver
    recovers by itself.
  - `FAILED`: a failure, with `reason`, `raw` (the platform's code) and `retry_ms` (the
    backoff before the next attempt).
  - `RADIO_RESTARTED`: repeated failures restarted the radio (already done when the event
    comes).
  - `INTERFACE_OFF`: the backoff ended with the interface off; waiting for it.
  - `STOPPED`: `stop()` carried out.
  - `DISCONNECTED`: left `CONNECTED`, the "went offline" edge. It comes just before the
    transition's own event (`LINK_INTERRUPTED`, `FAILED`, `STOPPED` or `NETWORK_CHANGED`),
    with its `reason` and `raw`; a `RECOVERING` that then fails raises none, as the link was
    already down.
  - `NETWORK_CHANGED`: a change of networks carried out while running; joining the new
    first network.

  Every event names its network in `ssid`, never NULL: `STARTED` and `NETWORK_CHANGED` the
  network they join first, every other event the network the manager was on when the
  transition began (`FAILED` the one that failed, `STOPPED` and a `DISCONNECTED` the one it
  left). It is a copy, valid only during the callback. `CONNECTED` carries the connection's
  number in `connection`, for the traffic reports. The other fields an event doesn't use
  (`reason`, `raw`, `retry_ms`, `connection`) are `NONE` / 0; `owlink_event_name()` gives
  its name for logs. The callback runs inside `poll()`, with the lock released, after the
  transition's port call, in the task that calls `poll()`. So it only logs, sets state or
  calls thread-safe functions; it never drives something another task owns (a CLI session,
  a socket). Code in another task that must react to a radio restart watches
  `status.counters.radio_restarts`, which works across tasks.
- **Status:** `owlink_get_status()` copies the state, time in state, last failure
  (reason, raw code, age), counters and next retry under the lock, with the network: `ssid`
  (a copy of the network in use or tried next), its index `network` (from 0) and
  `network_count`, `failure_ssid` (the latest failure's network, "" when unknown after a
  change of networks), `network_change_pending` and `connection` (the latest connection's
  number). `owlink_get_info()` asks the port for the address, RSSI and channel, live: across
  a change of networks they can belong to the other one.
- **Status lines:** `owlink_status_lines(&wifi, emit, ctx)` passes the status to
  `emit(ctx, line)` one line at a time, without line endings (the password never appears):

  ```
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

  RSSI and Channel follow IP where the port reports them, Hint comes with a failure the
  user can act on (`owlink_reason_hint()`), Next retry only in `BACKOFF`. With several
  networks the SSID line gives the place in the list (`SSID        : Office (2 of 3)`), a
  `Lock        : n failures` line follows Restarts when the polling task's lock failed
  (`counters.lock_failures`), and a status that couldn't be read (the lock failed) prints one
  line, `Status      : unavailable (lock)`. With several networks
  the failure line the network that failed (`Last failure: AUTH_FAILED (code 202) on Home,
  3 s ago`), when it is known. It formats with `snprintf()` into a 128-byte buffer on the
  stack (the status itself takes about 200 bytes), in its own file: a firmware that doesn't
  call it doesn't link it. In MicroPython, `status_lines(wifi)` returns the same lines.
- **Clock:** the manager keeps its own 64-bit millisecond clock, adding up the differences
  between `now_ms()` readings, so time in state and failure age run on past the 2^32 wrap
  of `now_ms()` (49.7 days). The timers use the same clock.

**Configuration** (`owlink_config_defaults()` fills these; NULL gives the same):
`poll_period_ms` 50, `start_timeout_ms` 5000, `join_timeout_ms` 20000,
`recovery_timeout_ms` 20000, `backoff_base_ms` 1000, `backoff_max_ms` 30000, `jitter_pct`
50, `restart_after_failures` 5 (0 = never), `leave_timeout_ms` 300 (0 = no wait). `init()`
rejects a zero period, timeout or
base, a base above the maximum, and a jitter above 100 %. It also rejects an SSID of 0 or
more than 32 bytes and a password of more than 64 (`OWLINK_SSID_MAX_LEN`,
`OWLINK_PASSWORD_MAX_LEN`): drivers copy them into fixed fields, the cyw43 driver without
checking the SSID's length. A NULL password is an open network, the spelling every port
understands; an empty string is passed to the driver as it is (the Pico SDK then joins with
WPA2 and an empty key, which fails).

### Checking traffic

A link can report connected and carry no traffic: a hung driver, or an access point that
lost its own link. Only the application's traffic shows it, so the application checks and
reports; the manager rejoins and, after repeated failures, restarts the radio.

```c
/* In the application's own task, every 30 s or so, while connected: */
owlink_status_t st;
owlink_get_status(&wifi, &st);
uint32_t connection = st.connection;           /* taken when the probe starts; 0: not connected */
bool ok = probe_gateway(5000);                 /* a request and its reply, 5 s at most */
bool recorded = ok ? owlink_report_traffic_ok(&wifi, connection)
                   : owlink_report_no_traffic(&wifi, connection);
if (!recorded) { /* not connected, or a new connection since: probe the current one */ }
```

- A report is recorded only while `CONNECTED` and only for the current connection: a probe
  that spans a reconnect, even to the same network, changes nothing (the call returns
  false; probe again with the new number, from the status or the `CONNECTED` event). True
  means recorded: queued for the next due `poll()`, which applies an OK right after it reads
  the link (a report made during that read counts). The status shows `connection` 0 outside
  `CONNECTED`; the numbers keep counting across `stop()` and changes of networks.
- Make the check a request and its reply (an HTTP `HEAD`, a DNS query), with a timeout: a
  socket that becomes writable doesn't prove traffic, as a failed connect can be writable.
- No traffic: at the next due `poll()`, `leave()`, `DISCONNECTED` and `FAILED NO_TRAFFIC`,
  the backoff and a rejoin (of the next network, with a list). It counts towards the radio
  restart, and connections after it don't reset that count until traffic is reported OK:
  report OK when a probe passes after a failed one. The last report wins.
- Probe something a rejoin can fix: the gateway, or a host on the LAN. An internet host
  makes an internet outage leave Wi-Fi at every probe, cutting the LAN traffic off, and
  restart the radio every five reports.
- Keep the probe's timeout well below the link's recovery cycle. A link that drops into
  `RECOVERING` during every probe makes every report stale; those drops show only as
  `LINK_INTERRUPTED` and in `disconnects`.

### Several networks

```c
static const owlink_network_t networks[] = {{"Home", "home-pass"}, {"Phone", "phone-pass"}};
owlink_init_networks(&wifi, &port, NULL, networks, 2U);
```

The list is kept as a pointer, like `owlink_init()`'s strings: it, its entries and their
strings stay as they are while the manager uses them (static data). It holds 1 to 255
networks (`OWLINK_NETWORKS_MAX`; the count is a `size_t`, checked before it is narrowed). It
starts with the first network; how it moves on is under **Networks** above. A manager must
not be copied while it runs.

### Changing the network

`owlink_set_network(&wifi, ssid, password)` (or `owlink_set_networks()` with a list) records
a change; the next due `poll()` carries it out. Running: `leave()`, `DISCONNECTED` (when it
was connected), `NETWORK_CHANGED` and `STARTING` on the new network; the backoff and the
escalation start over, the counters stay. In `IDLE` the change is made with no event, and a
`stop()` or `start()` requested with it is carried out first. A request counts when that
poll's requests branch commits (also one made during that branch's `leave()`); one made
from any other port call (`join()`, `link_status()`) or a callback waits for the next due
poll. An invalid network returns false and changes nothing (an earlier pending change
stays).

The strings are kept as pointers. Storage that the current or a pending configuration still
references stays borrowed and must stay as it is. Once `owlink_get_status()` shows
`network_change_pending` false after the latest change, the manager references only that
change's storage: what it doesn't share may be reused. With several writers, the
application keeps track of which request's storage is still in use. The events and the
status never point into the application's strings (they copy them).

### MicroPython

```python
import asyncio, network, owlink

wlan = network.WLAN(network.STA_IF)
wlan.active(True)                                  # the boot bring-up, before link_for()
wifi = owlink.OWLink(owlink.link_for(wlan), networks=[("Home", "home-pass"),
                                                      ("Phone", "phone-pass")])
wifi.set_event_cb(lambda ev: print(owlink.EVENT_NAMES[ev.id], ev.ssid))
wifi.start()
asyncio.create_task(owlink.run(wifi))              # the only poller from here on
```

- The same API: `OWLink(link, ssid, password, ..., networks=None)` (either `ssid` and
  `password` or `networks`, a list of `(ssid, password)` pairs, copied), `set_network()`,
  `set_networks()`, `report_no_traffic(connection)`, `report_traffic_ok(connection)`,
  `wake()`,
  `status()`, `status_lines()`. SSIDs and passwords are `str` (lengths in UTF-8 bytes);
  anything invalid raises `ValueError`. `wifi.ssid` is read-only. The `networks` list holds
  1 to 255 pairs.
- `run(wifi)` polls in an asyncio task, awaiting what each `poll()` returns. It doesn't call
  `start()` or `stop()` and can't interrupt a link call that blocks (a radio restart);
  cancelling the task stops the polling and leaves the link as it is. Without asyncio, call
  `poll()` from a loop and wait what it returns.
- MicroPython has no lock: call the requests and reports from the task that polls (or the
  same asyncio loop).
- The links follow the ports' rules and never wait. After a `leave()` of an association,
  `read()` returns `LINK_LEAVING` until the old association shows gone (`Cyw43Link`: until
  `status()` leaves 1, 2 and 3; `Esp32Link`: until it leaves `STAT_GOT_IP`), and the
  manager holds the join meanwhile, up to `leave_timeout_ms`. If the join comes first, the
  old link reads `JOINING` (not this join's) until it is gone, and a link that never goes
  ends in `JOIN_TIMEOUT` and is retried.
- MicroPython 1.24 or later is recommended. On the Pico W its `wlan.ipconfig()` shows
  whether DHCP has bound the address, which `Cyw43Link` uses after a switch of networks
  (`NO_IP` until bound, as the Pico W port). Before 1.24 a switch can show a stale
  `CONNECTED`, then either `IP_LOST` or a silent change of address; when the new network's
  DHCP never answers, the stale address stays.
- SSIDs and passwords can't hold a NUL (a C string can't), and `None` is the open network.

## Locks and waking (RTOS)

The core and the Wi-Fi ports know no RTOS. On bare metal, one superloop polls and nothing
else is needed. Under an RTOS:

- **The lock:** the application guards the manager with `owlink_set_lock(&wifi, fn, arg)`,
  after `owlink_init()` (which clears it) and before another task uses the manager.
  `owlink_set_lock()` tests the lock once, locking and unlocking it straight away, and keeps
  it only when both work: a NULL or broken mutex makes it return false at once instead of
  leaving the manager unprotected. **Call it from the task that will poll, once the kernel
  is running:** an RTOS only lets a running task wait on a mutex. Create the mutex wherever
  you like. On ThreadX, for one, the usual setup function `tx_application_define()` runs
  before any thread exists, so the test lock fails there (`TX_WAIT_ERROR`) and
  `owlink_set_lock()` returns false: create the mutex there, and call `owlink_set_lock()` at
  the start of the polling thread. `fn(arg, true)` takes the lock, waiting as long as it takes; `fn(arg, false)` gives it
  back; each returns true when done. The manager never nests it and never holds it across a
  port call or the event callback, so a plain mutex is enough; it is never taken from an
  interrupt.
- **The wake:** a port that sees Wi-Fi events calls a wake hook, `fn(arg)`, when something
  changed: `owlink_pico_w_set_wake()`, `owlink_esp_idf_set_wake()`. The hook signals the
  polling task (a task notification, a semaphore, a queue, an event group: the application
  chooses); it must return at once, never block and never take the manager's lock (so it
  isn't `owlink_wake()` itself). The woken task calls `owlink_wake()`, and its next
  `owlink_poll()` runs at once instead of waiting out the poll period. Without a hook, an
  event is seen at the next poll, at most `poll_period_ms` later.
- **A lock that fails** (the hook returns false) changes nothing the call needed it for:
  `owlink_set_network(s)` and the traffic reports return false; `owlink_set_event_cb()`,
  `owlink_start()`, `owlink_stop()` and `owlink_wake()` do nothing; `owlink_get_status()`
  gives a zeroed status (`network_count` 0, "not read"); `owlink_is_connected()` is false.
  In `owlink_poll()` each locked step skips only its own effect (the wake flag stays set, a
  traffic report stays queued, the requests wait for the next poll, which then waits a poll
  period), and a transition whose commit failed is kept and retried alone at the next due
  poll: no `join()`, `leave()` or `radio_restart()` is repeated and no failure's reason is
  lost. The polling task's failures are counted in `counters.lock_failures`. (A later
  version turns these into result codes.)

[OpenRTOSAL](https://github.com/thesourcebuild/OpenRTOSAL), the submodule `lib/OpenRTOSAL`,
has the adapters for six RTOSes: FreeRTOS, CMSIS-RTOS2, ThreadX, Zephyr, pthread and Win32.
Its lock and wake have the hooks' shapes (`bool (*)(void *, bool)`, `void (*)(void *)`), so
they pass in directly, and each has a wait for the polling task. With FreeRTOS on the Pico W:

```c
static rtosal_freertos_mutex_t mutex;          /* the lock, in your memory */
TaskHandle_t self = rtosal_freertos_wake_self();  /* this task: it waits below */

owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
owlink_set_lock(&wifi, rtosal_freertos_lock, rtosal_freertos_mutex_create_static(&mutex));
if (self != NULL)                              /* NULL before the scheduler runs */
{
  owlink_pico_w_set_wake(rtosal_freertos_wake, self);
}
owlink_start(&wifi);
for (;;)                                       /* the task that polls */
{
  uint32_t ms = owlink_poll(&wifi);
  /* ... the task's own work ... */
  if (rtosal_freertos_wait(ms))                /* woken by the port's hook */
  {
    owlink_wake(&wifi);
  }
}
```

OpenRTOSAL's helpers make the mutex: `rtosal_freertos_mutex_create_static()` in your memory, or
`rtosal_freertos_mutex_create_heap()` from FreeRTOS's heap. Either returns NULL if it fails, and
then `owlink_set_lock()`'s trial lock fails too, so it returns false. The other RTOSes use
the same loop with their adapters and helpers (OpenRTOSAL's `CREATING_OBJECTS.md` has the
tables, and each header a usage block). **On POSIX and Win32 the lock must be a mutex made by
OpenRTOSAL's helpers** (`rtosal_<host>_mutex_create_static()` / `_create_heap()`); a raw
`pthread_mutex_t` or `SRWLOCK` no longer works. Where the wait takes an object (ThreadX, Zephyr, POSIX, Win32), check
the wake isn't NULL before the loop: a wait on NULL returns at once, and the loop would
spin. **Building:** CMake adds `lib/OpenRTOSAL` and links
`rtosal_<name>` from one compiled target (INTERFACE libraries: the adapter compiles in your
target with your RTOS's configuration); ESP-IDF adds `lib/OpenRTOSAL` to
`EXTRA_COMPONENT_DIRS` and `REQUIRES OpenRTOSAL`; elsewhere add
`lib/OpenRTOSAL/src/rtosal_<name>.c` and `lib/OpenRTOSAL/src`. The Arduino library and the
PlatformIO package don't use it.

**Where a hook runs** is the port's to say: the ESP-IDF port calls it in ESP-IDF's
event-loop task (`rtosal_freertos_wake`); the Pico W port, by its cyw43 arch mode (see
the Pico W port).

## Port contract (`owlink_port_t`)

Function pointers plus a context passed back to each:

| Function | Contract |
|---|---|
| `join(ssid, password)` | start a join; false when it could not start. Clears what the port kept from the last attempt. Never keeps the `ssid` / `password` pointers after it returns: copy them if the driver needs them later (the manager's strings can change with the network) |
| `leave()` | leave the network (also an attempt in progress); clears what the port kept |
| `link_status(&out)` | `OFF`, `DOWN`, `JOINING` (also the driver's own rejoin), `NO_IP`, `UP`, or `FAILED` with a reason and raw code. `LEAVING` while its `leave()` of an association hasn't finished (where it can see that); its next `join()` ends it. After an explicit `join()`, the previous association or address must not count as this join's; what a port can't tell apart, it documents (see each port) |
| `radio_restart()` | power-cycle the radio, or the closest the platform offers, and bring the station interface up again |
| `now_ms()` | milliseconds that wrap only at 2^32 |
| `rand32()` | 32 random bits (the backoff jitter) |
| `info(&out)` | address, RSSI, channel where available; callable from any task. The address only when `link_status()` would count it |

Ports keep no timers and never wait (the core does all the timing), and each documents
which of its SDK's calls block. A port takes no lock for the manager: that is the
application's (`owlink_set_lock()`, [Locks and waking](#locks-and-waking-rtos)).
Ports whose interface is always up after the boot bring-up report `DOWN`, never `OFF`.
The credential and stale-association rules were checked against Pico SDK 2.3.0 (cyw43-driver
and lwIP), arduino-pico 6.5.0 and the Arduino ESP32 core 4.0.0; ESP-IDF's event structures
carry the SSID they are about. The driver's own recovery (`RECOVERING`) is untouched by
them: only an explicit `join()` is held or checked.

**Adding a port:** fill the structure, map the platform's codes in `owlink_map.c`
(pure functions, with a `SCENARIOS.md` row and a host test), and check the numbers against
the SDK's names at compile time (`_Static_assert`, as `ports/pico_w` does), so an SDK that
renumbers fails the build instead of mapping wrongly.

## Ports

### `ports/pico_w` (Pico SDK, Pico W / Pico 2 W)

Bare metal: built and tested with `pico_cyw43_arch_lwip_threadsafe_background`, from a
superloop; no lock. Under an RTOS: the same port, with the application's lock and the
port's wake hook (**RTOS** below). `ports/pico_w/CMakeLists.txt` defines the INTERFACE library `owlink_pico_w`
(the core, the port rules, the status lines and this port; it links `pico_rand`). The
application links a `pico_cyw43_arch_lwip_*` library and provides its `lwipopts.h`.

- `join` = `cyw43_arch_wifi_connect_async()` (WPA2 AES); `leave` = `cyw43_wifi_leave()`;
- link from `cyw43_tcpip_link_status()` (reports `DOWN`, never `OFF`). From the port's own
  `join()` until `UP`, `DOWN` means the attempt ended without a code (after a bad password
  the driver disassociates and resets its join state): `FAILED` with `CONNECT_FAILED`;
- **before a join, the previous association's end:** `leave()` of an association (the netif
  link up) owes a `CYW43_EV_DISASSOC`, which resets the driver's join state; had it come
  after the next join started, it would end that join. So the link reads `LEAVING` until
  the code falls to `DOWN` (the event handled), and the manager holds the join meanwhile, on
  its own clock (`leave_timeout_ms`). In the poll mode the events are handled when the
  application calls `cyw43_arch_poll()` in its loop. When the join comes, a link still
  flagged up is taken down first (`netif_set_link_down()`, as the driver does on the event),
  so only this join's link-up counts, also after a same-SSID change of password. An event
  later than `leave_timeout_ms` can still end the new join: a spurious `CONNECT_FAILED`,
  then the usual backoff and retry;
- **after a join of another SSID than the address was bound on**, the address counts once
  DHCP has bound it. lwIP keeps the netif's address across a link-down and asks for it again
  at each link-up, so `cyw43_tcpip_link_status()` would report `UP` with the previous
  network's address; until DHCP binds it on the new network, 3 reads `NO_IP`. A join of
  another SSID ends the old network's claim at once, so A, then B (never seen `UP`), then A
  again checks A's join too. Same-SSID rejoins, the driver's own included, count at once as
  before; with DHCP off (a static address) nothing changes. The rule is pure
  (`owlink_cyw43_link()` in `owlink_map.c`), host-tested;
- `radio_restart` = `cyw43_deinit()` (the chip powered off, the driver reset) +
  `cyw43_arch_enable_sta_mode()` (powered up, firmware reloaded). lwIP stays up: the netif
  is removed and re-added, connections bound to the old address end, a listen PCB on any
  address survives. The LED on the Pico W is a CYW43 pin, so it goes off too: an
  application that uses it writes it again on `RADIO_RESTARTED`;
- **a chip that doesn't power up** fails the next `join()` (`DRIVER_ERROR`), but the cyw43
  driver (1.1.0, pico-sdk 2.3.0) keeps the SPI bus it claimed for the failed bring-up: each
  later bring-up claims one more PIO state machine and two more DMA channels, and a Debug
  build asserts. So such a chip doesn't recover without a reset. Upstream:
  [georgerobotics/cyw43-driver#181](https://github.com/georgerobotics/cyw43-driver/issues/181);
- `now_ms` = `to_ms_since_boot()`, `rand32` = `get_rand_32()`; RSSI from
  `cyw43_wifi_get_rssi()`, the address read under `cyw43_arch_lwip_begin()` (shown only when
  it counts, as above); no channel;
- **blocking:** `radio_restart()`, while the chip powers up and loads its firmware (the
  SDK's calls).

**RTOS** (example [examples/pico/freertos](examples/pico/freertos), FreeRTOS):

- **lock:** the application's, with `owlink_set_lock()` or an extension
  (`owlink_set_lock(&wifi, rtosal_freertos_lock, mutex)`). The port's join tracker is read and changed only under
  `cyw43_arch_lwip_begin()`, so `info()` (the status lines) is safe from another task too;
- **`owlink_pico_w_set_wake(fn, arg)`:** the port calls `fn(arg)` from lwIP's netif
  callback on each change of the station's link or address: link up or down (the old
  network's disassociation too, which ends `LEAVING`), the DHCP bind (also of the same
  address as before), and the netif removed and added by a radio restart. A failed join
  (wrong password, no network) doesn't touch the netif: the next poll, at most
  `poll_period_ms` later, sees it. It needs `#define LWIP_NETIF_EXT_STATUS_CALLBACK 1` in
  `lwipopts.h` (without it, it returns false and does nothing), and `cyw43_arch_init()`
  before it;
- **where the hook runs**, always with lwIP's lock held. In every mode also inside the
  port's own calls, on the polling task (`join()`, `radio_restart()`,
  `cyw43_arch_enable_sta_mode()`): a wake of the polling task by itself only costs one
  extra check. Beyond that, by the cyw43 arch library:
  - `pico_cyw43_arch_lwip_sys_freertos`: tasks only, so `rtosal_freertos_wake`. **The mode
    for a FreeRTOS application**, as the SDK's docs say;
  - `pico_cyw43_arch_lwip_threadsafe_background`: the async context's low-priority
    interrupt **or** any task that releases the outermost cyw43 lock, so the hook can't
    know its context. Fine on bare metal (set a flag); under FreeRTOS no adapter of the
    extension fits: poll without a wake, or write a hook that checks the context
    (`portCHECK_IF_IN_ISR()`);
  - `pico_cyw43_arch_lwip_poll`: inside `cyw43_arch_poll()`, wherever the application
    calls it;
- `cyw43_arch_init()` runs in a task under FreeRTOS (the SDK needs the scheduler), then
  `owlink_pico_w_port()`. The port waits for nothing; `radio_restart()` blocks in the SDK's
  calls, as above.

### `ports/esp_idf` (ESP-IDF v6.1, FreeRTOS)

The manager runs in its own task, which blocks until the time `owlink_poll()` returns or
until the port's wake hook signals an event. `owlink_esp_idf_set_wake(fn, arg)` has the
port call `fn(arg)` on each of the station's Wi-Fi events (start, stop, connected,
disconnected) and IP events (got or lost the address), in ESP-IDF's event-loop task. With
OpenRTOSAL's FreeRTOS adapter (its component, `lib/OpenRTOSAL`, `REQUIRES OpenRTOSAL`):

```c
static rtosal_freertos_mutex_t mutex;
TaskHandle_t self = rtosal_freertos_wake_self();   /* in the task that waits */

owlink_set_lock(&wifi, rtosal_freertos_lock, rtosal_freertos_mutex_create_static(&mutex));
if (self != NULL)
{
  owlink_esp_idf_set_wake(rtosal_freertos_wake, self);
}
for (;;)
{
  if (rtosal_freertos_wait(owlink_poll(&wifi)))
  {
    owlink_wake(&wifi);
  }
}
```

The port takes no lock of its own: an application that uses the manager from more than one
task enables one, as above. The FreeRTOS wake uses the task's notification
`RTOSAL_FREERTOS_NOTIFY_INDEX` (0 by default; another index for the whole build with
`idf_build_set_property(COMPILE_DEFINITIONS "RTOSAL_FREERTOS_NOTIFY_INDEX=1" APPEND)` in
the project's `CMakeLists.txt`). The example prints its status lines from the same task, on
`esp_timer`'s clock, checked on each pass. Create the station netif with
`owlink_esp_idf_create_sta_netif()` instead of `esp_netif_create_default_wifi_sta()`
(after `esp_netif_init()` and `esp_event_loop_create_default()`), then call
`owlink_esp_idf_port()` right after `esp_wifi_init()`, before `esp_wifi_set_mode()`
and `esp_wifi_start()`.

- **Build:** the component is `ports/esp_idf/owlink/` (named after its folder): the
  core, the port rules, the status lines and this port (the lock and the wake come from
  OpenRTOSAL's own component). Its folder holds only its
  `CMakeLists.txt`: ESP-IDF counts every file under a component's folder as the
  component's, so the other ports, the tests and the examples stay out of it.
- **No NVS:** the port sets `esp_wifi_set_storage(WIFI_STORAGE_RAM)`, so the configuration
  (the mode included) stays in RAM and no join writes flash. `nvs_flash_init()` stays in
  the application: with the default sdkconfig the driver itself uses NVS.
- **Events:** `owlink_esp_idf_create_sta_netif()` registers the handler (for
  `WIFI_EVENT`, any id) before it creates the netif, whose own handlers come after it.
  ESP-IDF runs an event's handlers in registration order (its event loop docs, "Handler
  Registration and Handler Dispatch Order"), so the port records "not associated" before
  the netif's disconnect handler clears the address, and never reads "associated, no
  address" in between (which would be a false `IP_LOST`). The handler only records, under a
  spinlock: `STA_START` / `STA_STOP`, `STA_CONNECTED`, and `STA_DISCONNECTED` with its
  reason. A reason 8 never replaces a kept failure. The port's own `join()` and `leave()`
  record "not associated" and clear a kept failure before the driver call, and `join()`
  records the SSID it joins: a `STA_CONNECTED` or `STA_DISCONNECTED` naming another SSID (a
  late event of the previous network, or any after `leave()`) changes nothing; one without a
  usable SSID (none, or longer than 32 bytes) is taken, so a real failure is never dropped
  for it. A `leave()` of an association is pending until a `STA_DISCONNECTED` (or the next
  `join()`) comes, and the link reads `LEAVING` meanwhile: the manager holds the next join,
  polling, up to `leave_timeout_ms`, so the previous session's late events can't reach it.
  One that comes later than that and names the same SSID (a same-SSID change of password,
  or A, B and A again) can't be told from the new join's: it can make the join look
  connected for a moment, or fail it once.
- **Address:** read live with `esp_netif_get_ip_info()` (the lwIP netif's own address), and
  shown by `info()` only while associated. `IP_EVENT_STA_LOST_IP` isn't used: ESP-IDF posts
  it only after its lost-IP timer, while lwIP removes the address the moment a lease expires.
- `join` = `esp_wifi_set_config()` + `esp_wifi_connect()`; `leave` =
  `esp_wifi_disconnect()`; `radio_restart` = `esp_wifi_stop()` + `esp_wifi_start()`,
  recording `OFF` first so a stale "up" can't be read before the new `STA_START`;
- `now_ms` = `esp_timer_get_time() / 1000` (not the tick count, which jumps at its wrap
  unless the tick is 1 ms), `rand32` = `esp_random()`; RSSI and channel from
  `esp_wifi_sta_get_ap_info()`;
- **blocking:** `esp_wifi_stop()` / `esp_wifi_start()` in `radio_restart()`, in the manager's
  task (the SDK's calls);
- a Wi-Fi disconnect clears the netif's address, which aborts the TCP connections bound to
  it: on ESP32 a TCP connection ends at any drop.

### Arduino port (`src/owlink_arduino*`: Arduino ESP32 core 3.0+, arduino-pico, UNO R4 WiFi)

One file per core, each built only on its own board (`ARDUINO_ARCH_ESP32`,
`ARDUINO_ARCH_RP2040` without mbed, `ARDUINO_UNOWIFIR4`), so all of them sit in `src/`.
`owlink_arduino_port()` sets the core up: call it in `setup()` before
`WiFi.mode(WIFI_STA)`. No lock: poll the manager and read its status from `loop()`.

- **ESP32 core (3.0 or later, `#error` before):** `setAutoReconnect(false)`, so the manager
  owns the joins, except one retry the core makes by itself on the first disconnect after
  boot, whatever that setting says (the manager's `leave()` cancels it and forgets its
  association, and an 8 never replaces a kept failure). `persistent(false)`: the
  configuration stays in RAM, as `WiFi.STA.connect()` sets it on every join. The handler is
  registered on ESP-IDF's default loop for `WIFI_EVENT` with `ESP_EVENT_ANY_ID` right after
  `Network.begin()` creates that loop, before `WiFi.mode()` creates the netif, so it runs
  before the netif's disconnect handler (registration order, as in the ESP-IDF port); not with
  `WiFi.onEvent()`, whose callbacks come later from the core's queue. The rules are the
  ESP-IDF port's, the SSID filter and the `LEAVING` reading until a left association's
  `STA_DISCONNECTED` included. `join` =
  `WiFi.STA.connect()` (it reports
  whether the join started; `WiFi.begin()` returns a status that can be the last attempt's;
  it copies the credentials), `leave` = `WiFi.disconnect()` (waits up to 100 ms while
  associated), `radio_restart` = `WiFi.mode(WIFI_OFF)` + `WiFi.mode(WIFI_STA)` (not
  `WiFi.disconnect(true)`, which skips the radio when the disconnect fails), the address
  live from `WiFi.localIP()` (shown by `info()` only while associated).
- **arduino-pico:** `WiFi.setTimeout(0)`, so the core's join code makes no retries of its
  own. `join` = `WiFi.beginNoBlock()`: `WL_IDLE_STATUS` means the core couldn't start the
  join, and the chip's link code then still shows the previous attempt, so it can't decide.
  On an open network the core waits for the attempt and also returns `WL_IDLE_STATUS` when it
  failed: a code that changed during the call is the attempt's, an unchanged one counts as
  not started (`DRIVER_ERROR`, so a chip that can't start joins still escalates). The core
  copies the SSID but hands its CYW43 shim the caller's password pointer, which the shim
  keeps (arduino-pico 6.5.0), so the port passes its own copy (NULL stays NULL: the core
  joins an open network by a NULL password). `beginNoBlock()` ends and begins the interface
  each time, and `LwipIntfDev::begin()` zeroes the address before DHCP, so a previous
  network's address never shows. `leave` = `WiFi.disconnect()`, and while the chip's link
  code still shows the left association (its disassociation not handled), the link reads
  `LEAVING`, as in the Pico SDK port; the link from
  `cyw43_wifi_link_status()` and `WiFi.localIP()` (the core's `WiFi.status()` folds the
  failure codes into one). `JOIN` without an address is `JOINING`, so a DHCP failure is
  `JOIN_TIMEOUT`, and a drop is `DOWN` (the core's link-down hook clears the join state: a
  fresh join each time). `radio_restart` =
  `WiFi.powerOff()` + `WiFi.powerOn(false)` (the chip power-cycled, lwIP up). The Pico W's
  LED is a chip pin: a sketch that uses it sets it again after a restart. Blocking:
  `beginNoBlock()` can wait for one join attempt, `radio_restart()` for the firmware load.
- **UNO R4 WiFi (WiFiS3):** every call is a serial exchange with the board's ESP32-S3,
  which runs Arduino's bridge firmware (0.6.1, on Arduino-ESP32 2.0.9); use a 250 ms poll
  period. The firmware's status is a cached value: 3 on association, 0 after any
  disconnect whatever the reason, so a failed join can't be classified and ends as
  `JOIN_TIMEOUT` (a wrong password or a missing access point escalates to
  `+SOFTRESETWIFI` every five; the status lines' hint covers it). `UP` needs 3 and an
  address (`+IPSTA`, read live). Before each join the port sends the firmware's
  `+RECONNECT=0` through WiFiS3's modem transport (WiFiS3 defines the command but has no
  call for it), so the module doesn't reconnect by itself; a module that doesn't answer it
  fails the join. `WiFi.begin()` with `setTimeout(0)` returns at once. `radio_restart` =
  `WiFi.end()` (`+SOFTRESETWIFI`: every socket on the module deleted, then a disconnect;
  nothing is powered off, but `+RESET` would restart the board's USB-serial bridge too). A
  sketch with a server ends its server object and begins it again after a restart.
  `rand32` uses the RA4M1's TRNG through `random(n)` (no `randomSeed()`, which would switch
  it to `rand()`). If the module stops answering, each call waits WiFiS3's 10 s timeout.
  WiFiS3 has no TCP keepalive, so a vanished TCP client is noticed only when output to it
  fails. Whether the firmware's cached 3 or its address survive `disconnect()` into the next
  `begin()` of another network (the stale-association rule) is checked on the board.

## Code mapping

| Source | `AUTH_FAILED` | `AP_NOT_FOUND` | `ASSOC_FAILED` | `LINK_LOST` | `DOWN` (no failure) |
|---|---|---|---|---|---|
| ESP-IDF disconnect reason | 202, 205, 15, 204 | 201, 210, 211, 212 | 203 | 200 and all others | 8 (our own leave) |
| cyw43 link code | −3 | −2 | −1 | `DOWN` while connected | 0 with no join of the port's armed |
| UNO R4 status (bridge firmware 0.6.1) | — | 1 | — | 5 | 0, 6 and the rest |

cyw43 1 is `JOINING`, 2 `NO_IP`, 3 `UP` (`NO_IP` after a join of another SSID until DHCP
binds the address, see the Pico W port); from the port's own `join()` until `UP`, 0 is
`FAILED` with `CONNECT_FAILED` (the attempt ended without a code, see the Pico W port). The
UNO R4's 3 is `UP` with an address and `NO_IP` without, 4 is `CONNECT_FAILED` and 255
`DRIVER_ERROR`. While `JOINING`, the core reads a `LINK_LOST` as `CONNECT_FAILED`.

## Tests

From the repository root, with CMake: the C tests (the core, the port rules and the status
lines, on a fake port); the threaded test (`tests/test_owlink_threads.c`: the manager under
real threads with the host's OpenRTOSAL adapter, Win32 or pthread: the wake's latency and
the lock under four threads; it needs `lib/OpenRTOSAL`); and the MicroPython twin's tests under Python 3 when one is found and
under MicroPython's unix port when `micropython` is on the PATH.

```sh
cmake --preset desktop
cmake --build --preset desktop
ctest --preset desktop
```

The C tests without CMake (this builds `test_owlink` only, not the threaded test):

```sh
mkdir -p build && gcc -std=gnu99 -Wall -Wextra -Wundef -Werror -Isrc tests/test_owlink.c \
    src/owlink.c src/owlink_map.c src/owlink_status.c \
    -o build/test_owlink && build/test_owlink
```

Add `-g -fsanitize=address,undefined` for the sanitizer run (or use the `sanitize`
preset). The MicroPython twin's tests
run with MicroPython's unix port, from `tests/`: its standard build includes asyncio, which
P08 needs (a windows build qualifies only if it can import `asyncio` or `uasyncio`). CPython
3 runs them too (the tests inject the clock), all but P08's part that needs MicroPython's
own asyncio:

```sh
micropython test_owlink.py
```

## Changes in 0.5.2

Nothing in OpenWiFiLink's own API changes.

- **OpenRTOSAL 0.3.0** (the submodule `lib/OpenRTOSAL`; an existing clone runs
  `git submodule update --init` after pulling). Its creation helpers say which memory they
  use: `_create_static()` in your memory, ended by `_delete_static()`; `_create_heap()` where
  the helper allocates, ended by `_delete_heap()`. The examples, this README and the threaded
  test use the new names. **Code copied from 0.5.1's examples renames
  `rtosal_freertos_mutex_init()` to `rtosal_freertos_mutex_create_static()`**; the old names
  no longer exist (an error with GCC 14+, Clang 16+ and C++; elsewhere a warning, then a link
  error). OpenRTOSAL's "Changes in 0.3.0" maps every old name.
- **On POSIX and Win32 the lock must now be made by `rtosal_<host>_mutex_create_static()` or
  `_create_heap()`.** A raw `pthread_mutex_t` or `SRWLOCK`, which 0.5.1 accepted, no longer
  works: in practice `owlink_set_lock()` then returns false, even for
  `rtosal_win32_mutex_t m = SRWLOCK_INIT;`, which still compiles.
- **CMSIS-RTOS2 builds:** OpenRTOSAL 0.3.0 changes what its CMSIS adapter needs from the
  layer; see its "Changes in 0.3.0".

## Changes in 0.5.1

Nothing in OpenWiFiLink's own API changes.

- **OpenRTOSAL 0.2.0** (the submodule `lib/OpenRTOSAL`; an existing clone runs
  `git submodule update --init` after pulling). It can now create the lock and the wake,
  statically in your memory or from the heap. The examples, this README and the ESP-IDF
  port's header use its helpers: `rtosal_freertos_mutex_init()` instead of
  `xSemaphoreCreateMutexStatic()`, and `rtosal_freertos_wake_self()` instead of
  `xTaskGetCurrentTaskHandle()`, checked for NULL before the loop. The old calls still work.
- **OpenRTOSAL's `rtosal_pthread_wake_init()`** returns the wake's pointer, or NULL, instead
  of `true` or `false`. In a condition it works as before; compare with `!= NULL`, not
  `== true`.
- **README:** where to call `owlink_set_lock()`, in plain words: from the task that polls,
  once the kernel runs, since it tries the lock once. On ThreadX that rules out
  `tx_application_define()`.

## Changes in 0.5.0

- **The RTOS adapters moved to [OpenRTOSAL](https://github.com/thesourcebuild/OpenRTOSAL)**,
  a library of their own (the submodule `lib/OpenRTOSAL`) that any project can use; 0.4.0's
  `extensions/` is gone. Every old name fails to compile; the new ones:

  | 0.4.0 | 0.5.0 |
  |---|---|
  | `owlink_<rtos>_lock_enable(&wifi, mutex)` | `owlink_set_lock(&wifi, rtosal_<rtos>_lock, mutex)` |
  | `owlink_<rtos>_lock`, `_wake`, `_wake_from_isr`, `_wait` | `rtosal_<rtos>_lock`, `_wake`, `_wake_from_isr`, `_wait` |
  | `owlink_pthread_wake_t`, `owlink_pthread_wake_init()` | `rtosal_pthread_wake_t`, `rtosal_pthread_wake_init()` |
  | `OWLINK_FREERTOS_NOTIFY_INDEX`, `OWLINK_CMSIS_WAKE_FLAG` | `RTOSAL_FREERTOS_NOTIFY_INDEX`, `RTOSAL_CMSIS_WAKE_FLAG` |
  | `#include "owlink_rtos_<rtos>.h"` | `#include "rtosal_<rtos>.h"` |
  | CMake `owlink_rtos_<name>`, `OpenWiFiLink::rtos_<name>` (`extensions/`) | `rtosal_<name>`, `OpenRTOSAL::<name>` (`add_subdirectory(lib/OpenRTOSAL rtosal)`) |
  | ESP-IDF: the owlink component compiled the FreeRTOS adapter | add `lib/OpenRTOSAL` to `EXTRA_COMPONENT_DIRS` and `REQUIRES OpenRTOSAL` |

- **The lock hook returns `bool`** (`owlink_lock_fn_t`: true when done), so OpenRTOSAL's
  adapters pass in without a cast. A lock function of the application's own returns true.
- **`owlink_set_lock()` tries the hook once** (a take, then a give) and refuses one that
  fails; call it from a task with the kernel running.
- **A failing lock is handled:** a call changes nothing it needed the lock for, a failed
  commit in `owlink_poll()` is kept and retried alone, and the polling task's failures are
  counted in `counters.lock_failures` (a status line when above 0). A status that couldn't be
  read has `network_count` 0 and prints `Status      : unavailable (lock)`.
- **Tests:** scenario S32 (a failing lock); the threaded test uses OpenRTOSAL.

## Changes in 0.4.0

- **No Wi-Fi port locks by itself any more; there is no compile error for this.** The
  ESP-IDF port and the Pico W port under FreeRTOS had their own mutex. An application that
  uses the manager from more than one task (for example, reads the status from another task)
  now calls `owlink_freertos_lock_enable()` after `owlink_init()`, or `owlink_set_lock()`
  with its own lock. One that never touched the lock still compiles and runs, unlocked.
- **`owlink_port_t` loses `lock` / `unlock`.** A custom port deletes them; the application
  sets the lock with `owlink_set_lock(&wifi, fn, arg)` (`owlink_lock_fn_t`: one function,
  `fn(arg, true)` to take, `fn(arg, false)` to give back).
- **`owlink_pico_w_set_wake()` / `owlink_esp_idf_set_wake()` replace
  `owlink_pico_w_notify_task()` / `owlink_esp_idf_notify_task()`** (a compile error points
  at the change). The hook is any function (`owlink_wake_fn_t`), so the polling task can
  wait on a notification, a queue, an event group or a semaphore.
- **`extensions/`:** the lock, the wake and the wait for FreeRTOS, CMSIS-RTOS2, ThreadX,
  Zephyr, pthread and Win32 ([Locks and waking](#locks-and-waking-rtos)). The ESP-IDF
  component compiles the FreeRTOS one; the Pico FreeRTOS and ESP-IDF examples use it.
- **The Pico W port knows no RTOS:** it no longer `#error`s on
  `configSUPPORT_STATIC_ALLOCATION` or `LWIP_NETIF_EXT_STATUS_CALLBACK`; without the latter,
  `owlink_pico_w_set_wake()` returns false.
- **Tests:** the threaded test (`tests/test_owlink_threads.c`), run by ctest.

## Changes in 0.3.0

- **Builds from the repository root:** `CMakeLists.txt` and `CMakePresets.json` (`desktop`,
  `sanitize`, `pico-w`, `pico2-w`, `pico-w-freertos`, `pico2-w-freertos`, `esp-idf`), with
  the tests under ctest. The example folders still build on their own; `add_subdirectory()`
  of the repository gives the library `OpenWiFiLink::owlink`.
- **Pico W under FreeRTOS:** the Pico SDK port's mutex and `owlink_pico_w_notify_task()`,
  and the example `examples/pico/freertos`, with Raspberry Pi's FreeRTOS kernel as the
  submodule `lib/FreeRTOS-Kernel`.
- **New:** several networks (`owlink_init_networks()`), changing the network at runtime
  (`owlink_set_network()`, `owlink_set_networks()`, event `NETWORK_CHANGED`), the traffic
  check (`owlink_report_no_traffic()`, `owlink_report_traffic_ok()`, reason `NO_TRAFFIC`),
  MicroPython `run()` for asyncio, and the MicroPython example. `owlink_wake()` makes the
  next poll run at once, and the ESP-IDF port's `owlink_esp_idf_notify_task()` wakes the
  manager's task on Wi-Fi and IP events (the example waits with `ulTaskNotifyTake()`; its
  `main` component now requires `esp_timer`).
- **`owlink_status_t.ssid` is an array now** (a copy): rebuild. Code that assigns it no
  longer compiles, and `st.ssid != NULL` warns under `-Waddress`. The status also gains
  `network`, `network_count`, `failure_ssid`, `network_change_pending` and `connection`.
- **`owlink_event_t` gains `ssid` and `connection`.** `OWLINK_REASON_COUNT` and
  `OWLINK_EVENT_COUNT` grew, so `failures_by_reason` and anything sized by them changed.
  The link reading gains `OWLINK_LINK_LEAVING` and the configuration `leave_timeout_ms`
  (`owlink_config_defaults()` fills it; code that fills `owlink_config_t` by hand sets it).
  A `DISCONNECTED` can now be followed by `NETWORK_CHANGED`.
- **Credentials are checked:** `owlink_init()` rejects an SSID of 0 or more than 32 bytes
  and a password of more than 64. NULL is the portable open network.
- **Ports:** after a `leave()` of an association, the ports and the MicroPython links read
  `LEAVING` until its disconnect, and the manager holds the next join meanwhile, polling, up
  to the new `leave_timeout_ms` (300); nothing waits or blocks. The ESP ports ignore events
  of another SSID and show the address only while associated; the Pico SDK port counts
  another network's address only once DHCP binds it; arduino-pico passes its own copy of the
  password.
- **MicroPython:** SSIDs and passwords must be `str` without NUL; `wifi.ssid` is read-only
  (`AttributeError` on assignment); a callback that unsets itself during `DISCONNECTED` no
  longer raises.

## Contributions

Contributions of all sizes are warmly welcome!. Please feel free to:

- Report issues using [the issue guide](docs/create_a_issue.md)
- Submit pull requests
- Improve documentation
- Suggest new features
- Start a discussion

Let's make the library better for everyone.

---

## License

MIT License — see ['LICENSE'](LICENSE) file and source file headers.

---

## Author

Muhammad Hassaan Shah

- GitHub: [@thesourcebuild](https://github.com/thesourcebuild)
- Project: [github.com/thesourcebuild/OpenWiFiLink](https://github.com/thesourcebuild/OpenWiFiLink)
