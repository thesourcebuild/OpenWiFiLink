# Embedded Wi-Fi connection manager

One state machine owns the station's Wi-Fi connection: it joins, backs off with jitter after
a failure, waits for the driver's own recovery, and restarts the radio after repeated
failures that a restart can help with. It never reboots the board. Nothing else in the
firmware reconnects, so there is one owner.

- **Core:** `src/wifi_conn_mgr.{h,c}`, plain C99 with static memory (MISRA C:2012 rules 15.5
  and 17.2: one `return` per function, no recursion). Runs from a bare-metal superloop or
  an RTOS task.
- **Port rules:** `src/wifi_conn_mgr_map.{h,c}`, the platforms' codes and the ports' rules
  as pure functions, so the host tests run the code the ports use.
- **Status lines:** `src/wifi_conn_mgr_status.{h,c}`, the status as text lines for a
  console, a log or a CLI command.
- **Ports:** `ports/pico_w` (Pico SDK), `ports/esp_idf` (ESP-IDF), and the Arduino port in
  `src/` (the Arduino ESP32 core, arduino-pico and the UNO R4 WiFi).
- **MicroPython twin:** `micropython/wifi_conn_mgr.py`, for the cyw43 (Pico W, Pico 2 W) and
  ESP32 drivers: the same states, transitions, reasons, backoff, escalation and status lines.
- **Tests:** `tests/test_wifi_conn_mgr.c` and `tests/test_wifi_conn_mgr.py` implement every
  row of [SCENARIOS.md](SCENARIOS.md), so a scenario that changes goes into both.

It keeps the connection; it doesn't provision. The SSID and password come from the
application.

## Getting it

| Platform | How |
|---|---|
| Pico SDK | `add_subdirectory(<wifi_conn_mgr>/ports/pico_w wifi_conn_mgr)` after `pico_sdk_init()`, then link `wifi_conn_mgr_pico_w` and a `pico_cyw43_arch_lwip_*` library |
| ESP-IDF | `set(EXTRA_COMPONENT_DIRS <wifi_conn_mgr>/ports/esp_idf/wifi_conn_mgr)` before `project()`, then add `wifi_conn_mgr` to `main`'s `REQUIRES` |
| Arduino | the repository is an Arduino library (see **Arduino IDE** below), then `#include <wifi_conn_mgr_arduino.h>` |
| MicroPython | copy `micropython/wifi_conn_mgr.py` to the board |

As a git submodule: `git submodule add https://github.com/thesourcebuild/wifi_conn_mgr.git`.

### Arduino IDE

1. Install the board's core: Arduino ESP32 core 3.0 or later, arduino-pico (Pico W /
   Pico 2 W) or Arduino UNO R4 Boards (UNO R4 WiFi).
2. Put the repository in your Arduino `libraries` folder as `wifi_conn_mgr`, with
   `git clone https://github.com/thesourcebuild/wifi_conn_mgr.git` there or
   **Sketch → Include Library → Add .ZIP Library**. The IDE builds only `src/`, so the
   other folders don't get in the way.

   | OS | Folder |
   |---|---|
   | Windows | `Documents\Arduino\libraries\wifi_conn_mgr\` |
   | macOS | `~/Documents/Arduino/libraries/wifi_conn_mgr/` |
   | Linux | `~/Arduino/libraries/wifi_conn_mgr/` |

3. Open **File → Examples → wifi_conn_mgr → arduino → basic** and set `WIFI_SSID` and
   `WIFI_PASSWORD`.
4. Select the board and port, upload, and open the Serial Monitor at 115200 baud.

## Examples

Each one joins your network, logs every event (`WIFI FAILED reason=AUTH_FAILED code=202
retry_ms=1430`), and prints the status lines every 30 s.

| Example | Board | Build |
|---|---|---|
| [examples/arduino/basic](examples/arduino/basic) | ESP32, Pico W / Pico 2 W, UNO R4 WiFi | Arduino IDE: **File → Examples → wifi_conn_mgr → arduino → basic**; set `WIFI_SSID` and `WIFI_PASSWORD` in the sketch |
| [examples/pico/basic](examples/pico/basic) | Pico W (`pico_w`), Pico 2 W (`-DPICO_BOARD=pico2_w`) | `cmake -B build -G Ninja && cmake --build build`, then copy `build/wifi_conn_mgr_basic.uf2` to the board |
| [examples/esp-idf/basic](examples/esp-idf/basic) | ESP-IDF targets with WiFi | `idf.py set-target <target>`, `idf.py build flash monitor` |

The Pico SDK and ESP-IDF examples take the network from `wifi_credentials.h`: copy
`wifi_credentials.example.h` to `wifi_credentials.h` next to it and set your network there.
git ignores that file; without it the build stops with an `#error` saying so.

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
`RECOVERY_TIMEOUT`, `DRIVER_ERROR`.

