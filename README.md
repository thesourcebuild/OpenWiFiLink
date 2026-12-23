# OpenWiFiLink: Embedded Wi-Fi connection manager

One state machine owns the station's Wi-Fi connection: it joins, backs off with jitter after
a failure, waits for the driver's own recovery, and restarts the radio after repeated
failures that a restart can help with. It never reboots the board. Nothing else in the
firmware reconnects, so there is one owner.

With a list of networks it moves to the next one when a join fails. When the application's
own check sees no traffic on a link that still reports connected, it rejoins, and a hung
driver that keeps "connecting" still reaches the radio restart. The network can be changed
while it runs.

- **Core:** `src/owlink.{h,c}` and `src/owlink_result.h` (the result codes), plain C99 with
  static memory (MISRA C:2012 rules 15.5 and 17.2: one `return` per function, no
  recursion). Runs from a bare-metal superloop or an RTOS task.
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
- **Docs:** [docs/api.md](docs/api.md), each function with its results and rules;
  [docs/ports.md](docs/ports.md), each port's setup and limits, and writing a port.

What changed in each version, and how to upgrade: [CHANGELOG.md](CHANGELOG.md).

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
| [examples/micropython/asyncio_basic.py](examples/micropython/asyncio_basic.py) | MicroPython on Pico W / Pico 2 W, ESP32 | copy `micropython/owlink.py` and your `wifi_credentials.py` to the board, then `mpremote run asyncio_basic.py` (or save the example there as `main.py`); it also checks traffic with an HTTP `HEAD` to a LAN server |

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
| `JOINING` | `join_timeout_ms` over | `BACKOFF`, `leave()` | `FAILED` | `DHCP_TIMEOUT` if `NO_IP`; else the reason a `JOINING` reading carries (a failure this attempt met while the platform retries by itself); else `JOIN_TIMEOUT` |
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
| `JOINING` | The driver started a connection attempt. |
| `CONNECTED` | Wi-Fi has an IP address. You can send traffic. |
| `DISCONNECTED` | The connection went down. Stop sending traffic. |
| `LINK_INTERRUPTED` | The link or IP address was lost. The driver has time to recover. |
| `FAILED` | Check `reason`, the driver code in `raw`, and the retry delay in `retry_ms`. |
| `RADIO_RESTARTED` | The radio has restarted. Restore any settings the restart cleared. |
| `INTERFACE_OFF` | The retry delay expired, but the interface is still off. |
| `NETWORK_CHANGED` | The manager switched to the new configuration. |
| `STOPPED` | The manager has stopped. |

When the manager leaves `CONNECTED`, it sends `DISCONNECTED` first. The next event
explains why. If recovery later fails, you get `FAILED` without a second `DISCONNECTED`.

Copy `ev->ssid` before returning if you need it later. On `DISCONNECTED` it names the
network you left. On `STARTED` and `NETWORK_CHANGED` it names the network to try first.

### Read or print the status

Use `owlink_is_connected(&wifi)` for a quick check. For details, call
`owlink_get_status(&wifi, &st)` with an `owlink_status_t` and check the result before
reading `st`. The snapshot includes the state, SSID, last failure, counters and retry
delay. Another task can watch `st.counters.radio_restarts` to detect a restart.

