# Ports

Back to the [README](../README.md).

A port translates between OpenWiFiLink and your Wi-Fi driver. The manager handles
timeouts and retries. The port starts operations and reports the driver's progress.

Choose your platform below. For the manager's functions and return codes, see the
[API reference](api.md).

| Port | Platform | Setup |
|---|---|---|
| [Pico W](#pico-w) | Pico W and Pico 2 W with the Pico SDK | [`owlink_pico_w_port()`](#owlink_pico_w_port), optional [`owlink_pico_w_set_wake()`](#owlink_pico_w_set_wake) |
| [ESP-IDF](#esp-idf) | ESP-IDF v6.1 with FreeRTOS | [`owlink_esp_idf_create_sta_netif()`](#owlink_esp_idf_create_sta_netif), [`owlink_esp_idf_port()`](#owlink_esp_idf_port), [`owlink_esp_idf_set_wake()`](#owlink_esp_idf_set_wake) |
| [Arduino](#arduino) | ESP32 core 3.0+, arduino-pico and UNO R4 WiFi | [`owlink_arduino_port()`](#owlink_arduino_port) |

If you're adding a driver, start with [Writing a port](#writing-a-port).
[Port rules](#port-rules) explains how the supplied ports interpret driver events.

**Check setup errors.** Compare each `owlink_result_t` with `OWLINK_OK` (zero).
Use `owlink_result_name(result)` to log failures. Two ESP-IDF functions differ.
`owlink_esp_idf_create_sta_netif()` returns a network interface pointer or `NULL`,
and `owlink_esp_idf_set_wake()` returns `void`.

## One manager per port

Give each radio one owner. The supplied ports keep their connection state and event
handlers in static storage. If two managers share a port, one can disconnect the
other or report the other manager's connection.

Each `owlink_t` holds its own state. You can run independent managers on separate
radios with separate ports, as the tests do with simulated drivers.

## Pico W

Use `ports/pico_w` for the Pico W and Pico 2 W with the Pico SDK and lwIP.
Link your application with `owlink_pico_w` and one of the SDK libraries below.
Provide `lwipopts.h` in your application. The `owlink_pico_w` CMake interface target
includes the core, mapping rules, status lines and port, and links `pico_rand`.

| Application | SDK library | How to poll |
| --- | --- | --- |
| [Bare metal](../examples/pico/basic) | `pico_cyw43_arch_lwip_threadsafe_background` | Poll and read status in the main loop. No mutex is needed. |
| [FreeRTOS](../examples/pico/freertos) | `pico_cyw43_arch_lwip_sys_freertos` | Use one [polling task](#pico-w-under-an-rtos) and install a mutex before sharing the manager. |

Initialise the SDK, call [`owlink_pico_w_port()`](#owlink_pico_w_port), then
initialise the manager. Enable station mode before requesting a start.

```c
static owlink_t wifi;
owlink_port_t port;
owlink_result_t result;

if (cyw43_arch_init() != 0)
{
  printf("cyw43_arch_init failed\n");
}
else
{
  result = owlink_pico_w_port(&port);
  if (result == OWLINK_OK)
  {
    result = owlink_init(&wifi, &port, NULL, WIFI_SSID, WIFI_PASSWORD);
  }
  if (result != OWLINK_OK)
  {
    printf("Wi-Fi: %s\n", owlink_result_name(result));
  }
  else
  {
    cyw43_arch_enable_sta_mode();                      /* the boot bring-up */
    (void)owlink_start(&wifi);
  }
}
```

After startup, keep calling `owlink_poll(&wifi)`. The only blocking driver operation
in this port is `radio_restart()`, while the chip powers up and loads firmware.

### Pico W link and radio

**Joining.** The port calls `cyw43_arch_wifi_connect_async()` with WPA2 AES or
a `NULL` password for an open network. It reads `cyw43_tcpip_link_status()`.
The enabled interface reports `DOWN` when disconnected. During an explicit join,
`DOWN` before `UP` means the attempt ended without a usable error code. The
[cyw43 join tracker](#cyw43-join-tracker) reports `FAILED` with `CONNECT_FAILED`.

**Leaving.** After `cyw43_wifi_leave()`, the driver may still have a
`CYW43_EV_DISASSOC` event to process. That event clears the driver's join state.
To keep it from cancelling the next attempt, the port reports `LEAVING` until
the driver reports `DOWN`. In poll mode, keep calling `cyw43_arch_poll()` to
process events.

The manager waits up to `leave_timeout_ms` before starting the next join. If the
old link still looks active, the port calls `netif_set_link_down()` so a fresh
link-up is required even when only the password changed. A late disconnect event
can still cause `CONNECT_FAILED`. The manager then backs off and retries.

**Getting an address.** lwIP can keep an old IP address after losing the link.
The driver can therefore return code 3 before the router confirms the lease.
After every join or automatic reconnect, `owlink_cyw43_link()` reports `NO_IP`
until DHCP binds the address. If the router rejects it, lwIP requests a new lease.
With `LWIP_DHCP_DOES_ACD_CHECK`, binding also waits for the address conflict check.
With DHCP disabled, code 3 immediately means `UP`.

**Restarting the radio.** The port calls `cyw43_deinit()` and then
`cyw43_arch_enable_sta_mode()`. lwIP stays running while the driver removes and
recreates the interface. Connections bound to the old address end. A listener
bound to any address survives. Restore the onboard LED on `RADIO_RESTARTED`
if you use it, since the radio controls that pin.

**Using a static IP.** The driver starts DHCP whenever it creates the interface.
Apply the static address after enabling station mode and again on `RADIO_RESTARTED`.
Under the lwIP lock (`cyw43_arch_lwip_begin()` / `cyw43_arch_lwip_end()`), call
`dhcp_release_and_stop()` followed by `netif_set_addr()`. If you skip this after
a restart, the manager waits for DHCP and times out if no server replies.

**Power-up failure.** With cyw43-driver 1.1.0 and Pico SDK 2.3.0, a failed power-up
leaves the SPI bus allocated. The next join returns `DRIVER_ERROR`. Each further
power-up claims another PIO state machine and two DMA channels. Debug builds can
assert. Reset the board to recover. See [cyw43-driver issue 181](https://github.com/georgerobotics/cyw43-driver/issues/181).

**Other callbacks.** The port uses `to_ms_since_boot()` and `get_rand_32()`.
`info()` checks the address under the lwIP lock and reports a valid address
with RSSI from `cyw43_wifi_get_rssi()`. It doesn't report the channel.

### Pico W under an RTOS

Follow the [FreeRTOS example](../examples/pico/freertos) in the task that will poll.

1. Run `cyw43_arch_init()` after the scheduler starts.
2. Call `owlink_pico_w_port()` and `owlink_init()`.
3. Install the mutex with `owlink_set_lock(&wifi, rtosal_freertos_lock, mutex)`.
   The port also protects its join tracker with the lwIP lock, so another task can
   safely call `info()`.
4. Enable station mode. To wake early on link changes, register the polling task
   with [`owlink_pico_w_set_wake()`](#owlink_pico_w_set_wake) as shown below.
5. Start the manager and wait for the delay returned by `owlink_poll()`. If a
   notification arrives early, call `owlink_wake()` before polling again.

If the build lacks the lwIP callback, the task can still poll on schedule.

```c
TaskHandle_t self = rtosal_freertos_wake_self();       /* in the task that polls */
owlink_result_t result;

if (self != NULL)
{
  result = owlink_pico_w_set_wake(rtosal_freertos_wake, self);
  if (result != OWLINK_OK)                             /* OWLINK_ERR_UNSUPPORTED */
  {
    printf("no wake hook (%s): polling only\n", owlink_result_name(result));
  }
}
```

### `owlink_pico_w_port`

`owlink_result_t owlink_pico_w_port(owlink_port_t *port)`

The function clears `*port`, installs all seven callbacks, sets `ctx` to `NULL`
and resets the [join tracker](#cyw43-join-tracker). Call it after `cyw43_arch_init()`
and before `owlink_init()`. The tracker reset runs without the cyw43 lock, so
finish setup before polling.

A `NULL` port returns `OWLINK_ERR_NULL`. Otherwise the function returns `OWLINK_OK`.

### `owlink_pico_w_set_wake`

`owlink_result_t owlink_pico_w_set_wake(owlink_wake_fn_t fn, void *arg)`

Call this after `cyw43_arch_init()`. Enable `LWIP_NETIF_EXT_STATUS_CALLBACK` in
`lwipopts.h` by setting it to `1`. Without it, the function returns
`OWLINK_ERR_UNSUPPORTED` and the manager checks for changes on its next poll.

The first call registers one lwIP callback under the cyw43 lock. Later calls
replace the hook without registering another callback. Pass `NULL` for `fn`
to remove the hook and its argument. Both operations return `OWLINK_OK`.

**What triggers a wake?** The station interface signals a link change, a DHCP
bind (even to the same address), or interface removal and creation during a
restart. A join failure that leaves the interface unchanged, such as a wrong
password, is detected on the next poll.

The port listens for `LWIP_NSC_LINK_CHANGED`, `LWIP_NSC_STATUS_CHANGED`,
`LWIP_NSC_IPV4_ADDRESS_CHANGED`, `LWIP_NSC_IPV4_SETTINGS_CHANGED`,
`LWIP_NSC_IPV4_ADDR_VALID`, `LWIP_NSC_NETIF_ADDED` and `LWIP_NSC_NETIF_REMOVED`.

**Where does the hook run?** lwIP holds its lock while calling `fn(arg)`.
Signal the task and return immediately. Calling `owlink_wake()` here could
block on the manager's mutex. The hook can run synchronously during `join()`,
`radio_restart()` or station setup. A task that wakes itself simply polls again.

| SDK mode | Hook context |
| --- | --- |
| `pico_cyw43_arch_lwip_sys_freertos` | Tasks only. Use `rtosal_freertos_wake` with the waiting task's handle from `rtosal_freertos_wake_self()`. |
| `pico_cyw43_arch_lwip_threadsafe_background` | A low-priority interrupt or the task releasing the outermost cyw43 lock. On bare metal, set a flag. Under FreeRTOS, poll on a timer or use a custom hook that checks `portCHECK_IF_IN_ISR()`. |
| `pico_cyw43_arch_lwip_poll` | The caller of `cyw43_arch_poll()`. |

## ESP-IDF

The `ports/esp_idf` port uses the ESP-IDF v6.1 station driver and FreeRTOS.
One task runs the manager. It waits until the next poll or until the
[wake hook](#owlink_esp_idf_set_wake) signals a Wi-Fi or IP change.

- **Sharing the manager.** Install a mutex with
  `owlink_set_lock(&wifi, rtosal_freertos_lock, mutex)` before other tasks use it.
  The port's own `portMUX_TYPE` spinlock protects only the link record and wake hook.
- **Flash storage.** The port selects `WIFI_STORAGE_RAM` so joins don't write to flash.
  Keep `nvs_flash_init()` in your application because the default driver uses NVS.
- **Blocking calls.** During a radio restart, `esp_wifi_stop()` and `esp_wifi_start()`
  can block the polling task.

### ESP-IDF setup

Follow the [basic example](../examples/esp-idf/basic) in this order.

1. Call `nvs_flash_init()`, `esp_netif_init()` and `esp_event_loop_create_default()`.
2. Use [`owlink_esp_idf_create_sta_netif()`](#owlink_esp_idf_create_sta_netif) to
   create the station interface so the port can register its handlers first.
3. Call `esp_wifi_init()` and immediately call [`owlink_esp_idf_port()`](#owlink_esp_idf_port).
4. In `app_main()`, initialise the manager, install the mutex and register any event callback.
5. Set `WIFI_MODE_STA` with `esp_wifi_set_mode()`, then call `esp_wifi_start()`.
6. Call `owlink_start()` and launch the polling task.

This excerpt covers steps 2 through 4.

```c
static owlink_t wifi;
static rtosal_freertos_mutex_t mutex;                  /* the lock, in your memory */
owlink_port_t port;
owlink_result_t result;
wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

(void)owlink_esp_idf_create_sta_netif();               /* a failure shows below */
ESP_ERROR_CHECK(esp_wifi_init(&cfg));
result = owlink_esp_idf_port(&port);                   /* OWLINK_ERR_NOT_INIT without the netif */
if (result == OWLINK_OK)
{
  result = owlink_init(&wifi, &port, NULL, WIFI_SSID, WIFI_PASSWORD);
}
if (result == OWLINK_OK)
{
  result = owlink_set_lock(&wifi, rtosal_freertos_lock,
                           rtosal_freertos_mutex_create_static(&mutex));
}
if (result != OWLINK_OK)
{
  printf("Wi-Fi: %s\n", owlink_result_name(result));
}
```

In the polling task, register the task handle before entering the loop.

```c
static void wifi_task(void *arg)
{
  TaskHandle_t self = rtosal_freertos_wake_self();     /* in the task that waits */

  (void)arg;
  if (self != NULL)
  {
    owlink_esp_idf_set_wake(rtosal_freertos_wake, self);
  }
  for (;;)
  {
    if (rtosal_freertos_wait(owlink_poll(&wifi)))      /* woken by the port's hook */
    {
      (void)owlink_wake(&wifi);
    }
  }
}
```

**Task notifications.** OpenRTOSAL uses notification index 0 by default. If another
part of your project uses that index, choose a free one below
`configTASK_NOTIFICATION_ARRAY_ENTRIES`. To select index 1 for the whole build,
add this to the project's `CMakeLists.txt`.

```cmake
idf_build_set_property(COMPILE_DEFINITIONS "RTOSAL_FREERTOS_NOTIFY_INDEX=1" APPEND)
```

Without a task handle, polling still runs on schedule. The example also checks
`esp_timer` on each pass to decide when to print status.

**Build.** The `ports/esp_idf/owlink/` component includes the core, mapping rules,
status lines and ESP-IDF port. Its directory contains only `CMakeLists.txt` so
ESP-IDF doesn't include other ports, tests or examples. Add `lib/OpenRTOSAL` as
a separate component with `REQUIRES OpenRTOSAL` for the lock and wake adapters.
OpenRTOSAL uses `PRIV_REQUIRES esp_timer`.

### ESP-IDF events and link

**Why handler order matters.** ESP-IDF runs handlers in registration order.
The port registers before creating the station interface. On disconnect, it records
the lost association before the interface clears its address. Otherwise a poll
between those operations could incorrectly report `IP_LOST`.

| Event | What the port does |
| --- | --- |
| `WIFI_EVENT_STA_START` or `WIFI_EVENT_STA_STOP` | Record whether the station is running. |
| `WIFI_EVENT_STA_CONNECTED` or `WIFI_EVENT_STA_DISCONNECTED` | Update the [ESP32 link record](#esp32-link-record), including the disconnect reason. |
| `IP_EVENT_STA_GOT_IP` or `IP_EVENT_STA_LOST_IP` | Wake the polling task to read the current address. |

Wi-Fi handlers release the spinlock before signalling the polling task.
The IP handler only signals the task. ESP-IDF can delay the lost-IP event until
a timer expires, so the port reads `esp_netif_get_ip_info()` directly.
`info()` shows the address only while associated. A disconnect clears the
address and ends TCP connections bound to it.

**Late events.** An explicit join or leave clears the previous failure and
association. The port filters events by SSID and reports `LEAVING` while waiting
for a disconnect. An event arriving after `leave_timeout_ms` for the same SSID
can still make the new join briefly look connected or fail once. This can happen
when only the password changes. See [ESP32 link record](#esp32-link-record)
for the rules on missing SSIDs and reason 8.

| Operation | ESP-IDF calls |
| --- | --- |
| Join | `esp_wifi_set_config()` followed by `esp_wifi_connect()`. The SSID and password fields accept up to 32 and 64 bytes respectively, without a trailing NUL at full length. |
| Leave | `esp_wifi_disconnect()` |
| Restart | Record `OFF` before `esp_wifi_stop()` and `esp_wifi_start()`. If no new `STA_START` arrives, `STARTING` times out with `DRIVER_ERROR`. |
| Clock | `esp_timer_get_time() / 1000` avoids a discontinuity when the RTOS tick counter wraps with a tick other than 1 ms. |
| Random value | `esp_random()` |
| RSSI and channel | `esp_wifi_sta_get_ap_info()` while associated |

### `owlink_esp_idf_create_sta_netif`

`esp_netif_t *owlink_esp_idf_create_sta_netif(void)`

Call this once after initialising the network stack and default event loop,
before `esp_wifi_init()`. It resets the link record to `OFF`, registers the
Wi-Fi and IP handlers for all event IDs, then calls `esp_netif_create_default_wifi_sta()`.
Don't create a second station interface. Subsequent successful calls return the
same pointer.

On failure, the function returns `NULL` and logs the SDK error with `ESP_LOGE`
under the `owlink` tag. The example checks for this failure later when
`owlink_esp_idf_port()` returns `OWLINK_ERR_NOT_INIT`.

### `owlink_esp_idf_port`

`owlink_result_t owlink_esp_idf_port(owlink_port_t *port)`

Call this after creating the station interface and initialising Wi-Fi, but
before setting the mode or starting the driver. This keeps the mode in RAM too.
Only a successful call writes to `*port`. It clears the structure, installs
seven callbacks and sets `ctx` to `NULL`.

| Result | Cause |
| --- | --- |
| `OWLINK_ERR_NULL` | The port pointer is `NULL`. |
| `OWLINK_ERR_NOT_INIT` | The station interface is missing or `esp_wifi_set_storage()` returned `ESP_ERR_WIFI_NOT_INIT`. |
| `OWLINK_ERR_PLATFORM` | The SDK rejected `WIFI_STORAGE_RAM` for another reason. |
| `OWLINK_OK` | The port is ready. |

Check the `owlink` error log for `ESP_ERR_INVALID_ARG` (null pointer),
`ESP_ERR_INVALID_STATE` (missing interface) or the SDK's storage error.

### `owlink_esp_idf_set_wake`

`void owlink_esp_idf_set_wake(owlink_wake_fn_t fn, void *arg)`

Register `fn(arg)` from any task. Pass `NULL` to remove the hook and its argument.
The function updates the hook under the spinlock and returns no value.

The port calls the hook for the six station events [listed above](#esp-idf-events-and-link).
It runs in the ESP-IDF event-loop task after the spinlock is released. Signal the
polling task with `rtosal_freertos_wake`, a semaphore or an event group, then return
immediately. Leave `owlink_wake()` to the polling task because it can take a mutex.

## Arduino

The library selects a file in `src/owlink_arduino*` based on your board.

| Board | Build selection | What can delay `loop()` |
| --- | --- | --- |
| [ESP32 core](#esp32-core) 3.0 or later | `ARDUINO_ARCH_ESP32` | Disconnecting while associated can take up to 100 ms. |
| [Pico W or Pico 2 W](#arduino-pico) | `ARDUINO_ARCH_RP2040` without mbed | Starting a join can take one attempt. Restarting reloads firmware. |
| [UNO R4 WiFi](#uno-r4-wifi) | `ARDUINO_UNOWIFIR4` with WiFiS3 | Each serial call can take 10 seconds if the module stops responding. |

In `setup()`, call [`owlink_arduino_port()`](#owlink_arduino_port) before
`owlink_init()` and before enabling station mode. On the UNO R4, omit
`WiFi.mode()` because `WiFi.begin()` selects station mode. Use a 250 ms poll
period on that board to reduce serial traffic.

Keep polling and status reads in `loop()`. This arrangement needs no mutex.
The Arduino ports don't provide a wake hook. See the
[basic sketch](../examples/arduino/basic) for the board-specific setup.

```c
owlink_port_t port;
owlink_config_t config;
owlink_result_t result;

(void)owlink_config_defaults(&config);
config.poll_period_ms = 250U;                          /* the UNO R4 WiFi only */
result = owlink_arduino_port(&port);                   /* the port first: it sets the core up */
if (result == OWLINK_OK)
{
  result = owlink_init(&wifi, &port, &config, WIFI_SSID, WIFI_PASSWORD);
}
if (result != OWLINK_OK)
{
  Serial.print("WiFi manager could not start: ");
  Serial.println(owlink_result_name(result));
}
else
{
  WiFi.mode(WIFI_STA);                                 /* not on the UNO R4 */
  (void)owlink_start(&wifi);
}
```

### ESP32 core

The build requires Arduino ESP32 3.0 or later. The port calls
`WiFi.persistent(false)` to keep credentials in RAM and
`WiFi.setAutoReconnect(false)` to let the manager control retries. The core may
still retry once after the first disconnect since boot. The manager cancels
that retry with `leave()` and preserves the original failure reason.

**Event order.** The port registers for all `WIFI_EVENT` IDs on the default
ESP-IDF loop after `Network.begin()` and before `WiFi.mode()` creates the
station interface. This lets the handler record a disconnect before the interface
clears its IP address. A `WiFi.onEvent()` callback would run too late on the
Arduino event queue. The handler stays registered even when `WIFI_OFF` removes
the core's event bridge. The [ESP32 link record](#esp32-link-record) handles
late events and pending disconnects.

| Operation | Behavior |
| --- | --- |
| Join | `WiFi.STA.connect()` copies the credentials and reports whether this attempt started. `WiFi.begin()` can return an earlier attempt's status. |
| Leave | `WiFi.disconnect()` waits up to 100 ms while associated. |
| Restart | Switch from `WIFI_OFF` to `WIFI_STA` with `WiFi.mode()`. A failed disconnect can prevent `WiFi.disconnect(true)` from powering off the radio. |
| Status | Read `WiFi.localIP()`, RSSI and channel while associated. |
| Timing and jitter | `millis()` and `esp_random()` |

### arduino-pico

**Open networks are unsupported.** In arduino-pico 6.5.0, `CYW43shim.cpp`
calls `strlen()` on the null password of an open network. The port sets
`no_open_networks` so configuration returns `OWLINK_ERR_UNSUPPORTED` before
the driver sees that password.

**Joining.** `WiFi.setTimeout(0)` disables the core's retries. Despite its name,
`WiFi.beginNoBlock()` can wait for one attempt. If it returns `WL_IDLE_STATUS`,
the manager reports `DRIVER_ERROR`. The chip's link code may still describe
the last attempt. The core copies the SSID but retains a password pointer,
so the port keeps its own password copy.

**Reading the link.** Each join recreates the interface. `LwipIntfDev::begin()`
clears the old address before DHCP, so the port passes `false, false` to the
[cyw43 join tracker](#cyw43-join-tracker). It reads `cyw43_wifi_link_status()`
and `WiFi.localIP()` because `WiFi.status()` combines several failure codes.

- `JOIN` without an address means `JOINING`. If DHCP never answers, the result
  is `JOIN_TIMEOUT`.
- A lost link reads `DOWN`. The core clears the join state, so recovery needs
  a fresh join.
- After `WiFi.disconnect()`, the port reports `LEAVING` while the driver still
  shows the old association.

**Restarting.** `WiFi.powerOff()` followed by `WiFi.powerOn(false)` reloads
the firmware while lwIP stays up. Restore the onboard LED after a restart if
your sketch uses it.

`info()` provides the address, RSSI and channel. The clock uses `millis()`
and jitter uses `rp2040.hwrand32()`.

### UNO R4 WiFi

WiFiS3 communicates over serial with the onboard ESP32-S3. These notes cover
bridge firmware 0.6.1 based on Arduino-ESP32 2.0.9. Use a 250 ms poll period.
If the module stops responding, **each call can block for 10 seconds**.

**Why a wrong password can look like a timeout.** The firmware caches status 3
on association and 0 after any disconnect. The manager can't distinguish a
wrong password from a missing access point. Both can end in `JOIN_TIMEOUT`
and trigger a restart after five failures by default. The port also checks
the live `+IPSTA` address before reporting `UP`. See [UNO R4 status](#uno-r4-status).

**Starting a join.** The port sends `+RECONNECT=0` through the WiFiS3 modem
transport to disable automatic reconnects. If the module doesn't answer,
the join fails. With `setTimeout(0)`, `WiFi.begin()` skips the connection wait.
When testing a network change on hardware, check whether the old status or
address survives `disconnect()` into the next `begin()`.

**Restarting a server.** `WiFi.end()` sends `+SOFTRESETWIFI`, which deletes
every socket and disconnects the station. End and restart your server object
afterward. The port avoids `+RESET` because it also resets the USB serial
bridge. WiFiS3 has no TCP keepalive, so a missing client may go unnoticed
until a write fails.

`info()` provides the address and RSSI. The clock uses `millis()`. For jitter,
`random(n)` uses the RA4M1 hardware random generator unless `randomSeed()`
switches it to `rand()`.

### `owlink_arduino_port`

`owlink_result_t owlink_arduino_port(owlink_port_t *port)`

Call this in `setup()` before enabling Wi-Fi so the ESP32 handler sees the
first `STA_START` event. On success, the function clears `*port`, sets `ctx`
to `NULL` and installs all seven callbacks.

| Board | Setup |
| --- | --- |
| ESP32 | Reset the link record to `OFF`, disable automatic reconnects and persistence, call `Network.begin()` and register the handler once with `esp_event_handler_instance_register()`. |
| arduino-pico | Reset the join tracker and call `WiFi.setTimeout(0)`. |
| UNO R4 WiFi | Call `WiFi.setTimeout(0UL)`. |

A null pointer returns `OWLINK_ERR_NULL` without changing anything. Otherwise
the Pico and UNO R4 return `OWLINK_OK`. On ESP32, initial network setup or
handler registration can return `OWLINK_ERR_PLATFORM`. Earlier setup steps
remain in effect and `*port` stays untouched. Once registered, the handler
survives later calls even if `Network.begin()` returns false.

The sketch must log errors itself. `owlink_result.h` provides C linkage so
both sketches and C++ ports can call `owlink_result_name()`.

## Port rules

The ports share the mapping functions in [owlink_map.c](../src/owlink_map.c).
They have no SDK dependencies, so [host tests](../tests/test_owlink.c) exercise
the same logic as the boards. See the M rows in [SCENARIOS.md](../SCENARIOS.md).

| Internal constants | SDK values | Ports |
| --- | --- | --- |
| `OWLINK_ESP_REASON_*` | `wifi_err_reason_t` | ESP-IDF and Arduino ESP32 |
| `OWLINK_CYW43_LINK_*` | `CYW43_LINK_*` | Pico SDK and arduino-pico |
| `OWLINK_WL_*` | `wl_status_t` | UNO R4 |

Each port checks these numbers at compile time with `_Static_assert` in C or
`static_assert` in C++. An SDK that changes a value will fail the build.

### ESP32 link record

ESP-IDF and Arduino ESP32 protect an `owlink_esp_record_t` with a spinlock.
`owlink_esp_link()` combines the recorded association with the live address.
An association without an address reads `NO_IP`. Both are required for `UP`.

**Start and stop.** `owlink_esp_on_start()` and `owlink_esp_on_stop()` track
station events. Before stopping the radio, `owlink_esp_mark_off()` sets `OFF`.
Only `STA_START` can change the record while the station is off.

**Join and leave.** Before calling the driver, `owlink_esp_on_join()` and
`owlink_esp_on_leave()` clear the association and stored failure. A join records
the target SSID and ends any pending leave. A leave clears the target SSID.

**Late events.** `owlink_esp_on_connected()` and `owlink_esp_on_disconnected()`
ignore an event naming a different SSID. They accept events with missing or
oversized SSIDs (more than `OWLINK_SSID_MAX_LEN` bytes) to avoid losing a
genuine failure.

When leaving an active association, `owlink_esp_leave_pending()` stays true
and the link reads `LEAVING`. Any `STA_DISCONNECTED` ends this wait, even
for a different SSID. A repeated leave preserves the wait. Leaving while
already disconnected starts no new wait. After `leave_timeout_ms`, an event
from the old association with the same SSID can look like a new event.

**Disconnect reasons.** `owlink_map_esp_reason()` maps reason 8
(`OWLINK_ESP_REASON_ASSOC_LEAVE`) to `DOWN` without overwriting a saved failure.
Other reasons produce `FAILED` using the [code mapping](../README.md#code-mapping).
Unknown codes mean `LINK_LOST`. A saved failure lasts until a join, leave,
radio stop or fresh `STA_START`.

### cyw43 join tracker

The Pico SDK and arduino-pico ports use `owlink_cyw43_join_t` to distinguish
three situations. Before joining, the port calls `owlink_cyw43_arm()`. A failed
start or radio restart calls `owlink_cyw43_disarm()`. `owlink_cyw43_link()`
maps driver codes outside −3 through 3 to `DOWN`.

1. **The attempt ended without an error code.** A wrong password can cause
   the driver to disconnect and return to code 0. Between an explicit join and
   the first `UP`, that means `FAILED` with `CONNECT_FAILED`. After `UP`, the
   same reading means `DOWN`.
2. **DHCP hasn't confirmed the address.** When `dhcp_running` is true and
   `dhcp_bound` is false, code 3 means `NO_IP` and the tracker stays armed.
   This applies to automatic reconnects too. Stacks that clear old addresses
   can pass `false, false`. For `info()`, `owlink_cyw43_counts_up()` checks
   code 3 without changing the tracker.
3. **The previous disconnect is pending.** `owlink_cyw43_leave()` with
   `associated` true reports `LEAVING` until the chip reports `DOWN` or
   the port arms the next join. Another leave preserves the wait.

### UNO R4 status

`owlink_wl_link()` combines the bridge's cached `wl_status_t` with the live IP address.

| Status | Reading |
|---|---|
| 3 (`WL_CONNECTED`) | `UP` with an address, `NO_IP` without (the firmware sets 3 on association) |
| 1 (`WL_NO_SSID_AVAIL`) | `FAILED`, `AP_NOT_FOUND` |
| 4 (`WL_CONNECT_FAILED`) | `FAILED`, `CONNECT_FAILED` |
| 5 (`WL_CONNECTION_LOST`) | `FAILED`, `LINK_LOST` |
| 255 (`WL_NO_MODULE`) | `FAILED`, `DRIVER_ERROR` |
| 0, 6 and the rest | `DOWN` (0 is also what a read the module doesn't answer returns) |

## Writing a port

Create an `owlink_port_t` for each station interface. The manager passes `ctx`
as the first argument to every callback. For one interface, you can use static
storage. For several, keep each interface's state in its own context.

The manager handles timing and releases its lock before calling the port.
Start operations promptly and report progress on later polls. Avoid adding
timers or sleeps in the port. Document any SDK calls that block. You can
protect driver data separately, as the ESP-IDF port does with its spinlock.

### The port's functions

All seven callbacks are required. A missing callback causes `owlink_init()`
to return `OWLINK_ERR_PORT`.

| Callback | Implementation |
| --- | --- |
| `join(ctx, ssid, password)` | Clear the previous attempt and start joining. Return `true` if it started. A `false` result causes `DRIVER_ERROR`. |
| `leave(ctx)` | Disconnect or cancel a join in progress and clear saved attempt data. |
| `link_status(ctx, &out)` | Fill in the [link reading](#the-link-reading). |
| `radio_restart(ctx)` | Power-cycle the radio or use the closest available reset. Enable the station interface again. |
| `now_ms(ctx)` | Return a millisecond counter that wraps at 2³². |
| `rand32(ctx)` | Return 32 random bits for retry jitter. |
| `info(ctx, &out)` | Provide IP address, RSSI and channel where available. This callback must be safe from any task. |

**Credentials.** If the driver needs credentials after `join()` returns, copy
them before returning. The application can reuse the original buffers after
a network change. A `NULL` password means an open network. Set `no_open_networks`
to `true` if the driver can't join one. The manager then rejects that configuration
with `OWLINK_ERR_UNSUPPORTED`. The default value is `false`.

**Connection details.** The manager clears `owlink_info_t` before calling `info()`.
Set the appropriate `has_*` flag for each value you supply. Store the first
address octet in `ip[0]`. Report an address only when `link_status()` would accept it.

### The link reading

Fill in `link`, `reason` and `raw` in `owlink_link_status_t`.

| Link | Meaning |
| --- | --- |
| `OWLINK_LINK_OFF` | The station interface is disabled. |
| `OWLINK_LINK_DOWN` | The interface is enabled and disconnected, with no reported failure. |
| `OWLINK_LINK_JOINING` | The driver is connecting or reconnecting. |
| `OWLINK_LINK_NO_IP` | The station has joined but still needs an address. |
| `OWLINK_LINK_UP` | The station has joined and has a valid address. |
| `OWLINK_LINK_FAILED` | The attempt failed. Supply the failure reason and driver code. |
| `OWLINK_LINK_LEAVING` | The driver is processing a disconnect requested by `leave()`. |

If the interface stays enabled after startup, use `DOWN` for an ordinary
disconnect. Reserve `OFF` for a disabled interface.

**Failure details.** For `FAILED`, set `reason` to the matching `owlink_reason_t`.
For `JOINING`, you can supply a failure from the current attempt if the driver
continues retrying. The manager uses that reason if the attempt times out.
A stale `AUTH_FAILED` could prevent a stalled driver from ever triggering a
restart. Clear old failures and use `OWLINK_REASON_NONE` for other states.
Put the platform code in `raw` so events and status lines can show it.

**Pending disconnects.** If the driver can detect an unfinished disconnect,
report `LEAVING` until it finishes or a new `join()` starts. In `STARTING` and
`BACKOFF`, the manager keeps polling and defers a due join for up to
`leave_timeout_ms` (300 ms by default, zero to skip). In `JOINING`, `CONNECTED`
and `RECOVERING`, the manager treats `LEAVING` as `DOWN`.

**Old connections.** After an explicit `join()`, verify that the association
and address belong to the new attempt. Document any cases the driver can't
distinguish. Let the driver handle its own reconnects during `RECOVERING`.

The credential and connection checks cover Pico SDK 2.3.0 (cyw43-driver and
lwIP), arduino-pico 6.5.0 and Arduino ESP32 core 4.0.0. ESP-IDF connection
events include the SSID.

### The lock hook

`typedef bool (*owlink_lock_fn_t)(void *arg, bool lock)`

The application installs this hook with [`owlink_set_lock()`](api.md#owlink_set_lock).
Use a regular mutex. The manager never takes it recursively or from an interrupt,
and releases it before driver calls and event callbacks. OpenRTOSAL adapters
such as `rtosal_freertos_lock` match this signature.

- `fn(arg, true)` waits for the mutex.
- `fn(arg, false)` releases it.
- Return `true` on success and `false` on failure.

| Failure | Effect |
| --- | --- |
| Initial mutex test | Either failure returns `OWLINK_ERR_LOCK`. The manager keeps its previous lock setting. |
| Taking the mutex | `OWLINK_ERR_LOCK` means the operation didn't run. |
| Releasing the mutex | `OWLINK_ERR_UNLOCK` means the lock state is unknown. The operation may already have taken effect. |
| Polling | Check `counters.lock_failures`. The poll function returns a wait time. |

### The wake hook

`typedef void (*owlink_wake_fn_t)(void *arg)`

If the platform supplies Wi-Fi events, let the application register a hook
and argument, as in [Pico W](#owlink_pico_w_set_wake) and
[ESP-IDF](#owlink_esp_idf_set_wake). A `NULL` hook disables notifications.

1. When the link or address may have changed, the port calls `fn(arg)`.
2. The hook signals the polling task and returns immediately. It must never
   block or take the manager's lock.
3. The polling task calls `owlink_wake()` followed by `owlink_poll()` to check
   the link immediately. Without a hook, the next scheduled poll handles the change.

Document whether the hook runs in a task, interrupt or driver call. This determines
which signalling mechanism is safe. OpenRTOSAL's `rtosal_wake_fn_t` matches the
hook signature. A semaphore or event group can also work.

### Adding a port

1. Implement the callbacks and configure `no_open_networks`.
2. Add the SDK mappings to `owlink_map.c` as pure functions. Add a host test
   and a row in [SCENARIOS.md](../SCENARIOS.md).
3. Verify numeric codes against the SDK constants at compile time. See the
   [Pico W assertions](../ports/pico_w/owlink_pico_w.c) for an example.
4. Provide a setup function that returns an `owlink_result_t` from the table below.
5. Document setup order, blocking calls, hook contexts and any driver limitations.

| Setup result | When to return it |
| --- | --- |
| `OWLINK_ERR_NULL` | A required pointer is null. |
| `OWLINK_ERR_NOT_INIT` | A prerequisite setup step hasn't run. |
| `OWLINK_ERR_PLATFORM` | The SDK rejected an operation. |
| `OWLINK_ERR_UNSUPPORTED` | The build lacks a required feature. |
| `OWLINK_OK` | Setup succeeded. |