## Transitions

The link is read once per due `wifi_conn_mgr_poll()`. Rows are checked top to bottom; the
first match wins; an input not listed keeps the state. Each transition raises one event
(`wifi_conn_mgr_event_t`, see **Events** under Using it). A transition out of `CONNECTED`
raises `DISCONNECTED` first, then its own event.

| State | Input | Next state, and the port call | Event | Reason |
|---|---|---|---|---|
| any but `IDLE` | stop requested | `IDLE`, `leave()` | `STOPPED` | — |
| `IDLE` | start requested | `STARTING` | `STARTED` | — |
| `STARTING` | not `OFF` | `JOINING`, `join()` | `JOINING` | — |
| `STARTING` | `start_timeout_ms` over | `BACKOFF` | `FAILED` | `DRIVER_ERROR` |
| `JOINING` | `join()` returned false | `BACKOFF`, `leave()` | `FAILED` | `DRIVER_ERROR` |
| `JOINING` | `UP` | `CONNECTED` | `CONNECTED` | — |
| `JOINING` | `FAILED` | `BACKOFF`, `leave()` | `FAILED` | the port's reason; `LINK_LOST` becomes `CONNECT_FAILED` |
| `JOINING` | `join_timeout_ms` over | `BACKOFF`, `leave()` | `FAILED` | `DHCP_TIMEOUT` if `NO_IP`; else the reason a `JOINING` reading carries (a failure the platform still shows, MicroPython ESP32); else `JOIN_TIMEOUT` |
| `CONNECTED` | `JOINING` / `NO_IP` | `RECOVERING` | `LINK_INTERRUPTED` | `LINK_LOST` / `IP_LOST` (a disconnect, not a failure) |
| `CONNECTED`, `RECOVERING` | `DOWN` | `BACKOFF`, `leave()` | `FAILED` | `LINK_LOST` |
| `CONNECTED`, `RECOVERING` | `FAILED` | `BACKOFF`, `leave()` | `FAILED` | the port's reason |
| `JOINING`, `CONNECTED`, `RECOVERING` | `OFF` | `BACKOFF` | `FAILED` | `DRIVER_ERROR` |
| `RECOVERING` | `UP` | `CONNECTED` | `CONNECTED` | — |
| `RECOVERING` | `recovery_timeout_ms` over | `BACKOFF`, `leave()` | `FAILED` | `RECOVERY_TIMEOUT` |
| `BACKOFF` | delay over, restart due | `STARTING`, `radio_restart()` | `RADIO_RESTARTED` | — |
| `BACKOFF` | delay over, `OFF` | `STARTING` | `INTERFACE_OFF` | — |
| `BACKOFF` | delay over | `JOINING`, `join()` | `JOINING` | — |

Every entry to `BACKOFF` is a failure. Every failure with the interface up calls `leave()`,
so no driver keeps joining by itself during the backoff; the two with the interface off
(the `STARTING` timeout, and `OFF` itself) have nothing to leave. The `DOWN` that follows
our own `leave()` or radio restart lands in `BACKOFF`, `STARTING` or `IDLE`, which don't
read it as a failure.

**Backoff:** `nominal = min(backoff_max_ms, backoff_base_ms << n)`, the delay drawn
uniformly from `nominal ± jitter_pct %`: 1, 2, 4, 8, 16, 30, 30 s… with ±50 % by default.
`n` resets once connected and on `stop()`.

**Escalation:** `JOIN_TIMEOUT`, `ASSOC_FAILED`, `DHCP_TIMEOUT`, `RECOVERY_TIMEOUT` and
`DRIVER_ERROR` count towards `restart_after_failures`; on reaching it, after the backoff,
the manager calls `radio_restart()`. `AUTH_FAILED`, `AP_NOT_FOUND` and `CONNECT_FAILED`
never restart anything and leave the count as it is. The count resets once connected,
after each restart and on `stop()`: at most one restart per `restart_after_failures`
restartable failures, all of them since the last connection, restart or start.

## Using it