`owlink_get_info()` reads the IP address, signal strength and channel directly from
the driver. If Wi-Fi switches networks between calls, these readings may describe a
different network from the snapshot.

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
the network that failed when known. See [status lines](docs/api.md#owlink_status_lines)
for optional fields and error messages.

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

Use positive timeouts except where the table allows zero. Keep the base delay at or
below the maximum and jitter at or below 100%. Invalid settings return
`OWLINK_ERR_CONFIG`. SSIDs must be 1 to 32 bytes and passwords at most 64 bytes.

### Checking traffic

Wi-Fi can stay connected even when packets stop getting through. If your application
already sends requests to a local device, use the replies to check the connection.
Otherwise, send a DNS query or an HTTP request to a reliable local service. Give each
request a timeout. A writable socket alone doesn't tell you whether you got a reply.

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

Keep the array and its strings alive and unchanged while the manager uses them.
A static array works well. See [list validation](docs/api.md#owlink_init_networks)
for the errors returned by an empty list or invalid credentials.

### Changing the network

Call `owlink_set_network(&wifi, ssid, password)` to switch to one network, or
`owlink_set_networks()` to replace the whole list.

**When does the switch happen?** The manager saves your request and applies it the next
time `owlink_poll()` is due. If you send several requests before then, the last one
the manager accepts wins.

- If the manager is running, it calls `leave()` and sends `DISCONNECTED` if it was
  connected. It then sends `NETWORK_CHANGED` and enters `STARTING` for the new network.
  Retry delays and recovery steps start over. The counters keep their values.
- If the manager is idle, it updates the configuration without sending an event.
- If a stop or start is also pending, the manager applies the change as part of that
  operation. A start uses the new network.

**When can I reuse the old buffers?** The manager stores pointers to your SSID, password
and network list. Keep both the current and pending configurations intact until
`owlink_get_status()` succeeds and reports `network_change_pending == false`. You can
then reuse any old buffers that the new configuration doesn't use. If several tasks
change networks, coordinate them so each task knows which buffers are still in use.

`OWLINK_OK` means the manager saved your request. It also saves the request if it returns
`OWLINK_ERR_UNLOCK`. Invalid input or `OWLINK_ERR_LOCK` leaves any earlier request in place.

See the [API reference](docs/api.md#owlink_set_network) for error codes and the timing
of requests made from callbacks or driver functions.

### MicroPython

Enable the interface before calling `link_for()`. This example runs the manager
as the main asyncio task.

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
  rejects embedded NUL characters. It copies lists of 1 to 255 pairs.
- **To change networks**, call `wifi.set_network(ssid, password)` or
  `wifi.set_networks(networks)`. The `wifi.ssid` property is read-only.
- **To check status**, use `wifi.status()` or print each line from
  `owlink.status_lines(wifi)`. Report traffic with `wifi.report_traffic_ok(connection)`
  or `wifi.report_no_traffic(connection)`.

#### Board-specific behavior

After disconnecting, the manager gives the old connection up to `leave_timeout_ms`
to close before trying another join. If the driver still reports the old connection,
the manager waits for it to disappear before accepting the new one. This also applies
when you change only the password. If it never disappears, the join times out.

**ESP32.** MicroPython 1.22 and later can keep showing the previous failure code
during a new connection attempt. The driver can't distinguish a repeated failure
from that old code. For example, entering the same wrong password twice can produce
`JOIN_TIMEOUT (code 202)` on the second attempt.

**Pico W.** Use MicroPython 1.24 or later so the driver can verify that DHCP assigned
an address after each join. Earlier versions can report `CONNECTED` with an old
address. If you use a static IP, set it again on `RADIO_RESTARTED` because a radio
restart enables DHCP. See the [Pico W port](docs/ports.md#pico-w).

## Locks and waking (RTOS)

The core and the Wi-Fi ports know no RTOS. On bare metal, one superloop polls and nothing
else is needed. Under an RTOS:

- **The lock:** the application guards the manager with `owlink_set_lock(&wifi, fn, arg)`,
  after `owlink_init()` (which clears it) and before another task uses the manager.
  `owlink_set_lock()` tests the lock once, locking and unlocking it straight away, and keeps
  it only when both work: a NULL or broken mutex makes it return `OWLINK_ERR_LOCK` at once
  instead of leaving the manager unprotected (the lock it had stays; none after init).
  **Call it from a task, once the kernel is running** (normally the task that will poll;
  the ESP-IDF example calls it in `app_main`, which is a task too): an RTOS only lets a
  running task wait on a mutex. Create the mutex wherever you like. On ThreadX, for one, the
  usual setup function `tx_application_define()` runs before any thread exists, so the test
  lock fails there (`TX_WAIT_ERROR`) and `owlink_set_lock()` returns `OWLINK_ERR_LOCK`:
  create the mutex there, and call `owlink_set_lock()` at the start of the polling thread.
  `fn(arg, true)` takes the lock, waiting as long as it takes; `fn(arg, false)` gives it
  back; each returns true when done. The manager never nests it and never holds it across a
  port call or the event callback, so a plain mutex is enough; it is never taken from an
  interrupt.
- **The wake:** a port that sees Wi-Fi events calls a wake hook, `fn(arg)`, when something
  changed: `owlink_pico_w_set_wake()`, `owlink_esp_idf_set_wake()`. The hook signals the
  polling task (OpenRTOSAL's wake, a semaphore or an event group: the application chooses);
  it must return at once, never block and never take the manager's lock (so it isn't
  `owlink_wake()` itself). The woken task calls `owlink_wake()`, and its next
  `owlink_poll()` runs at once instead of waiting out the poll period. Without a hook, an
  event is seen at the next poll, at most `poll_period_ms` later.
- **A take that fails** (the hook returns false when taking) changes nothing, and the call
  returns `OWLINK_ERR_LOCK`: `owlink_set_network(s)`, `owlink_set_event_cb()`,
  `owlink_start()`, `owlink_stop()`, `owlink_wake()` and the traffic reports record nothing;
  `owlink_get_status()` gives a zeroed status (`network_count` 0, "not read");
  `owlink_status_lines()` prints `Status      : unavailable (lock)`; `owlink_is_connected()`
  is false.
- **A give that fails** (the hook returns false when giving the lock back) comes after the
  call has done its work, which stands: the request is recorded, the callback set, the
  status filled (a traffic report is recorded only if it would have been `OWLINK_OK`). The
  call returns `OWLINK_ERR_UNLOCK`, which wins over every other code: the lock is in an
  unknown state. So `OWLINK_ERR_UNLOCK` doesn't mean "nothing happened"; `owlink_set_lock()`'s
  own trial is the exception, and reports a failed give as `OWLINK_ERR_LOCK`, the hook not
  kept (its lock may be left held).
- **The polling task** takes the lock once per poll (the wake flag and the requests), before
  it reads the time, so a take that blocks never makes it decide on an old time; once more in
  `CONNECTED` for a traffic report; once more on a due poll in `IDLE` without a start when a
  change of networks is pending; and once per transition. Its failures are counted in
  `counters.lock_failures` (`owlink_poll()` returns the wait, not a result). When the poll's
  take fails there is no step and the wake flag stays set, and a due poll waits a poll period;
  when the report's take fails, the report stays queued; when the `IDLE` change's take fails,
  the change stays pending for the next due poll. A
  transition whose commit failed is kept and retried alone at the next due poll: no `join()`,
  `leave()` or `radio_restart()` is repeated and no failure's reason is lost.

[OpenRTOSAL](https://github.com/thesourcebuild/OpenRTOSAL), the submodule `lib/OpenRTOSAL`,
has the adapters for six RTOSes: FreeRTOS, CMSIS-RTOS2, ThreadX, Zephyr, pthread and Win32.
Its lock and wake have the hooks' shapes (`bool (*)(void *, bool)`, `void (*)(void *)`), so
they pass in directly, and each has a wait for the polling task. With FreeRTOS on the Pico W:

```c
static rtosal_freertos_mutex_t mutex;          /* the lock, in your memory */
TaskHandle_t self = rtosal_freertos_wake_self();  /* this task: it waits below */
owlink_result_t result;

result = owlink_init(&wifi, &port, NULL, SSID, PASSWORD);
if (result == OWLINK_OK)                       /* from this task: the kernel runs */
{
  result = owlink_set_lock(&wifi, rtosal_freertos_lock,
                           rtosal_freertos_mutex_create_static(&mutex));
}
if (result != OWLINK_OK)
{
  printf("Wi-Fi: %s\n", owlink_result_name(result));  /* ERR_LOCK: no mutex, or no kernel */
}
else
{
  if (self != NULL)                            /* NULL before the scheduler runs */
  {
    (void)owlink_pico_w_set_wake(rtosal_freertos_wake, self);  /* ERR_UNSUPPORTED: polled only */
  }
  (void)owlink_start(&wifi);
  for (;;)                                     /* the task that polls */
  {
    uint32_t ms = owlink_poll(&wifi);
    /* ... the task's own work ... */
    if (rtosal_freertos_wait(ms))              /* woken by the port's hook */
    {
      (void)owlink_wake(&wifi);
    }
  }
}
```

OpenRTOSAL's helpers make the mutex: `rtosal_freertos_mutex_create_static()` in your memory, or
`rtosal_freertos_mutex_create_heap()` from FreeRTOS's heap. Either returns NULL if it fails, and
then `owlink_set_lock()`'s trial lock fails too, so it returns `OWLINK_ERR_LOCK`. The other
RTOSes use the same loop with their adapters and helpers (OpenRTOSAL's `CREATING_OBJECTS.md`
has the tables, and its [`docs/<rtos>.md`](https://github.com/thesourcebuild/OpenRTOSAL/tree/main/docs)
each RTOS's setup, lock, wake and wait). **On POSIX and Win32 the lock must be a mutex made
by OpenRTOSAL's helpers** (`rtosal_<host>_mutex_create_static()` / `_create_heap()`); a raw
`pthread_mutex_t` or `SRWLOCK` doesn't work. Where the wait takes an object (ThreadX,
Zephyr, POSIX, Win32), check the wake isn't NULL before the loop: a wait on NULL returns at
once, and the loop would spin. **Building:** CMake adds `lib/OpenRTOSAL` and links
`rtosal_<name>` from one compiled target (INTERFACE libraries: the adapter compiles in your
target with your RTOS's configuration); ESP-IDF adds `lib/OpenRTOSAL` to
`EXTRA_COMPONENT_DIRS` and `REQUIRES OpenRTOSAL`; elsewhere add
`lib/OpenRTOSAL/src/rtosal_<name>.c` and `lib/OpenRTOSAL/src`. The Arduino library and the
PlatformIO package don't use it.

**Where a hook runs** is the port's to say: the ESP-IDF port calls it in ESP-IDF's
event-loop task (`rtosal_freertos_wake`, see
[the ESP-IDF port](docs/ports.md#owlink_esp_idf_set_wake)); the Pico W port, by its cyw43
arch mode (see [the Pico W port](docs/ports.md#owlink_pico_w_set_wake)).

## Port contract (`owlink_port_t`)

Function pointers plus a context passed back to each, and one flag. The full contract, with
the link reading and the lock and wake hooks: [Writing a port](docs/ports.md#writing-a-port).

| Function | Contract |
|---|---|
| `join(ssid, password)` | start a join; false when it could not start. Clears what the port kept from the last attempt. Never keeps the `ssid` / `password` pointers after it returns: copy them if the driver needs them later (the manager's strings can change with the network) |
| `leave()` | leave the network (also an attempt in progress); clears what the port kept |
| `link_status(&out)` | `OFF`, `DOWN`, `JOINING` (also the driver's own rejoin), `NO_IP`, `UP`, or `FAILED` with a reason and raw code. `LEAVING` while its `leave()` of an association hasn't finished (where it can see that); its next `join()` ends it. After an explicit `join()`, the previous association or address must not count as this join's; what a port can't tell apart, it documents (see each port in [docs/ports.md](docs/ports.md)) |
| `radio_restart()` | power-cycle the radio, or the closest the platform offers, and bring the station interface up again |
| `now_ms()` | milliseconds that wrap only at 2^32 |
| `rand32()` | 32 random bits (the backoff jitter) |
| `info(&out)` | address, RSSI, channel where available; callable from any task. The address only when `link_status()` would count it |
| `no_open_networks` | a flag, not a function: `true` when the port can't join an open network, which the manager then refuses with `OWLINK_ERR_UNSUPPORTED` when it is configured; `false` (zero-filled): it can |

Ports keep no timers and never wait (the core does all the timing), and each documents
which of its SDK's calls block. Each drives one station interface and keeps static state, so
it serves [one manager](docs/ports.md#one-manager-per-port). A port takes no lock for the
manager: that is the application's (`owlink_set_lock()`,
[Locks and waking](#locks-and-waking-rtos)).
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

| Port | Platform | Setup call | Details |
|---|---|---|---|
| `ports/pico_w` | the Pico SDK on the Pico W / Pico 2 W, bare metal or under FreeRTOS | `owlink_pico_w_port()`; under an RTOS also `owlink_pico_w_set_wake()` | [Pico W](docs/ports.md#pico-w) |
| `ports/esp_idf` | ESP-IDF v6.1 (FreeRTOS) | `owlink_esp_idf_create_sta_netif()`, `owlink_esp_idf_port()`, `owlink_esp_idf_set_wake()` | [ESP-IDF](docs/ports.md#esp-idf) |
| `src/owlink_arduino*` | the Arduino ESP32 core 3.0 or later, arduino-pico (Pico W / Pico 2 W), the UNO R4 WiFi | `owlink_arduino_port()` | [Arduino](docs/ports.md#arduino) |

Each port's page gives its setup and the order of its calls, which of its SDK's calls block,
where its wake hook runs, and what it can't tell apart. The setup calls return
`owlink_result_t`, except `owlink_esp_idf_create_sta_netif()` (the netif, or NULL) and
`owlink_esp_idf_set_wake()` (which can't fail). The rules the ports share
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
