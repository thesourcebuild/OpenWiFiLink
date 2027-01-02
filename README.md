# OpenWiFiLink: Embedded Wi-Fi connection manager

One state machine owns the station's Wi-Fi connection: it joins, backs off with jitter after
a failure, waits for the driver's own recovery, and restarts the radio after repeated
failures that a restart can help with. It never reboots the board. Nothing else in the
firmware reconnects, so there is one owner.

With a list of networks it moves to the next one when a join fails, or scans first and joins
the strongest one in range, to a given access point if asked, and it can rest a network that
keeps failing. When its own ping of the gateway, or the application's own check,
sees no traffic on a link that still reports connected, it rejoins, and a hung driver that
keeps "connecting" still reaches the radio restart. It can check the internet beyond the
router, with a DNS query or an HTTP GET, and say when it goes down. The network can be changed
while it runs, it can move to a stronger access point while connected (roaming), the latest
events can be kept for later, and the networks and the configuration can be saved to the
board's own storage and loaded at boot. A person can give it a network from a phone, through the
board's own access point and setup page, or from a computer over Improv on a serial port; the
board tries the network and saves it only when it joins. The setup page can also ask for the
application's own settings, list and reorder or forget the saved networks, and take the
application's title, colours, logo and texts.

- **Core:** `src/owlink.{h,c}` (the state machine and the API) and `src/owlink_result.h` (the
  result codes), with its modules: `owlink_radio` (the link reading, the backoff and the
  escalation), `owlink_scan`, `owlink_select` (choosing the network), `owlink_health` (the
  health probes), `owlink_inet` (the internet probe), `owlink_roam` (roaming) and
  `owlink_history`, sharing `owlink_internal.h`;
  plain C99 with static memory (MISRA C:2012 rules 15.5 and 17.2: one `return` per function, no
  recursion). Runs from a bare-metal superloop or an RTOS task.
- **Port rules:** `src/owlink_map.{h,c}`, the platforms' codes and the ports' rules
  as pure functions.
- **Status lines:** `src/owlink_status.{h,c}`, the status as text lines for a
  console, a log or a CLI command.
- **Store:** `src/extensions/storage/owlink_store.{h,c}`, the networks, the configuration and the
  application's values in two slots of non-volatile storage, with a backend for each platform
  in `pico_sdk/`, `esp_idf/` and `arduino/` beside it.
- **Provisioning:** `src/extensions/provisioning/`, the handler (`owlink_prov`) with the setup
  page, DNS and DHCP (`owlink_web`, `owlink_dhcpd`) and Improv (`owlink_improv`), the network
  interfaces in `lwip/` and `esp_idf/`, the serial ports in `serial/` (a ring, and an interrupt
  UART driver for the RP2040 and RP2350), and a port for each platform in `pico_sdk/`,
  `esp_idf/` and `arduino/`.
- **Ports:** `ports/pico_w` (Pico SDK) and `ports/esp_idf` (ESP-IDF), each a setup, a radio and
  a scan file; and the Arduino port in `src/` (the Arduino ESP32 core, arduino-pico and the UNO
  R4 WiFi). The probes the ports share are in `src/probes/`: in `lwip/` the ping
  (`owlink_lwip_icmp`), the DNS and the HTTP probes (`owlink_lwip_dns`, `owlink_lwip_http`) of the
  two cyw43 ports; in `esp_idf/` the ping (`owlink_esp_idf_ping`), the DNS and the HTTP probes
  (`owlink_esp_idf_dns`, `owlink_esp_idf_http`) of ESP-IDF and the Arduino ESP32 core.
- **MicroPython twin:** `micropython/owlink.py`, for the cyw43 (Pico W, Pico 2 W) and
  ESP32 drivers: the same states, transitions, reasons, backoff, escalation and status lines;
  `micropython/owlink_store.py`, the store, with a file backend; and
  `micropython/owlink_prov.py`, provisioning.
- **Tests:** `tests/test_owlink.c` and `tests/test_owlink.py` implement every
  row of [SCENARIOS.md](SCENARIOS.md), with `tests/test_owlink_store.c` for the store and
  `tests/test_owlink_prov.c` and `test_owlink_ring.c` for provisioning;
  `tests/test_owlink_lwip.c`, `test_owlink_sockets.c`, `test_owlink_prov_lwip.c` and
  `test_owlink_prov_sockets.c` run the network modules on the host. `tools/owlink_improv.py` is
  an Improv client for a computer.
- **Docs:** [docs/api.md](docs/api.md), each function with its results and rules;
  [docs/ports.md](docs/ports.md), each port's setup and limits, and writing a port;
  [docs/storage.md](docs/storage.md), the store, its record and each backend;
  [docs/provisioning.md](docs/provisioning.md), provisioning, its pages and Improv, and each
  platform.

What changed in each version, and how to upgrade: [CHANGELOG.md](CHANGELOG.md).