```c
static wifi_conn_mgr_t wifi;
wifi_conn_mgr_port_t port;

wifi_conn_mgr_pico_w_port(&port);                        /* 1. the port */
wifi_conn_mgr_init(&wifi, &port, NULL, SSID, PASSWORD);  /* NULL: the default config */
wifi_conn_mgr_set_event_cb(&wifi, on_wifi_event, NULL);  /* optional: log, notify */
cyw43_arch_enable_sta_mode();                            /* 2. the boot bring-up */
wifi_conn_mgr_start(&wifi);
for (;;)
{
  uint32_t wait_ms = wifi_conn_mgr_poll(&wifi);          /* 3. bare metal: every pass */
  /* RTOS: sleep wait_ms (at least one tick) */
}

static void on_wifi_event(void *user, const wifi_conn_mgr_event_t *ev)
{
  switch (ev->id)
  {
  case WIFI_CONN_MGR_EVENT_CONNECTED:       /* online: start servers, publish */
    break;
  case WIFI_CONN_MGR_EVENT_DISCONNECTED:    /* offline: stop publishing; ev->reason says why */
    break;
  case WIFI_CONN_MGR_EVENT_FAILED:          /* ev->reason, ev->raw, ev->retry_ms */
    break;
  case WIFI_CONN_MGR_EVENT_RADIO_RESTARTED: /* undo what the restart reset */
    break;
  default:                                  /* log only */
    break;
  }
}
```

- **Bring-up:** the application brings the interface up once at boot, after the port is
  initialised (an event-driven port registers its handlers there) and before
  `wifi_conn_mgr_start()`. After an escalation the port does it in `radio_restart()`.
- **`poll()`** returns the time until it next needs to run: at most `poll_period_ms`, less
  when a timer ends sooner. It limits its own rate: an early call only reads the clock and
  returns the remaining time, so a superloop can call it on every pass.
- **Requests:** `start()` / `stop()` only set one field under the lock (the last call wins);
  the next due `poll()` carries it out. Safe from any task and from the callback.
- **Events:** `cb(user, const wifi_conn_mgr_event_t *ev)`, one per transition (the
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
    transition's own event (`LINK_INTERRUPTED`, `FAILED` or `STOPPED`), with its `reason`
    and `raw`; a `RECOVERING` that then fails raises none, as the link was already down.

  The fields an event doesn't use are `NONE` / 0; `wifi_conn_mgr_event_name()` gives its
  name for logs. The callback runs inside `poll()`, with the lock released, after the
  transition's port call, in the task that calls `poll()`. So it only logs, sets state or
  calls thread-safe functions; it never drives something another task owns (a CLI session,
  a socket). Code in another task that must react to a radio restart watches
  `status.counters.radio_restarts`, which works across tasks.
- **Status:** `wifi_conn_mgr_get_status()` copies the state, time in state, last failure
  (reason, raw code, age), counters and next retry under the lock;
  `wifi_conn_mgr_get_info()` asks the port for the address, RSSI and channel.
- **Status lines:** `wifi_conn_mgr_status_lines(&wifi, emit, ctx)` passes the status to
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
  user can act on (`wifi_conn_mgr_reason_hint()`), Next retry only in `BACKOFF`. It formats
  with `snprintf()` into a buffer on the stack, in its own file: a firmware that doesn't
  call it doesn't link it. In MicroPython, `status_lines(wifi)` returns the same lines.
- **Clock:** the manager keeps its own 64-bit millisecond clock, adding up the differences
  between `now_ms()` readings, so time in state and failure age run on past the 2^32 wrap
  of `now_ms()` (49.7 days). The timers use the same clock.

**Configuration** (`wifi_conn_mgr_config_defaults()` fills these; NULL gives the same):
`poll_period_ms` 50, `start_timeout_ms` 5000, `join_timeout_ms` 20000,
`recovery_timeout_ms` 20000, `backoff_base_ms` 1000, `backoff_max_ms` 30000, `jitter_pct`
50, `restart_after_failures` 5 (0 = never). `init()` rejects a zero period, timeout or
base, a base above the maximum, and a jitter above 100 %.

## Port contract (`wifi_conn_mgr_port_t`)

Function pointers plus a context passed back to each:

| Function | Contract |
|---|---|
| `join(ssid, password)` | start a join; false when it could not start. Clears what the port kept from the last attempt |
| `leave()` | leave the network (also an attempt in progress); clears what the port kept |
| `link_status(&out)` | `OFF`, `DOWN`, `JOINING` (also the driver's own rejoin), `NO_IP`, `UP`, or `FAILED` with a reason and raw code |
| `radio_restart()` | power-cycle the radio, or the closest the platform offers, and bring the station interface up again |
| `now_ms()` | milliseconds that wrap only at 2^32 |
| `rand32()` | 32 random bits (the backoff jitter) |
| `lock()` / `unlock()` | both NULL on bare metal, a mutex on an RTOS. Never held across a port call or the callback |
| `info(&out)` | address, RSSI, channel where available; callable from any task |

Ports keep no timers (the core does all the timing), and each documents which calls block.
Ports whose interface is always up after the boot bring-up report `DOWN`, never `OFF`.

**Adding a port:** fill the structure, map the platform's codes in `wifi_conn_mgr_map.c`
(pure functions, with a `SCENARIOS.md` row and a host test), and check the numbers against
the SDK's names at compile time (`_Static_assert`, as `ports/pico_w` does), so an SDK that
renumbers fails the build instead of mapping wrongly.

## Ports

### `ports/pico_w` (Pico SDK, Pico W / Pico 2 W)

Built and tested with `pico_cyw43_arch_lwip_threadsafe_background`, from a superloop; no
lock. `ports/pico_w/CMakeLists.txt` defines the INTERFACE library `wifi_conn_mgr_pico_w`
(the core, the port rules, the status lines and this port; it links `pico_rand`). The
application links a `pico_cyw43_arch_lwip_*` library and provides its `lwipopts.h`.

- `join` = `cyw43_arch_wifi_connect_async()` (WPA2 AES); `leave` = `cyw43_wifi_leave()`;
- link from `cyw43_tcpip_link_status()` (reports `DOWN`, never `OFF`). From the port's own
  `join()` until `UP`, `DOWN` means the attempt ended without a code (after a bad password
  the driver disassociates and resets its join state): `FAILED` with `CONNECT_FAILED`;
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
  `cyw43_wifi_get_rssi()`, the address read under `cyw43_arch_lwip_begin()`; no channel;
- **blocking:** `radio_restart()`, while the chip powers up and loads its firmware.

### `ports/esp_idf` (ESP-IDF v6.1, FreeRTOS)

The manager runs in its own task, which sleeps the time `wifi_conn_mgr_poll()` returns (at
least one tick); the lock is a static FreeRTOS mutex. Create the station netif with
`wifi_conn_mgr_esp_idf_create_sta_netif()` instead of `esp_netif_create_default_wifi_sta()`
(after `esp_netif_init()` and `esp_event_loop_create_default()`), then call
`wifi_conn_mgr_esp_idf_port()` right after `esp_wifi_init()`, before `esp_wifi_set_mode()`
and `esp_wifi_start()`.

- **Build:** the component is `ports/esp_idf/wifi_conn_mgr/` (named after its folder): the
  core, the port rules, the status lines and this port. Its folder holds only its
  `CMakeLists.txt`: ESP-IDF counts every file under a component's folder as the
  component's, so the other ports, the tests and the examples stay out of it.
- **No NVS:** the port sets `esp_wifi_set_storage(WIFI_STORAGE_RAM)`, so the configuration
  (the mode included) stays in RAM and no join writes flash. `nvs_flash_init()` stays in
  the application: with the default sdkconfig the driver itself uses NVS.
- **Events:** `wifi_conn_mgr_esp_idf_create_sta_netif()` registers the handler (for
  `WIFI_EVENT`, any id) before it creates the netif, whose own handlers come after it.
  ESP-IDF runs an event's handlers in registration order (its event loop docs, "Handler
  Registration and Handler Dispatch Order"), so the port records "not associated" before
  the netif's disconnect handler clears the address, and never reads "associated, no
  address" in between (which would be a false `IP_LOST`). The handler only records, under a
  spinlock: `STA_START` / `STA_STOP`, `STA_CONNECTED`, and `STA_DISCONNECTED` with its
  reason. A reason 8 never replaces a kept failure; only the port's own `join()` / `leave()`
  clear it.
- **Address:** read live with `esp_netif_get_ip_info()` (the lwIP netif's own address).
  `IP_EVENT_STA_LOST_IP` isn't used: ESP-IDF posts it only after its lost-IP timer, while
  lwIP removes the address the moment a lease expires.
- `join` = `esp_wifi_set_config()` + `esp_wifi_connect()`; `leave` =
  `esp_wifi_disconnect()`; `radio_restart` = `esp_wifi_stop()` + `esp_wifi_start()`,
  recording `OFF` first so a stale "up" can't be read before the new `STA_START`;
- `now_ms` = `esp_timer_get_time() / 1000` (not the tick count, which jumps at its wrap
  unless the tick is 1 ms), `rand32` = `esp_random()`; RSSI and channel from
  `esp_wifi_sta_get_ap_info()`;
- **blocking:** `esp_wifi_stop()` / `esp_wifi_start()` in `radio_restart()`, in the
  manager's task;
- a Wi-Fi disconnect clears the netif's address, which aborts the TCP connections bound to
  it: on ESP32 a TCP connection ends at any drop.

### Arduino port (`src/wifi_conn_mgr_arduino*`: Arduino ESP32 core 3.0+, arduino-pico, UNO R4 WiFi)

One file per core, each built only on its own board (`ARDUINO_ARCH_ESP32`,
`ARDUINO_ARCH_RP2040` without mbed, `ARDUINO_UNOWIFIR4`), so all of them sit in `src/`.
`wifi_conn_mgr_arduino_port()` sets the core up: call it in `setup()` before
`WiFi.mode(WIFI_STA)`. No lock: poll the manager and read its status from `loop()`.

- **ESP32 core (3.0 or later, `#error` before):** `setAutoReconnect(false)`, so the manager
  owns the joins, except one retry the core makes by itself on the first disconnect after
  boot, whatever that setting says (the manager's `leave()` cancels it, and an 8 never
  replaces a kept failure). `persistent(false)`: the configuration stays in RAM, as
  `WiFi.STA.connect()` sets it on every join. The handler is registered on ESP-IDF's
  default loop for `WIFI_EVENT` with `ESP_EVENT_ANY_ID` right after `Network.begin()`
  creates that loop, before `WiFi.mode()` creates the netif, so it runs before the netif's
  disconnect handler (registration order, as in the ESP-IDF port); not with
  `WiFi.onEvent()`, whose callbacks come later from the core's queue. The rules are the
  ESP-IDF port's. `join` = `WiFi.STA.connect()` (it reports whether the join started;
  `WiFi.begin()` returns a status that can be the last attempt's), `leave` =
  `WiFi.disconnect()` (waits up to 100 ms while associated), `radio_restart` =
  `WiFi.mode(WIFI_OFF)` + `WiFi.mode(WIFI_STA)` (not `WiFi.disconnect(true)`, which skips
  the radio when the disconnect fails), the address live from `WiFi.localIP()`.
- **arduino-pico:** `WiFi.setTimeout(0)`, so the core's join code makes no retries of its
  own. `join` = `WiFi.beginNoBlock()`: `WL_IDLE_STATUS` means the core couldn't start the
  join, and the chip's link code then still shows the previous attempt, so it can't decide.
  On an open network the core waits for the attempt and also returns `WL_IDLE_STATUS` when it
  failed: a code that changed during the call is the attempt's, an unchanged one counts as
  not started (`DRIVER_ERROR`, so a chip that can't start joins still escalates); `leave` =
  `WiFi.disconnect()`; the link from `cyw43_wifi_link_status()` and `WiFi.localIP()` (the
  core's `WiFi.status()` folds the failure codes into one). `JOIN` without an address is
  `JOINING`, so a DHCP failure is `JOIN_TIMEOUT`, and a drop is `DOWN` (the core's link-down
  hook clears the join state: a fresh join each time). `radio_restart` =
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
  fails.

## Code mapping

| Source | `AUTH_FAILED` | `AP_NOT_FOUND` | `ASSOC_FAILED` | `LINK_LOST` | `DOWN` (no failure) |
|---|---|---|---|---|---|
| ESP-IDF disconnect reason | 202, 205, 15, 204 | 201, 210, 211, 212 | 203 | 200 and all others | 8 (our own leave) |
| cyw43 link code | −3 | −2 | −1 | `DOWN` while connected | 0 with no join of the port's armed |
| UNO R4 status (bridge firmware 0.6.1) | — | 1 | — | 5 | 0, 6 and the rest |

cyw43 1 is `JOINING`, 2 `NO_IP`, 3 `UP`; from the port's own `join()` until `UP`, 0 is
`FAILED` with `CONNECT_FAILED` (the attempt ended without a code, see the Pico W port). The
UNO R4's 3 is `UP` with an address and `NO_IP` without, 4 is `CONNECT_FAILED` and 255
`DRIVER_ERROR`. While `JOINING`, the core reads a `LINK_LOST` as `CONNECT_FAILED`.

## Tests

The C tests (the core, the port rules and the status lines, on a fake port), from the
repository root:

```sh
gcc -std=gnu99 -Wall -Wextra -Wundef -Werror -Isrc tests/test_wifi_conn_mgr.c \
    src/wifi_conn_mgr.c src/wifi_conn_mgr_map.c src/wifi_conn_mgr_status.c \
    -o test_wifi_conn_mgr && ./test_wifi_conn_mgr
```

Add `-g -fsanitize=address,undefined` for the sanitizer run. The MicroPython twin's tests
run with any MicroPython (the unix or windows port), from `tests/`:

```sh
micropython test_wifi_conn_mgr.py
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
- Project: [github.com/thesourcebuild/wifi_conn_mgr](https://github.com/thesourcebuild/wifi_conn_mgr)