The manager keeps the connection; the SSID and password come from the application, and
`owlink_set_network()` hands it new ones at runtime (from a CLI command, say). The store keeps
them across reboots ([Keep the networks in storage](#keep-the-networks-in-storage)), and the
provisioning handler, an extension of its own, lets a person give the board a network
([Provision a network](#provision-a-network)).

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

### Add OpenWiFiLink as a Git submodule

Run this from the root of your project.

```sh
git submodule add https://github.com/thesourcebuild/OpenWiFiLink.git
```

For the library, Wi-Fi ports and bare-metal examples, that's all you need to download.
For the builds below, run the matching command from the same directory.

**ESP-IDF example or threaded test** — Fetch [OpenRTOSAL](https://github.com/thesourcebuild/OpenRTOSAL)
for the mutex and wake hooks.

```sh
git -C OpenWiFiLink submodule update --init lib/OpenRTOSAL
```

**Pico FreeRTOS example** — Fetch both OpenRTOSAL and
[Raspberry Pi's FreeRTOS kernel](https://github.com/raspberrypi/FreeRTOS-Kernel).

```sh
git -C OpenWiFiLink submodule update --init lib/OpenRTOSAL lib/FreeRTOS-Kernel
```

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
retry_ms=1430 ssid=MyNetwork`), and prints the status lines every 30 s. The Pico SDK and
ESP-IDF examples also take an optional second network: they scan before joining, join the
stronger one, print the scan's results, and ping the gateway every 30 s while connected.

| Example | Board | Build |
|---|---|---|
| [examples/arduino/basic](examples/arduino/basic) | ESP32, Pico W / Pico 2 W, UNO R4 WiFi | Arduino IDE: **File → Examples → OpenWiFiLink → arduino → basic**; set `WIFI_SSID` and `WIFI_PASSWORD` in the sketch |
| [examples/pico/basic](examples/pico/basic) | Pico W (`pico_w`), Pico 2 W (`-DPICO_BOARD=pico2_w`), bare metal | in its folder `cmake -B build -G Ninja`, then `cmake --build build`, and copy `build/owlink_basic.uf2` to the board; or from the root, preset `pico-w` / `pico2-w` |
| [examples/pico/freertos](examples/pico/freertos) | Pico W, Pico 2 W, under FreeRTOS | as `basic`, after `git submodule update --init lib/FreeRTOS-Kernel lib/OpenRTOSAL` (the kernel and the lock and wake adapters; see **Building from the repository root**), giving `owlink_freertos.uf2`; or from the root, preset `pico-w-freertos` / `pico2-w-freertos` |
| [examples/esp-idf/basic](examples/esp-idf/basic) | ESP-IDF targets with WiFi | after `git submodule update --init lib/OpenRTOSAL`, in its folder `idf.py set-target <target>`, then `idf.py build flash monitor`; or from the root, preset `esp-idf` |
| [examples/pico/storage](examples/pico/storage) | Pico W, Pico 2 W, bare metal (`owlink_storage`) and under FreeRTOS (`owlink_storage_freertos`) | the store on the board's flash: it runs on the defaults until you type `s` (save) on the serial console, `e` erases; as `freertos` (the kernel and OpenRTOSAL submodules), with `examples/pico/basic/wifi_credentials.h`; or from the root, preset `pico-w-storage` / `pico2-w-storage` |
| [examples/arduino/storage](examples/arduino/storage) | ESP32, Pico W / Pico 2 W, UNO R4 WiFi | as `basic`, with the store on the board's own storage; `s` and `e` in the Serial Monitor |
| [examples/micropython/asyncio_basic.py](examples/micropython/asyncio_basic.py) | MicroPython on Pico W / Pico 2 W, ESP32 | copy `micropython/owlink.py` (on a Pico W compiled, as `owlink.mpy`: see [MicroPython](#micropython)) and your `wifi_credentials.py` to the board, then `mpremote run asyncio_basic.py` (or save the example there as `main.py`); it also checks traffic with an HTTP `HEAD` to a LAN server |
| [examples/micropython/store_basic.py](examples/micropython/store_basic.py) | MicroPython on Pico W / Pico 2 W, ESP32 | also copy `micropython/owlink_store.py`; start it from the REPL (`import store_basic; store_basic.main()`) so `s` and `e` reach it |
| [examples/pico/provisioning](examples/pico/provisioning) | Pico W, Pico 2 W, bare metal | provisioning: with nothing saved, a setup session at once (the access point `OpenWiFiLink-XXXX`, password `owlink-setup`, and Improv over USB); a button from GP15 to GND, or a minute without a connection, starts one. Two targets: `owlink_provisioning` (Improv over USB) and `owlink_provisioning_uart` (on uart1, GP4 and GP5); from the root, preset `pico-w-provisioning` / `pico2-w-provisioning` |
| [examples/esp-idf/provisioning](examples/esp-idf/provisioning) | ESP-IDF targets with WiFi | as `basic`: the store in NVS, Improv on USB-Serial-JTAG or the console UART, a session on the BOOT button; preset `esp-idf-provisioning` |
| [examples/arduino/provisioning](examples/arduino/provisioning) | ESP32, Pico W / Pico 2 W, UNO R4 WiFi | as `basic`, with Improv on the Serial Monitor's port and a session on the BOOT button (ESP32) or BOOTSEL (Pico W) |
| [examples/micropython/prov_basic.py](examples/micropython/prov_basic.py) | MicroPython on Pico W / Pico 2 W, ESP32 with PSRAM | copy `owlink`, `owlink_store` and `owlink_prov` compiled with `mpy-cross`, and the example as `main.py`, then reset the board |

The Pico SDK and ESP-IDF examples take the network from `wifi_credentials.h`: copy
`wifi_credentials.example.h` to `wifi_credentials.h` next to it and set your network there,
and a second one in `WIFI_SSID2` and `WIFI_PASSWORD2` if you like (left empty, one network).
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
| `pico-w-storage`, `pico2-w-storage` | `examples/pico/storage`, two targets | `build/pico-w-storage/examples/pico/storage/owlink_storage.uf2` and `owlink_storage_freertos.uf2` |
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
| `SCANNING` | scanning before choosing the network to join (the `STRONGEST` and `SEEN` policies) |

The reason (why a state was left) is kept apart from the state, with the platform's raw
code: `AUTH_FAILED` (a wrong password or a weak signal), `AP_NOT_FOUND`, `ASSOC_FAILED`,
`CONNECT_FAILED` (unclassified), `DHCP_TIMEOUT`, `JOIN_TIMEOUT`, `LINK_LOST`, `IP_LOST`,
`RECOVERY_TIMEOUT`, `DRIVER_ERROR`, `NO_TRAFFIC` (the health probes or the application's check
saw no traffic), and `ROAMING` (a move to a stronger access point, never a failure).

## Transitions

Read the table from top to bottom. Use the first row that matches the current state
and input. If no row matches, the manager stays in its current state.

**Request order.** When a poll is due, `owlink_poll()` checks for a stop, a start,
then a network change. These requests take priority over checking the link. Each
poll reads the link at most once.

**Network changes.** If you change networks while the manager is stopping, starting
or switching networks, it uses the latest settings available when it updates the
state. A change made during that operation's `leave()` still counts. By the time
the event callback runs, the state has already changed, so a request from that
callback waits for the next due poll.

**Event order.** The manager sends the event shown in the table. When it leaves
`CONNECTED`, it sends `DISCONNECTED` first. For example, stopping while connected
produces `DISCONNECTED` followed by `STOPPED`. See [Handle Wi-Fi events](#handle-wi-fi-events).

| State | Input | Next state, and the port call | Event | Reason |
|---|---|---|---|---|
| any but `IDLE` | stop requested | `IDLE`, `leave()` (a pending change of networks made) | `STOPPED` | — |
| `IDLE` | start requested | `STARTING` (a pending change of networks made) | `STARTED` | — |
| `IDLE` | change of networks requested | `IDLE` (the change made) | — | — |
| any but `IDLE` | change of networks requested | `STARTING`, `leave()` (the change made) | `NETWORK_CHANGED` | — |
| `STARTING` | `LEAVING`, less than `leave_timeout_ms` in the state | (stays: the join waits) | — | — |
| `STARTING` | not `OFF`, the choice needs a scan and `scan_start()` returned true | `SCANNING` | `SCANNING` | — |
| `STARTING` | not `OFF` | `JOINING`, `join()` of the network chosen | `JOINING` | — |
| `STARTING` | `start_timeout_ms` over | `BACKOFF` | `FAILED` | `DRIVER_ERROR` |
| `SCANNING` | `OFF` | `BACKOFF` (no `leave()`: the interface is off) | `FAILED` | `DRIVER_ERROR` |
| `SCANNING` | the scan ended or failed, or `scan_timeout_ms` over | `JOINING`, `join()` of the network chosen | `JOINING` | — |
| `JOINING` | a roam's join owed, `LEAVING`, less than `leave_timeout_ms` in the state | (stays: the join waits) | — | — |
| `JOINING` | a roam's join owed | (stays) `join_bssid()` to the roam's target | — | — |
| `JOINING` | `join()` or `join_bssid()` returned false | `BACKOFF`, `leave()` | `FAILED` | `DRIVER_ERROR` |
| `JOINING` | `UP` | `CONNECTED` | `CONNECTED` | — |
| `JOINING` | `FAILED` | `BACKOFF`, `leave()` | `FAILED` | the port's reason; `LINK_LOST` becomes `CONNECT_FAILED` |
| `JOINING` | `join_timeout_ms` over (for a roam's join, from its `join_bssid()` call) | `BACKOFF`, `leave()` | `FAILED` | `DHCP_TIMEOUT` if `NO_IP`; else the reason a `JOINING` reading carries (a failure this attempt met while the platform retries by itself); else `JOIN_TIMEOUT` |
| `CONNECTED` | traffic reported OK for this connection, or a health probe answered | (taken right after the link is read, whatever it reads; after a `NO_TRAFFIC` failure the escalation count starts over) | — | — |
| `CONNECTED` | `JOINING` / `NO_IP` | `RECOVERING` | `LINK_INTERRUPTED` | `LINK_LOST` / `IP_LOST` (a disconnect, not a failure) |
| `CONNECTED`, `RECOVERING` | `DOWN` | `BACKOFF`, `leave()` | `FAILED` | `LINK_LOST` |
| `CONNECTED`, `RECOVERING` | `FAILED` | `BACKOFF`, `leave()` | `FAILED` | the port's reason |
| `JOINING`, `CONNECTED`, `RECOVERING` | `OFF` | `BACKOFF` | `FAILED` | `DRIVER_ERROR` |
| `CONNECTED` | `UP`, no traffic reported for this connection | `BACKOFF`, `leave()` | `FAILED` | `NO_TRAFFIC` |
| `CONNECTED` | `UP`, `health_failures` health probes failed in a row | `BACKOFF`, `leave()` | `FAILED` | `NO_TRAFFIC` |
| `CONNECTED` | `UP`, a roam scan found a stronger access point | `JOINING`, `leave()` (the roam's `join_bssid()` owed) | `JOINING` | `ROAMING` |
| `RECOVERING` | `UP` | `CONNECTED` | `CONNECTED` | — |
| `RECOVERING` | `recovery_timeout_ms` over | `BACKOFF`, `leave()` | `FAILED` | `RECOVERY_TIMEOUT` |
| `BACKOFF` | delay over, restart due | `STARTING`, `radio_restart()` | `RADIO_RESTARTED` | — |
| `BACKOFF` | delay over, `OFF` | `STARTING` | `INTERFACE_OFF` | — |
| `BACKOFF` | delay over, `LEAVING`, less than `leave_timeout_ms` since | (stays: the join waits) | — | — |
| `BACKOFF` | delay over, the choice needs a scan and `scan_start()` returned true | `SCANNING` | `SCANNING` | — |
| `BACKOFF` | delay over | `JOINING`, `join()` of the network chosen | `JOINING` | — |

### Why a join can be delayed

`LEAVING` means the driver is still disconnecting from the previous network. If a new
join starts too soon, the old disconnect event can interrupt it.

When a join is due, the manager gives the driver up to `leave_timeout_ms` (300 ms by
default) to finish. During that time, `owlink_poll()` returns a positive wait time
so your application can keep running. In `JOINING`, `CONNECTED` and `RECOVERING`,
the manager treats `LEAVING` as `DOWN`.

### What happens after a failure

Each time the manager enters `BACKOFF`, it records one failure. If the interface is
up, the manager calls `leave()` to stop the driver from retrying on its own. It skips
this step if the interface is off or never came up during `STARTING`.

The driver may report `DOWN` after `leave()` or a radio restart. The manager expects
this in `BACKOFF`, `STARTING` and `IDLE` and doesn't count another failure.

### Which network gets tried next?

| What happened | Next attempt |
| --- | --- |
| A join failed or the application reported `NO_TRAFFIC` | Try the next network in the list. After the last one, start again at the first. |
| An established connection failed for any other reason | Retry the same network first. |
| A roam's join failed | Retry the network the roam left, by SSID (or its pin). |
| You stopped the manager or replaced the network list | Start with the first network. |

That is list order, the default. With `select` set to `OWLINK_SELECT_STRONGEST`, the manager
scans before it chooses and joins the strongest network the scan saw; `OWLINK_SELECT_SEEN`
joins the networks the scan saw in list order. Networks the scan didn't see, hidden ones
included, come after. With `prefer_last`, the network that last connected goes first. Each
network is tried at most once per round, and the scan runs once per round, only when two or
more networks are left to try and not cooling (with `scan_bssid`, before every choice). With
`cooldown_ms`, a network that failed `cooldown_failures`
joins in a row (3 by default) is skipped for that long while another network is available. See
[Choosing the network](docs/api.md#choosing-the-network).

### How long does the manager wait before retrying?

The retry delay starts at `backoff_base_ms` and doubles after each failure until
it reaches `backoff_max_ms`. With the defaults, the sequence is **1, 2, 4, 8, 16,
30, 30 seconds** and so on.

The manager then randomly varies each delay by up to `jitter_pct` (50% by default).
For example, a 30-second delay becomes **15 to 45 seconds**. The maximum applies
before this adjustment.

The sequence starts over when the manager connects, stops or receives a new network
configuration.

### When does the radio restart?

By default, the manager calls `radio_restart()` after five qualifying failures and
the final retry delay. Set `restart_after_failures` to change that threshold or
set it to zero to disable automatic restarts.

- **Count toward a restart** — `JOIN_TIMEOUT`, `ASSOC_FAILED`, `DHCP_TIMEOUT`,
  `RECOVERY_TIMEOUT`, `DRIVER_ERROR` and `NO_TRAFFIC`.
- **Leave the count unchanged** — `AUTH_FAILED`, `AP_NOT_FOUND`, `CONNECT_FAILED`
  and `LINK_LOST`.

The manager keeps one count across all networks in the list. A radio restart,
a stop or a new network configuration resets it. A successful connection normally
resets it too.

**After `NO_TRAFFIC`, reconnecting resets only the retry delay.** A driver can
report a connection even when packets still can't get through. Once your application
receives a reply, call `owlink_report_traffic_ok()` for that connection to reset
the restart count. See [Checking traffic](#checking-traffic).

## Using it

OpenWiFiLink manages Wi-Fi in your main loop or in one RTOS task. Call
`owlink_start()` once, then keep calling `owlink_poll()`. Your application can start
using the network when it receives `CONNECTED` or `owlink_is_connected(&wifi)` returns true.

### Start Wi-Fi on a Pico W

This example assumes `cyw43_arch_init()` has succeeded and you've defined `WIFI_SSID`
and `WIFI_PASSWORD`. See the [complete Pico W example](examples/pico/basic/main.c)
for headers and board setup.

```c
static owlink_t wifi;

static void on_wifi_event(void *user, const owlink_event_t *ev)
{
  (void)user;
  printf("%s: %s\n", owlink_event_name(ev->id), ev->ssid);
}

int run_wifi(void)
{
  owlink_port_t port;
  owlink_result_t result = owlink_pico_w_port(&port);
  if (result == OWLINK_OK)
  {
    result = owlink_init(&wifi, &port, NULL, WIFI_SSID, WIFI_PASSWORD);
  }
  if (result == OWLINK_OK)
  {
    result = owlink_set_event_cb(&wifi, on_wifi_event, NULL);
  }
  if (result == OWLINK_OK)
  {
    cyw43_arch_enable_sta_mode();
    result = owlink_start(&wifi);
  }
  if (result != OWLINK_OK)
  {
    printf("Wi-Fi setup failed: %s\n", owlink_result_name(result));
    return 1;
  }

  for (;;)
  {
    (void)owlink_poll(&wifi);
    /* Run the rest of your application here. */
  }
}
```

Enable the interface once at boot, after setting up the port and before calling
`owlink_start()`. If the manager restarts the radio later, the port enables it again.

Keep the manager in one place while it runs. C stores pointers to the SSID and password,
so keep those strings alive and unchanged. Use `NULL` for an open network. An empty
string supplies an empty password. The [arduino-pico port](docs/ports.md#arduino-pico)
returns `OWLINK_ERR_UNSUPPORTED` for open networks.

**Check return values explicitly.** `OWLINK_OK` is zero, so `if (result)` runs on error.
Use `owlink_result_name(result)` to log the cause. If you get `OWLINK_ERR_UNLOCK`, the
operation may already have taken effect. See the [API reference](docs/api.md#results)
before retrying.

### Run the polling loop

`owlink_start()` and `owlink_stop()` save a request. The next due poll handles it.
If you call both before then, the last request wins. Keep polling after a stop request
so the manager can disconnect.

- **Bare metal.** Call `owlink_poll(&wifi)` on every pass. An early call returns the
  remaining time in milliseconds. Make requests from the loop, outside interrupts.
- **RTOS.** Have one task call `owlink_poll(&wifi)` and wait up to the number of
  milliseconds it returns. If a Wi-Fi event wakes the task early, call `owlink_wake(&wifi)`
  before polling again. Set up [locking and wake notifications](#locks-and-waking-rtos)
  before making requests from other tasks.

The manager never sleeps between checks inside `owlink_poll()`. Driver calls and event
callbacks run in the polling task, so a slow call delays the rest of that loop.

### Handle Wi-Fi events

The optional callback runs inside `owlink_poll()` after the manager releases its lock.
Keep it short. If another task owns a socket, notify that task to open or close it.

| Event | What happened |
| --- | --- |
| `STARTED` | The manager is waiting for the interface to come up. |
| `SCANNING` | The manager is scanning before it chooses the network to join. |
| `JOINING` | The driver started a connection attempt on the network chosen. With `reason` `ROAMING`, a move to a stronger access point: the driver's join starts once the old association has gone. |
| `CONNECTED` | Wi-Fi has an IP address. You can send traffic. |
| `DISCONNECTED` | The connection went down. Stop sending traffic. |
| `LINK_INTERRUPTED` | The link or IP address was lost. The driver has time to recover. |
| `FAILED` | Check `reason`, the driver code in `raw`, and the retry delay in `retry_ms`. |
| `RADIO_RESTARTED` | The radio has restarted. Restore any settings the restart cleared. |
| `INTERFACE_OFF` | The retry delay expired, but the interface is still off. |
| `NETWORK_CHANGED` | The manager switched to the new configuration. |
| `STOPPED` | The manager has stopped. |
| `INTERNET_UP` | The [internet check](#checking-the-internet) passed (the first time in this connection, or after `INTERNET_DOWN`). Still `CONNECTED`. |
| `INTERNET_DOWN` | The internet check failed `inet_failures` times in a row; `raw` has the latest code. Still `CONNECTED`. |

When the manager leaves `CONNECTED`, it sends `DISCONNECTED` first. The next event
explains why. If recovery later fails, you get `FAILED` without a second `DISCONNECTED`.

Copy `ev->ssid` before returning if you need it later. On `DISCONNECTED` it names the
network you left. On `STARTED` and `NETWORK_CHANGED` it names the list's first network,
though a policy that chooses may join another first. On `JOINING` it names the network
being joined.

### Read or print the status

Use `owlink_is_connected(&wifi)` for a quick check. For details, call
`owlink_get_status(&wifi, &st)` with an `owlink_status_t` and check the result before
reading `st`. The snapshot includes the state, SSID, last failure, counters and retry
delay. Another task can watch `st.counters.radio_restarts` to detect a restart.

`owlink_get_info()` reads the IP address, signal strength, channel and access point
(BSSID) directly from the driver. If Wi-Fi switches networks between calls, these readings may
describe a different network from the snapshot.

For a serial monitor, call `owlink_status_lines(&wifi, emit, ctx)`. Your
`emit(ctx, line)` function adds the newline. The output never includes the password.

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

With several networks, the output shows the current position in the list and names
the network that failed when known. A `BSSID` line names the access point where the port
reports it. With the health probes on, a `Health` line counts the probes sent, failed and
skipped; with cooldowns on, a `Cooldown` line counts the networks cooling and the cooldowns so
far; with roaming on, a `Roaming` line counts the roams and the roam scans. See
[status lines](docs/api.md#owlink_status_lines) for optional fields and error messages.

### Keep an event history

The event callback sees each event once, as it happens. To look back later (from a CLI
command, or to log what happened before a failure), give the manager an array to keep the
latest events in:

```c
static owlink_history_entry_t history[16];   /* about 1.3 KB on a Cortex-M0+ */

(void)owlink_set_history(&wifi, history, 16U);
```

Every event gets a running number. `owlink_get_history(&wifi, after, &entry)` copies the oldest
kept event numbered after `after`, so a reader that passes the latest number it read gets each
event once, in order, and sees from the numbers how many it missed. Start a reader at
`st.counters.events - st.history_count` from `owlink_get_status()`. For a console,
`owlink_history_lines(&wifi, emit, ctx)` prints one line per event, oldest first:

```text
History     : 4 of 4 events
#1 30.2 s ago: STARTED Home
#2 30.1 s ago: JOINING Home
#3 10.1 s ago: FAILED Home, JOIN_TIMEOUT (code 0), retry in 1.0 s
#4 9.0 s ago: JOINING Phone
```

The array stays yours: the manager writes to it under its lock until you set another one or
pass a count of 0. See [the event history](docs/api.md#owlink_set_history).

### Configure timeouts and retries

Pass `NULL` as the third argument to `owlink_init()` to use the defaults. To change
one setting, fill an `owlink_config_t` with `owlink_config_defaults(&cfg)`, edit the
field, then pass `&cfg` instead.

| Setting | Default | What it controls |
| --- | ---: | --- |
| `poll_period_ms` | 50 ms | Time between link checks |
| `start_timeout_ms` | 5 s | Time for the interface to come up |
| `join_timeout_ms` | 20 s | Time to join and get an IP address |
| `recovery_timeout_ms` | 20 s | Time for the driver to restore a lost connection |
| `backoff_base_ms` | 1 s | Initial retry delay before jitter |
| `backoff_max_ms` | 30 s | Maximum nominal retry delay |
| `jitter_pct` | 50% | Random variation around the nominal delay |
| `restart_after_failures` | 5 | Failures that count toward a radio restart. Set to 0 to disable. |
| `leave_timeout_ms` | 300 ms | Time to let the previous connection close. Set to 0 to skip. |
| `select` | list order | How each join chooses its network: `OWLINK_SELECT_ORDER`, `OWLINK_SELECT_STRONGEST` or `OWLINK_SELECT_SEEN` |
| `prefer_last` | off | Try the network that last connected first |
| `scan_timeout_ms` | 10 s | The longest scan before a join |
| `health_period_ms` | 0 (off) | Time between [health probes](#checking-traffic) while connected |
| `health_timeout_ms` | 5 s | How long a probe waits for its reply |
| `health_failures` | 2 | Failed probes in a row before a rejoin |
| `health_target` | 0.0.0.0 | The address to ping. 0.0.0.0 means the gateway. |
| `scan_bssid` | off | After a scan, join the chosen network's strongest access point by its BSSID |
| `cooldown_ms` | 0 (off) | How long a network that keeps failing is [skipped](#several-networks) |
| `cooldown_failures` | 3 | Failed joins in a row before a cooldown |
| `roam_rssi_dbm` | 0 (off) | [Roam](#roaming) when the signal reads below this (in dBm) twice in a row |
| `roam_check_ms` | 5 s | Time between signal reads for it |
| `roam_scan_ms` | 0 (off) | Roam scans this often while connected, whatever the signal |
| `roam_scan_min_ms` | 60 s | The least time between two roam scans |
| `roam_margin_db` | 8 dB | How much stronger another access point must read |
| `roam_scope` | same SSID | `OWLINK_ROAM_SAME_SSID`, or `OWLINK_ROAM_LIST` to roam to any network of the list |
| `inet_period_ms` | 0 (off) | Time between [internet checks](#checking-the-internet) while connected |
| `inet_kind` | DNS | `OWLINK_INET_DNS`, a DNS query, or `OWLINK_INET_HTTP`, an HTTP GET |
| `inet_host` | none | The name to resolve, or the HTTP server (a name or a dotted IPv4 address) |
| `inet_path` | none | The path to GET, from `/` |
| `inet_port` | 80 | The HTTP server's port |
| `inet_status` | 204 | The HTTP status that passes |
| `inet_dns_server` | 0.0.0.0 | The DNS server to ask. 0.0.0.0 means the one DHCP gave. |
| `inet_timeout_ms` | 5 s | How long a whole check may take |
| `inet_failures` | 2 | Failed checks in a row before `INTERNET_DOWN` |
| `inet_rejoin` | off | At that limit, rejoin with `NO_TRAFFIC` instead |

Use positive timeouts except where the table allows zero. Keep the base delay at or
below the maximum and jitter at or below 100%. With the health probes on, keep their
timeout below their period and `health_failures` at 1 or more, and with cooldowns on,
`cooldown_failures` at 1 or more; with roaming on, `roam_rssi_dbm` at 0 or below,
`roam_check_ms` above 0 with it, and `scan_timeout_ms` above 0; with the internet check on, a
valid host (and for HTTP a path, a port and a status from 100 to 599), its timeout below its
period and `inet_failures` at 1 or more. Invalid settings return `OWLINK_ERR_CONFIG`; health
probes on a port that can't ping, the internet check on a port that can't run it, and
`scan_bssid` or roaming on a port that can't join a BSSID or scan (the UNO R4), return
`OWLINK_ERR_UNSUPPORTED`. SSIDs must
be 1 to 32 bytes and passwords at most 64 bytes.

### Checking traffic

Wi-Fi can stay connected even when packets stop getting through. The manager can check
for that itself, and your application can add its own checks.

**Let the manager ping the gateway.** Set `health_period_ms`, for example to 30000, and
while connected the manager pings the router every 30 s through the port. Two failed pings
in a row (`health_failures`) make it disconnect and rejoin with `NO_TRAFFIC`, which counts
toward a radio restart. A reply resets that count, as a traffic OK report does.

```c
owlink_config_t cfg;
(void)owlink_config_defaults(&cfg);
cfg.health_period_ms = 30000U;          /* ping the gateway every 30 s */
owlink_result_t result = owlink_init(&wifi, &port, &cfg, WIFI_SSID, WIFI_PASSWORD);
```

Every port can ping, with conditions. On the Pico SDK it needs `LWIP_RAW` in `lwipopts.h`.
On the UNO R4 it needs bridge firmware 0.5.0 or later (below that every ping is skipped), and
each ping holds `loop()` for about a second. MicroPython needs a build with `socket.SOCK_RAW`.
See [the ports](docs/ports.md) and [health probes](docs/api.md#health-probes).

**Check a service yourself.** A ping shows that the link to the router carries traffic, and
the [internet check](#checking-the-internet) that the internet answers. To check a service the
device needs, use your application's own requests. If it already
sends requests to a local device, use the replies. Otherwise, send a DNS query or an HTTP
request to a reliable local service. Give each request a timeout. A writable socket alone
doesn't tell you whether you got a reply.

OpenWiFiLink leaves the request and its timeout to your application. **Keep polling
while you wait.** Use a separate task for a blocking request, or start the request
in one pass through the loop and check for a reply on later passes.

Save the connection number when you send the request.

```c
owlink_status_t st;
if (owlink_get_status(&wifi, &st) == OWLINK_OK && st.connection != 0U)
{
  /* Save st.connection with the request before sending it. */
}
```

When the request finishes, pass that saved number and the outcome to a helper like this.

```c
static owlink_result_t report_reply(uint32_t connection, bool received)
{
  if (received)
  {
    return owlink_report_traffic_ok(&wifi, connection);
  }
  return owlink_report_no_traffic(&wifi, connection);
}
```

- If the manager returns `OWLINK_ERR_STALE` or `OWLINK_ERR_NOT_CONNECTED`, discard
  the result. Start a fresh check once connected, even if the SSID hasn't changed.
- The next due poll uses the latest accepted report. A timeout reported as
  `NO_TRAFFIC` makes the manager disconnect, wait and retry. With a list, it tries
  the next network. Repeated failures can restart the radio.
- Report successful replies too. After a traffic failure, the manager needs a
  successful report to reset the count toward a radio restart.

Choose a local service you expect to answer. If you rely on a public server, an
internet outage can make the manager repeatedly disconnect from a working LAN.
See [traffic reports](docs/api.md#owlink_report_no_traffic) for timing and lock errors.

### Checking the internet

A ping of the gateway shows that the link to the router works, not that the internet beyond it
does. A dead upstream link, a DNS server that doesn't answer or a hotel's captive portal all pass
it. Set `inet_period_ms` and the manager checks the internet itself while connected: a DNS query
for `inet_host`, or an HTTP GET of `inet_path` from it that passes on `inet_status` (204 by
default, as Google's connectivity check answers).

```c
owlink_config_t cfg;
(void)owlink_config_defaults(&cfg);
cfg.inet_period_ms = 60000U;                  /* check the internet every minute */
cfg.inet_kind = (uint8_t)OWLINK_INET_HTTP;
cfg.inet_host = "connectivitycheck.gstatic.com";
cfg.inet_path = "/generate_204";
owlink_result_t result = owlink_init(&wifi, &port, &cfg, WIFI_SSID, WIFI_PASSWORD);
```

Two failed checks in a row (`inet_failures`) raise `INTERNET_DOWN`, and the station stays
connected: rejoining doesn't fix an outage upstream or a portal. The next pass raises
`INTERNET_UP`; the first pass of each connection does too. `status.inet_state` says `UNKNOWN`,
`OK` or `DOWN`, and `inet_code` the latest result (an HTTP status, a DNS RCODE, or -1 no answer,
-2 no address, -3 a malformed reply). Set `inet_rejoin` to make the limit rejoin with
`NO_TRAFFIC` instead, as the health probes do. A pass also proves the connection, as a traffic
OK report does.

The Pico SDK (with `LWIP_UDP`, and `LWIP_TCP` for HTTP), arduino-pico, ESP-IDF and Arduino ESP32
ports and the MicroPython board links can run it; the UNO R4 can't. See
[Internet probe](docs/api.md#internet-probe) and [the ports](docs/ports.md#internet-probes).

### Several networks

Use `owlink_init_networks()` in place of `owlink_init()` to try up to 255 networks.

```c
static const owlink_network_t networks[] = {
  {"Home", "home-pass"},
  {"Phone", "phone-pass"}
};
owlink_result_t result = owlink_init_networks(&wifi, &port, NULL, networks, 2U);
```

The manager tries Home first. If joining fails or you report no traffic, it tries
Phone next, then wraps back to Home. After an ordinary link loss, it retries the
same network first. Stopping the manager resets the list to the first entry.

To join the strongest network in range instead, choose a policy in the configuration.
The manager then scans before it chooses, on the ports that can scan
([docs/ports.md](docs/ports.md)).

```c
owlink_config_t cfg;
(void)owlink_config_defaults(&cfg);
cfg.select = (uint8_t)OWLINK_SELECT_STRONGEST;   /* scan, then the strongest network seen */
owlink_result_t result = owlink_init_networks(&wifi, &port, &cfg, networks, 2U);
```

`owlink_get_scan_entry()` reads the scan's results, for a log or a list of networks to
show. See [Which network gets tried next?](#which-network-gets-tried-next) and
[Choosing the network](docs/api.md#choosing-the-network).

To pin a network to one access point, pass its BSSID beside the list with
`owlink_init_networks_bssid()`; an all-zero entry leaves that network unpinned. To join the
strongest access point a scan saw instead, set `scan_bssid` with `STRONGEST` or `SEEN`. Both
need a port that can join a BSSID, which every port but the UNO R4 can. See
[Pinned access points](docs/api.md#pinned-access-points).

```c
static const owlink_bssid_t pins[] = {
  {{0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U}},   /* Home: this access point only */
  {{0U, 0U, 0U, 0U, 0U, 0U}}                      /* Phone: any */
};
owlink_result_t result = owlink_init_networks_bssid(&wifi, &port, NULL, networks, pins, 2U);
```

To stop trying a network that keeps failing (a wrong password, an access point switched off)
at every round, set `cooldown_ms`. After `cooldown_failures` failed joins in a row, the network
is skipped for that long while another network is available; when every network is cooling,
the one whose cooldown ends soonest goes next, so the manager never waits longer than its
backoff. `owlink_get_network_state()` shows a network's failures and its cooldown. See
[Cooldown](docs/api.md#cooldown).

Keep the arrays and their strings alive and unchanged while the manager uses them.
Static arrays work well. See [list validation](docs/api.md#owlink_init_networks)
for the errors returned by an empty list or invalid credentials.

### Changing the network

Call `owlink_set_network(&wifi, ssid, password)` to switch to one network, or
`owlink_set_networks()` to replace the whole list (`owlink_set_networks_bssid()` with pins).

**When does the switch happen?** The manager saves your request and applies it the next
time `owlink_poll()` is due. If you send several requests before then, the last one
the manager accepts wins.

- If the manager is running, it calls `leave()` and sends `DISCONNECTED` if it was
  connected. It then sends `NETWORK_CHANGED` and enters `STARTING` for the new network.
  Retry delays and recovery steps start over. The counters keep their values.
- If the manager is idle, it updates the configuration without sending an event.
- If a stop or start is also pending, the manager applies the change as part of that
  operation. A start uses the new network.

**When can I reuse the old buffers?** The manager stores pointers to your SSID, password,
network list and pins. Keep both the current and pending configurations intact until
`owlink_get_status()` succeeds and reports `network_change_pending == false`. You can
then reuse any old buffers that the new configuration doesn't use. If several tasks
change networks, coordinate them so each task knows which buffers are still in use.

`OWLINK_OK` means the manager saved your request. It also saves the request if it returns
`OWLINK_ERR_UNLOCK`. Invalid input or `OWLINK_ERR_LOCK` leaves any earlier request in place.

See the [API reference](docs/api.md#owlink_set_network) for error codes and the timing
of requests made from callbacks or driver functions.

### Roaming

A station stays on the access point it joined, however weak it gets. Roaming moves it to a
stronger one while connected. Set `roam_rssi_dbm` to scan when the signal reads below it twice
in a row, `roam_scan_ms` to scan at that period, or both:

```c
owlink_config_t cfg;
(void)owlink_config_defaults(&cfg);
cfg.roam_rssi_dbm = -75;                 /* a roam scan when the signal reads below -75 dBm */
owlink_result_t result = owlink_init(&wifi, &port, &cfg, SSID, PASSWORD);
```

After the scan, the manager moves to the strongest access point of the network that reads at
least `roam_margin_db` (8 dB) stronger than the current one: it leaves, then joins that access
point by its BSSID. The station is offline for that join and its DHCP (about 5 s on a Pico W),
and the events show it as `DISCONNECTED` and `JOINING` with the reason `ROAMING`. Roam scans
come at least `roam_scan_min_ms` (60 s) apart and never during a health or internet probe, and
traffic pauses while the radio scans. If the new access point fails, the manager rejoins the network it left. With
`roam_scope` set to `OWLINK_ROAM_LIST` it may also move to another network of the list.

Roaming needs a port that can scan and join a BSSID: the Pico SDK, ESP-IDF, Arduino ESP32 and
arduino-pico ports, not the UNO R4 or the MicroPython board links. See
[Roaming](docs/api.md#roaming).

### Keep the networks in storage

The store saves the networks (4 by default, 1 to 8 with the build-wide
`OWLINK_STORE_NETWORKS_MAX`, 2 on the UNO R4 WiFi), the whole configuration and the
application's own values to the board's own storage, and loads them at boot; a power cut in the
middle of a save loses nothing. While nothing is saved, the manager runs on the application's
defaults, which the store never saves by itself:

```c
static owlink_store_t store;
static owlink_store_data_t data;   /* the manager borrows it: keep it static */

static owlink_result_t app_owlink_store_load_default(void *user, owlink_store_data_t *out)
{
  static const owlink_network_t networks[1] = {{"MyNetwork", "MyPassword"}};
  (void)user;
  return owlink_store_data_fill(out, networks, NULL, 1U, NULL);
}

/* At boot: OWLINK_OK is a saved record, OWLINK_ERR_NO_ENTRY the defaults. */
owlink_result_t result = owlink_store_open(&store, &backend, app_owlink_store_load_default,
                                           NULL, &data);
/* With a configuration of its own: data.has_config ? &data.config : &app_config */
result = owlink_init_networks_bssid(&wifi, &port, &data.config, data.networks, data.bssids,
                                    data.count);
/* Later, new credentials: */
result = owlink_store_save(&store, networks, NULL, count, &cfg);
```

The backend comes from the platform: `owlink_store_pico_flash()` on the Pico SDK (two flash
sectors; link `owlink_store_pico`), `owlink_store_nvs()` on ESP-IDF (NVS, encrypted when the
partition is), and `owlink_store_arduino()` on the ESP32 core, arduino-pico and the UNO R4; an
application can write one for an SD card, an SPI flash or an FRAM. A save blocks for the
storage (about 45 ms on a Pico W), so the application calls it, never `owlink_poll()`. A record
holds key/value pairs beside the networks (`owlink_store_read_values()`, `owlink_store_edit()`),
saved with them in one write. See [docs/storage.md](docs/storage.md).

### Provision a network

The provisioning handler (`src/extensions/provisioning/owlink_prov.h`) lets a person give the board
a network: from a phone, through the board's own access point and a setup page that pops up (a
dropdown of the networks it found, a password, **Connect**), or from a computer, over Improv Wi-Fi
on a serial port (`tools/owlink_improv.py`, or a browser page that speaks Improv). The board tries
the network and saves it through the store only when it joins; a wrong one changes nothing. A
session starts when the application calls `owlink_prov_start()` (when nothing is saved, or on a
button), or after a set time without a connection. The handler is polled right after the manager, in
the same loop:

```c
for (;;)
{
  (void)owlink_poll(&wifi);
  (void)owlink_prov_poll(&prov);
}
```

The page can ask for the application's own settings (fields such as a device name or an MQTT
server, checked by the application's callback and saved with the network, read back with
`owlink_prov_value()`), lists the saved networks with **Up**, **Down**, **Forget** and
**Forget all**, and takes the application's title, colours, logo and texts (every text
replaceable, English built in). Each platform has a port (`owlink_prov_pico_port()`,
`owlink_prov_esp_idf_port()`, `owlink_prov_arduino_port()`) and ready serial ports for Improv. See
[docs/provisioning.md](docs/provisioning.md).

### MicroPython

Enable the interface before calling `link_for()`. This example runs the manager
as the main asyncio task.

On a Pico W or Pico 2 W, copy the modules compiled: the board can't compile `owlink.py` in its
heap (a `MemoryError`). `pip install mpy-cross`, then `mpy-cross owlink.py` gives `owlink.mpy`
(the same for `owlink_store.py` and `owlink_prov.py`); copy the `.mpy` files with `mpremote cp`.

```python
import asyncio
import network
import owlink

wlan = network.WLAN(network.STA_IF)
wlan.active(True)
networks = [("Home", "home-pass"), ("Phone", "phone-pass")]
wifi = owlink.OWLink(owlink.link_for(wlan), networks=networks)
wifi.set_event_cb(lambda ev: print(owlink.EVENT_NAMES[ev.id], ev.ssid))
wifi.start()
asyncio.run(owlink.run(wifi))
```

If your application already runs an asyncio loop, use
`asyncio.create_task(owlink.run(wifi))` inside it instead of `asyncio.run()`.
Only one task should poll. Keep requests and traffic reports on the same loop
because the MicroPython manager has no lock.

- **Without asyncio**, call `wifi.poll()` in your loop and wait the number of
  milliseconds it returns.
- **To stop Wi-Fi**, call `wifi.stop()` and let the manager poll again. Cancelling
  the task alone stops polling and leaves the connection as it was. A blocking
  driver call, such as a radio restart, can delay other asyncio tasks.
- **For one network**, pass `owlink.OWLink(owlink.link_for(wlan), ssid, password)`.
  Use `None` for an open network. The manager checks lengths in UTF-8 bytes and
  rejects embedded NUL characters. It copies lists of 1 to 255 entries.
- **To pin a network**, give its entry a third item, the access point's BSSID as 6 bytes
  (`None`: no pin): `("Home", "home-pass", bytes([2, 0x11, 0x22, 0x33, 0x44, 0x55]))`. The
  board links join it; a link that can't raises `ValueError`. `scan_bssid=True` is accepted
  and does nothing on the board links, which can't scan.
- **To change networks**, call `wifi.set_network(ssid, password)` or
  `wifi.set_networks(networks)`. The `wifi.ssid` property is read-only.
- **To check status**, use `wifi.status()` or print each line from
  `owlink.status_lines(wifi)`. Report traffic with `wifi.report_traffic_ok(connection)`
  or `wifi.report_no_traffic(connection)`.
- **For health probes**, pass `health_period_ms=30000` (and `health_timeout_ms`,
  `health_failures`, `health_target=(a, b, c, d)` as in C). The board links ping over a
  raw socket, where the MicroPython build has `socket.SOCK_RAW`; on a link without one,
  `health_period_ms` raises `ValueError`.
- **Choosing the network**: `select=owlink.SELECT_STRONGEST` and `SELECT_SEEN` need a link
  that can scan. The board links can't, because `wlan.scan()` blocks, so those policies go in
  list order there. `prefer_last=True` works on every link.
- **For an event history**, call `wifi.set_history(16)` (a count from 0 to 65535, else
  `ValueError`: the twin keeps its own list); `wifi.get_history(after)` returns a dict per event,
  or `None`, and `owlink.history_lines(wifi)` the text lines. Start a reader at
  `(st["counters"]["events"] - st["history_count"]) & 0xFFFFFFFF`, and mask the numbers you
  compute with `& 0xFFFFFFFF` (Python integers don't wrap).
- **For cooldowns**, pass `cooldown_ms` (at most 2^28 ms) and `cooldown_failures` as in C.
  `wifi.get_network_state(i)` returns a dict with `failures`, `cooling` and
  `cooldown_left_ms`, or `None` past the list.
- **Roaming** takes the C keywords (`roam_rssi_dbm`, `roam_check_ms`, `roam_scan_ms`,
  `roam_scan_min_ms`, `roam_margin_db`, and `roam_scope=owlink.ROAM_SAME_SSID` or
  `owlink.ROAM_LIST`; the timers at most 2^28 ms). It needs a link that scans and joins a
  BSSID, so on the board links, which can't scan, it raises `ValueError`.
- **The internet check** takes the C keywords (`inet_period_ms`, `inet_kind=owlink.INET_DNS` or
  `owlink.INET_HTTP`, `inet_host`, `inet_path`, `inet_port`, `inet_status`,
  `inet_dns_server=(a, b, c, d)`, `inet_timeout_ms`, `inet_failures`, `inet_rejoin`). The board
  links run it over non-blocking sockets where the build has `socket` and `select.poll()`;
  else it raises `ValueError`. The events are `owlink.EVENT_INTERNET_UP` and
  `EVENT_INTERNET_DOWN`, and `wifi.status()["inet_state"]` is `owlink.INTERNET_UNKNOWN`,
  `INTERNET_OK` or `INTERNET_DOWN`.

#### Board-specific behavior

After disconnecting, the manager gives the old connection up to `leave_timeout_ms`
to close before trying another join. If the driver still reports the old connection,
the manager waits for it to disappear before accepting the new one. This also applies
when you change only the password. If it never disappears, the join times out.

**ESP32.** MicroPython 1.22 and later can keep showing the previous failure code
during a new connection attempt. The driver can't distinguish a repeated failure
from that old code. For example, entering the same wrong password twice can produce
`JOIN_TIMEOUT (code 202)` on the second attempt.

**Health probes.** On the Pico W, while a probe waits for its reply, the board doesn't
answer pings: MicroPython's raw socket takes every ICMP packet, for at most
`health_timeout_ms` per period. A ping that arrives first takes the socket's one slot, and
the probe then fails; the default `health_failures` of 2 absorbs that. When `sendto()`
raises `ENOMEM`, the probe counts as skipped, even where lwIP's send failed for memory. The
ESP32 keeps answering pings during a probe.

**Pico W.** Use MicroPython 1.25 or later: from 1.24 the driver can verify that DHCP assigned an
address after each join (earlier versions can report `CONNECTED` with an old address), and before
1.25 `WLAN.active()` reads the link's state, so the link sees an active station that hasn't joined
as off. If you use a static IP, set it again on `RADIO_RESTARTED` because a radio restart enables
DHCP. See the [Pico W port](docs/ports.md#pico-w).

## Locks and waking (RTOS)

Choose one task to call `owlink_poll()`. Two optional features help when you use an RTOS.

| If you need to… | Use |
| --- | --- |
| Read status or send requests from other tasks | A mutex to protect the manager |
| React to Wi-Fi events before the next scheduled poll | A wake hook to signal the polling task |

If one bare-metal loop handles everything, you can skip both.

### Share the manager between tasks

1. Call `owlink_init()` or `owlink_init_networks()` first. Initialisation clears any previous lock.
2. From a running task, call `owlink_set_lock(&wifi, fn, arg)` with your mutex adapter.
3. Check for `OWLINK_OK` before letting other tasks use the manager.

**Why does the scheduler need to be running?** `owlink_set_lock()` immediately takes
and releases the mutex to test it. On ThreadX, you can create the mutex in
`tx_application_define()`, but install it at the start of the polling thread.
On ESP-IDF, `app_main()` already runs in a task.

A regular mutex is enough. The manager releases it before calling the driver or your
event callback. If you write your own adapter, `fn(arg, true)` waits for the mutex and
`fn(arg, false)` releases it. Return `true` on success. Never take this mutex from an
interrupt.

### Wake the polling task early

Without a wake hook, the manager checks for changes at the next scheduled poll
(every 50 ms by default). With a hook, the polling task can respond sooner.

1. The port detects a change, such as a new IP address, and calls your wake hook.
2. The hook signals the polling task and returns immediately. Use a task notification,
   semaphore or event flag appropriate for the context where the hook runs.
3. The polling task calls `owlink_wake(&wifi)` so the next `owlink_poll(&wifi)` runs
   immediately. If the wait simply timed out, the task can poll directly.

**Call `owlink_wake()` from the polling task.** It can wait for the manager's mutex.
The wake hook must never block or take that mutex.

The [ESP-IDF hook](docs/ports.md#owlink_esp_idf_set_wake) runs in the event-loop task.
On the [Pico W](docs/ports.md#owlink_pico_w_set_wake), the execution context depends
on the cyw43 architecture you selected.

### FreeRTOS example on Pico W

This excerpt uses [OpenRTOSAL](https://github.com/thesourcebuild/OpenRTOSAL) with
`pico_cyw43_arch_lwip_sys_freertos`. Call this helper from the polling task after
`owlink_init()` succeeds. It returns only if setup fails. See the
[complete example](examples/pico/freertos/main.c)
for board setup and task creation.

```c
static owlink_result_t run_wifi_task_loop(void)
{
  static rtosal_freertos_mutex_t mutex;
  owlink_result_t result = owlink_set_lock(&wifi, rtosal_freertos_lock,
                                           rtosal_freertos_mutex_create_static(&mutex));
  if (result != OWLINK_OK)
  {
    printf("Wi-Fi lock failed: %s\n", owlink_result_name(result));
    return result;
  }

  cyw43_arch_enable_sta_mode();
  TaskHandle_t self = rtosal_freertos_wake_self();
  if (self == NULL || owlink_pico_w_set_wake(rtosal_freertos_wake, self) != OWLINK_OK)
  {
    printf("Wi-Fi will use timed polling only\n");
  }

  result = owlink_start(&wifi);
  if (result != OWLINK_OK)
  {
    printf("Wi-Fi start failed: %s\n", owlink_result_name(result));
    return result;
  }

  for (;;)
  {
    uint32_t wait_ms = owlink_poll(&wifi);
    if (rtosal_freertos_wait(wait_ms))
    {
      (void)owlink_wake(&wifi);
    }
  }
}
```

The task waits inside `rtosal_freertos_wait()`. A notification ends the wait early.
For notifications on Pico W, enable `LWIP_NETIF_EXT_STATUS_CALLBACK` in `lwipopts.h`.

### Handle lock failures

| When it fails | What happens |
| --- | --- |
| Installing the mutex | `owlink_set_lock()` returns `OWLINK_ERR_LOCK` if either half of the test fails. The previous lock stays in place. A failed release may leave the new mutex locked. |
| Taking the mutex during normal use | `OWLINK_ERR_LOCK` means the manager skipped the operation. Any earlier request stays pending. |
| Releasing the mutex during normal use | `OWLINK_ERR_UNLOCK` means the mutex state is unknown. The operation may already have succeeded. Check before retrying. |

If the manager can't take the mutex, `owlink_get_status()` clears the output,
`owlink_status_lines()` prints `Status      : unavailable (lock)`, and
`owlink_is_connected()` returns false. Use `owlink_get_status()` and check its return
code to distinguish a lock failure from a lost connection.

`owlink_poll()` returns a wait time. Check `status.counters.lock_failures` for errors
in the polling task. If the first lock attempt fails, the manager skips that step and
keeps any wake request. Pending traffic reports and network changes survive a failed
lock attempt. If the driver already finished a join, leave or radio restart, the next
due poll retries only the state update. It won't repeat the driver call.

### Use OpenRTOSAL with your build

The `lib/OpenRTOSAL` submodule provides adapters for FreeRTOS, CMSIS-RTOS2, ThreadX,
Zephyr, POSIX threads and Win32. See the [adapter guides](https://github.com/thesourcebuild/OpenRTOSAL/tree/main/docs)
for setup on each platform.

| Build system | Setup |
| --- | --- |
| CMake | Add `lib/OpenRTOSAL` with `add_subdirectory()`. Link `rtosal_<name>` to one compiled target so the adapter uses that target's RTOS configuration. |
| ESP-IDF | Add `lib/OpenRTOSAL` to `EXTRA_COMPONENT_DIRS` and declare `REQUIRES OpenRTOSAL`. |
| Manual build | Compile `lib/OpenRTOSAL/src/rtosal_<name>.c` and add `lib/OpenRTOSAL/src` to the include path. |

The Arduino library and PlatformIO package don't use OpenRTOSAL.

- **FreeRTOS.** Use `rtosal_freertos_mutex_create_static()` for storage you provide or
  `rtosal_freertos_mutex_create_heap()` for heap allocation. Both return `NULL` on failure.
- **POSIX and Win32.** Create the mutex with the OpenRTOSAL helpers. The adapters
  can't use a raw `pthread_mutex_t` or `SRWLOCK`.
- **ThreadX, Zephyr, POSIX and Win32.** Check that the wake object exists before
  entering the loop. Waiting on `NULL` returns immediately and makes the task spin.

## Port contract (`owlink_port_t`)

A port connects OpenWiFiLink to your platform's Wi-Fi driver. The manager handles
timeouts and retries. The port starts driver operations and reports what happened.

### Required callbacks

Implement the seven required callbacks. If any is missing, `owlink_init()` returns
`OWLINK_ERR_PORT`. The manager passes `port.ctx` as the first argument to each one.

| Callback | What to do |
| --- | --- |
| `join(ctx, ssid, password)` | Clear the previous attempt's state and start connecting. Return `true` if the attempt started. Return `false` if the driver couldn't start it. |
| `leave(ctx)` | Disconnect or cancel a pending join. Clear the state saved for that attempt. |
| `link_status(ctx, &out)` | Report the current link state using the table below. |
| `radio_restart(ctx)` | Power-cycle the radio or use the closest reset the platform supports. Bring the station interface back up. |
| `now_ms(ctx)` | Return a 32-bit millisecond counter that wraps at 2³². |
| `rand32(ctx)` | Return 32 random bits for retry jitter. |
| `info(ctx, &out)` | Fill in the IP address, RSSI, channel and BSSID where available. Set the corresponding `has_*` flags. Any task can call this function. |

**Credentials.** If the driver needs the SSID or password after `join()` returns,
copy the strings before returning. The manager can switch networks and the application
can then reuse the original buffers.

**Open networks.** A `NULL` password means an open network. If your driver can't
join one, set `port.no_open_networks = true`. The manager will reject that configuration
with `OWLINK_ERR_UNSUPPORTED` before calling `join()`.

### Optional callbacks

The scan, the probe and each internet probe are optional sets, and `join_bssid` is an optional
callback. Leave
their fields `NULL` if the driver can't do them without blocking. Supplying part of a set
returns `OWLINK_ERR_PORT`.

| Feature | Callbacks | Used for |
| --- | --- | --- |
| [Scan](docs/ports.md#scanning) | `scan_start(ctx)`, `scan_poll(ctx)`, `scan_entry(ctx, index, &out)` | The `STRONGEST` and `SEEN` policies, [roaming](docs/ports.md#roaming), and `owlink_get_scan_entry()` |
| [Probe](docs/ports.md#probes) | `probe_start(ctx, target, timeout_ms)`, `probe_read(ctx)` | The health probes |
| [DNS probe](docs/ports.md#internet-probes) | `dns_start(ctx, probe)`, `dns_read(ctx, &code)` | The internet check with `OWLINK_INET_DNS` |
| [HTTP probe](docs/ports.md#internet-probes) | `http_start(ctx, probe)`, `http_read(ctx, &code)` | The internet check with `OWLINK_INET_HTTP` |
| [BSSID join](docs/ports.md#bssid-joins) | `join_bssid(ctx, ssid, password, bssid, channel)` | Pinned networks, `scan_bssid` and roaming |

### What should `link_status()` report?

| Link state | What the driver reports |
| --- | --- |
| `OFF` | The station interface is off. |
| `DOWN` | The interface is on and disconnected, with no reported failure. |
| `JOINING` | The driver is connecting or reconnecting on its own. |
| `NO_IP` | The station has joined the network and is waiting for an IP address. |
| `UP` | The station has joined and has a valid IP address. |
| `FAILED` | The attempt failed. Fill in `reason` and the driver's error code in `raw`. |
| `LEAVING` | The driver is still disconnecting after `leave()`. Report this if the driver can detect it, until disconnection finishes or the next `join()` starts. |

If the Wi-Fi interface stays enabled after startup, report `DOWN` when disconnected
and no failure is pending. Use `OFF` only when the interface itself is disabled.

**Watch for stale connections.** After an explicit `join()`, some drivers briefly
report the previous connection or IP address. Report `UP` and return an IP
address from `info()` only once the driver confirms the new connection. Document any cases the
driver can't distinguish. Let the driver handle its own reconnects during `RECOVERING`.

### Timing and task safety

- Let the manager handle delays. Return from `join()` as soon as the attempt starts
  and report progress through `link_status()`. Document any SDK calls that block.
- The application installs the [manager's lock](#locks-and-waking-rtos). The manager
  releases it before calling the port. Protect the port's own shared data as needed.
- The supplied ports use static state and support [one manager per port](docs/ports.md#one-manager-per-port).
  For multiple interfaces, give each one its own `owlink_port_t` and store its state
  in `ctx`.

### Add a port

1. Implement the callbacks and set the open-network flag. See [Writing a port](docs/ports.md#writing-a-port)
   for the full contract and wake hook requirements.
2. Map the SDK's status codes in [src/owlink_map.c](src/owlink_map.c). Keep the mapping
   functions independent of driver state so you can test them on the host.
3. Check the numeric codes against the SDK constants with `_Static_assert`, as in
   [the Pico W port](ports/pico_w). If the SDK changes a value, the build will fail.
4. Add a row to [SCENARIOS.md](SCENARIOS.md) and a host test for the mapping.

The credential and connection checks were verified against Pico SDK 2.3.0
(cyw43-driver and lwIP), arduino-pico 6.5.0 and Arduino ESP32 core 4.0.0.
ESP-IDF includes the SSID in its connection events.

## Ports

| Port | Platform | Setup call | Details |
|---|---|---|---|
| `ports/pico_w` | the Pico SDK on the Pico W / Pico 2 W, bare metal or under FreeRTOS | `owlink_pico_w_port()`; under an RTOS also `owlink_pico_w_set_wake()` | [Pico W](docs/ports.md#pico-w) |
| `ports/esp_idf` | ESP-IDF v6.1 (FreeRTOS) | `owlink_esp_idf_create_sta_netif()`, `owlink_esp_idf_port()`, `owlink_esp_idf_set_wake()` | [ESP-IDF](docs/ports.md#esp-idf) |
| `src/owlink_arduino*` | the Arduino ESP32 core 3.0 or later, arduino-pico (Pico W / Pico 2 W), the UNO R4 WiFi | `owlink_arduino_port()` | [Arduino](docs/ports.md#arduino) |

Each port's page gives its setup and the order of its calls, which of its SDK's calls block,
where its wake hook runs, what it can't tell apart, and whether it can scan, ping, check the
internet and join a BSSID. The
setup calls return `owlink_result_t`, except `owlink_esp_idf_create_sta_netif()` (the netif,
or NULL) and `owlink_esp_idf_set_wake()` (which can't fail). The rules the ports share
(`src/owlink_map.{h,c}`) are under [Port rules](docs/ports.md#port-rules).

## Code mapping

| Source | `AUTH_FAILED` | `AP_NOT_FOUND` | `ASSOC_FAILED` | `LINK_LOST` | `DOWN` (no failure) |
|---|---|---|---|---|---|
| ESP-IDF disconnect reason | 202, 205, 15, 204 | 201, 210, 211, 212 | 203 | 200 and all others | 8 (our own leave) |
| cyw43 link code | −3 | −2 | −1 | `DOWN` while connected | 0 with no join of the port's armed |
| UNO R4 status (bridge firmware 0.6.1) | — | 1 | — | 5 | 0, 6 and the rest |

cyw43 1 is `JOINING`, 2 `NO_IP`, 3 `UP` (`NO_IP` after any join or rejoin until DHCP has
confirmed the address, see [the cyw43 join tracker](docs/ports.md#cyw43-join-tracker)); from
the port's own `join()` until `UP`, 0 is `FAILED` with `CONNECT_FAILED` (the attempt ended
without a code, see [the Pico W port](docs/ports.md#pico-w-link-and-radio)). The UNO R4's 3
is `UP` with an address and `NO_IP` without, 4 is `CONNECT_FAILED` and 255 `DRIVER_ERROR`
([UNO R4 status](docs/ports.md#uno-r4-status)). While `JOINING`, the core reads a
`LINK_LOST` as `CONNECT_FAILED`.

## Tests

From the repository root, with CMake: the C tests (the core, the port rules and the status
lines, on a fake port); the threaded test (`tests/test_owlink_threads.c`: the manager under
real threads with the host's OpenRTOSAL adapter, Win32 or pthread: the wake's latency and
the lock under four threads; it needs `lib/OpenRTOSAL`); the lwIP probe modules against lwIP's
own headers and a fake of its calls (`tests/test_owlink_lwip.c`: lwIP from `OWLINK_LWIP_DIR`, by
default the Pico SDK's; set `OWLINK_REQUIRE_L01` to make a missing one an error instead of a
skipped test); the socket probe modules against local servers (`tests/test_owlink_sockets.c`,
on Linux and other POSIX hosts); the store on a fake storage (`tests/test_owlink_store.c`, also
built at 2 and 8 networks); provisioning with the real manager on fakes
(`tests/test_owlink_prov.c`, built again with `OWLINK_DEBUG_PROV_TRACE`, without fields or
network editing, and with the UNO R4's switches), the ring under two threads
(`tests/test_owlink_ring.c`), and the setup page's interfaces (`tests/test_owlink_prov_lwip.c`
against lwIP's headers, and `tests/test_owlink_prov_sockets.c` on real sockets, on Linux); and
the MicroPython twin's tests under Python 3 when one is found and under MicroPython's unix
port when `micropython` is on the PATH.

```sh
cmake --preset desktop
cmake --build --preset desktop
ctest --preset desktop
```

The C tests without CMake (this builds `test_owlink` only, not the threaded test):

```sh
mkdir -p build && gcc -std=gnu99 -Wall -Wextra -Wundef -Werror -Isrc tests/test_owlink.c \
    src/owlink.c src/owlink_radio.c src/owlink_scan.c src/owlink_select.c src/owlink_health.c \
    src/owlink_roam.c src/owlink_inet.c src/owlink_history.c src/owlink_map.c src/owlink_status.c \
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
