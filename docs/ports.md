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
[Port rules](#port-rules) explains how the supplied ports interpret driver events. The
store's backends, which keep the networks and the configuration on each platform's own
storage, are in [docs/storage.md](storage.md#backends), and the provisioning ports, which add an
access point and a setup page beside each station port, in
[docs/provisioning.md](provisioning.md#the-provisioning-port).

Four port features are optional: a [scan](#scanning) before joining, for the `STRONGEST` and
`SEEN` policies; a [health probe](#probes), a ping of the gateway; an
[internet probe](#internet-probes), a DNS query or an HTTP GET; and a
[BSSID join](#bssid-joins), for pinned networks and `scan_bssid`. A port offers them only where
its SDK can do them without blocking, with one exception: the UNO R4's probe.
[Roaming](#roaming) needs the scan and the BSSID join both.

| Port | Scan before joining | Health probe | Internet probe | BSSID join | Roaming |
| --- | --- | --- | --- | --- | --- |
| Pico W (Pico SDK) | Yes | Yes, when `lwipopts.h` sets `LWIP_RAW` | Yes, when `lwipopts.h` sets `LWIP_UDP` (HTTP also `LWIP_TCP`) | Yes, without a channel hint | Yes |
| ESP-IDF | Yes | Yes, with `esp_ping` | Yes, over sockets | Yes, with a channel hint | Yes |
| Arduino ESP32 | Yes | Yes, with `esp_ping` | Yes, over sockets | Yes, with a channel hint | Yes |
| arduino-pico | Yes | Yes | Yes | Yes, without a channel hint | Yes |
| UNO R4 WiFi | No: its scan holds `loop()` for seconds | Yes, but it holds `loop()` about 1 s per probe | No: its bridge's DNS and TCP calls block | No: its bridge joins by SSID only | No |
| MicroPython | No: `wlan.scan()` blocks | Yes, where the build has `socket.SOCK_RAW` ([README](../README.md#micropython)) | Yes, where the build has `socket` and `select.poll()` | Yes, without a channel hint | No |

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
includes the core, mapping rules, status lines, the lwIP probes (`src/probes/lwip/`) and the
port, and links `pico_rand`. The port is three files: `owlink_pico_w.c` (the setup, the wake
hook, the probes' glue), `owlink_pico_w_radio.c` (join, leave, the link and `info()`) and
`owlink_pico_w_scan.c`, sharing their state through `owlink_pico_w_internal.h`.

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

For the [health probe](#pico-w-scan-and-probe), `lwipopts.h` needs `LWIP_RAW 1` (and
`LWIP_ICMP`, on by default), as the examples set it. Without it the port offers no probe.

### Pico W link and radio

**Joining.** The port calls `cyw43_arch_wifi_connect_async()` with WPA2 AES or
a `NULL` password for an open network. A join by BSSID calls `cyw43_wifi_join()` itself,
with the same security and the channel hint, which `cyw43_arch_wifi_connect_bssid_async()`
doesn't pass. The pin holds for the join only: the driver's own rejoins go by SSID
([BSSID joins](#bssid-joins)). The port reads `cyw43_tcpip_link_status()`.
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
with the RSSI (`cyw43_wifi_get_rssi()`) and the access point (`cyw43_wifi_get_bssid()`).
It reads both under that lock while the station interface is up, so a radio restart
in another task can't come between the check and the reads. It reports the channel too, read
there with `CYW43_IOCTL_GET_CHANNEL` into a zeroed buffer (1 to 14, else none), but not while a
scan of the port's may still run, since a scan moves the radio off the station's channel. The
firmware's own roaming scans without telling the port, so a read during one can still give a
scanned channel.

### Pico W scan and probe

**Scanning.** The port calls `cyw43_wifi_scan()` and keeps up to 16 results, one per
access point, under the lwIP lock. The driver reports each access point in its own
context and can't cancel a scan. Its end shows only as `cyw43_wifi_scan_active()`
turning false, so the manager sees it at the next poll. `join()`, `leave()` and
`radio_restart()` abandon a scan still running: its late results are dropped. A new
scan waits while an abandoned one may still run, for at most 10 s; that round then
goes in list order. After a `scan_timeout_ms`, the join starts while the driver may
still be scanning.

**A result's channel.** The driver gives the chanspec's channel, which for a 40 MHz access
point is the centre of its two channels, not the control channel stations use. The port reads
the control channel (`ctl_ch`) from the driver's raw BSS record, where the record's version is
109 and its length reaches it (`owlink_cyw43_record_ctl_ch()`), and keeps it when it equals the
chanspec's channel or lies 2 from it (`owlink_cyw43_scan_channel()`); otherwise the chanspec's
channel, as before. `OWLINK_DEBUG_SCAN_TRACE` prints each result's record
([provisioning.md](provisioning.md#tracing)).

**Probing.** With `LWIP_RAW`, the port pings over an lwIP raw socket
(`src/probes/lwip/owlink_lwip_icmp.c`). The gateway is the station interface's own, never the
default netif, which can be the access point's. A gateway of 0.0.0.0 skips the
probe. The reply ends the probe and calls the wake hook. Other ICMP packets go on
to lwIP, so the board still answers pings. `leave()` abandons a probe in flight.
A send error, such as a hung driver's, is a failed probe.

**The internet probe.** With `LWIP_UDP` (HTTP also `LWIP_TCP`), the port runs the
[internet probes](#internet-probes) through `src/probes/lwip/owlink_lwip_dns.c` and
`owlink_lwip_http.c`, defined on by the target (`OWLINK_LWIP_DNS`, `OWLINK_LWIP_HTTP`). Its
starts, its reads, the deadline check in `link_status()` and the abandon in `leave()` run under
the lwIP lock; a probe's end calls the wake hook. The DNS server 0.0.0.0 is lwIP's first
(`dns_getserver(0)`, with `LWIP_DNS`); without one the probe is skipped.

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

The function clears `*port`, installs the seven required callbacks, `join_bssid`
and the scan functions, sets `ctx` to `NULL` and resets the [join tracker](#cyw43-join-tracker).
When lwIP has `LWIP_RAW` and `LWIP_ICMP`, it installs the probe too. Call it
after `cyw43_arch_init()` and before `owlink_init()`. The tracker reset runs
without the cyw43 lock, so finish setup before polling.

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
restart. A probe's reply wakes the task too. A join failure that leaves the
interface unchanged, such as a wrong password, and the end of a scan are
detected on the next poll.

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
  The port's own `portMUX_TYPE` spinlock protects only its own data: the link record,
  the wake hook and the scan's results. The probe's state has its own, in the shared
  `esp_ping` module.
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
status lines, the `esp_ping` probe (`src/probes/esp_idf/`) and the ESP-IDF port. Its
directory contains only `CMakeLists.txt` so ESP-IDF doesn't include other ports, tests or
examples. Add `lib/OpenRTOSAL` as a separate component with `REQUIRES OpenRTOSAL` for the
lock and wake adapters. OpenRTOSAL uses `PRIV_REQUIRES esp_timer`. The `owlink` component
also needs `lwip` privately, for `esp_ping`. The port is three files: `owlink_esp_idf.c`
(the setup, the event handlers, the wake hook, the probe's glue), `owlink_esp_idf_radio.c`
(join, leave, the link and `info()`) and `owlink_esp_idf_scan.c`, sharing the spinlock, the
link record and the netif through `owlink_esp_idf_internal.h`.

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
| `WIFI_EVENT_SCAN_DONE` | Copy the scan's results into the port's buffer, then wake the polling task. An abandoned scan's results are only freed. |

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
| Join | `esp_wifi_set_config()` followed by `esp_wifi_connect()`. The SSID and password fields accept up to 32 and 64 bytes respectively, without a trailing NUL at full length. By BSSID, the same configuration sets `bssid_set`, `bssid` and `channel` (0: none), and the driver joins that access point only. Without one, the driver's default fast scan joins the first access point of the SSID it finds, not the strongest. |
| Leave | `esp_wifi_disconnect()` |
| Restart | Record `OFF` before `esp_wifi_stop()` and `esp_wifi_start()`. If no new `STA_START` arrives, `STARTING` times out with `DRIVER_ERROR`. |
| Clock | `esp_timer_get_time() / 1000` avoids a discontinuity when the RTOS tick counter wraps with a tick other than 1 ms. |
| Random value | `esp_random()` |
| RSSI, channel and BSSID | `esp_wifi_sta_get_ap_info()` while associated |
| Scan | `esp_wifi_scan_start(NULL, false)`; the results through `esp_wifi_scan_get_ap_record()` at `SCAN_DONE`. `join()` and `leave()` call `esp_wifi_scan_stop()` on a scan still running. |
| Probe | An `esp_ping` session per probe. See below. |

### ESP-IDF probe

The probe is the shared module `src/probes/esp_idf/owlink_esp_idf_ping.{h,c}`, which the
Arduino ESP32 port uses too. It keeps its session, result and session count under its own
spinlock, never held across a call that allocates or while its notify hook runs; the ESP-IDF
port's notify wakes the polling task.

Each probe creates an `esp_ping` session with a count of 1 and the probe's timeout.
The gateway comes from `esp_netif_get_ip_info()` on the station interface, and 0.0.0.0
skips the probe. Each session has its own task and raw socket. It is deleted in its end
callback, and ESP-IDF frees it about 1 s later. The end of the current probe wakes the
polling task. `leave()` and the next probe stop the stored session, and only that one:
a session that ended by itself is already deleted.

- **At most two sessions alive.** A stopped session ends only when its `recvfrom()`
  times out, and every ICMP packet that reaches the board starts that timeout again,
  the board's own incoming pings included. With two unanswered sessions still open
  while ICMP arrives at least once per `health_timeout_ms`, each further probe reads
  as skipped until that traffic stops. A dead link stops it too, so the limit can't
  hide one. On a busy LAN it can hide a dead gateway, though.
- **The timeout is the manager's.** `esp_ping` restarts its own timeout on each foreign
  packet, so a session can outlive `health_timeout_ms`; the manager's own timeout decides.
- **Late replies.** A result counts only from the stored session. `esp_ping`'s echo id
  is its task handle's low 16 bits and its sequence restarts at 1, so an abandoned
  session's very late reply could, rarely, match a new probe.
- **Logs.** On a dead link, `esp_ping` logs `send error` with `ESP_LOGE` once per probe.

**The internet probe.** The socket modules `src/probes/esp_idf/owlink_esp_idf_dns.c` and
`owlink_esp_idf_http.c` ([Internet probes](#internet-probes)), which the Arduino ESP32 port uses
too. Every call comes from the polling task, so they need no lock and no task; nothing wakes the
polling task when a socket turns ready, and the manager reads at least every 20 ms while a probe
is in flight. The DNS server 0.0.0.0 is the station netif's main one
(`esp_netif_get_dns_info()`), an IPv4 address only; without one the probe is skipped. lwIP's
socket count (`CONFIG_LWIP_MAX_SOCKETS`, 10 by default) must leave two for the HTTP probe.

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
the seven required callbacks, `join_bssid`, the scan functions and the probe, and
sets `ctx` to `NULL`.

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

The port calls the hook for the station and scan events [listed above](#esp-idf-events-and-link),
in the ESP-IDF event-loop task, and at the end of a probe, in that probe's `esp_ping`
task. It always runs after the spinlock is released. Signal the
polling task with `rtosal_freertos_wake`, a semaphore or an event group, then return
immediately. Leave `owlink_wake()` to the polling task because it can take a mutex.

## Arduino

The library selects a file in `src/owlink_arduino*` based on your board.

| Board | Build selection | What can delay `loop()` |
| --- | --- | --- |
| [ESP32 core](#esp32-core) 3.0 or later | `ARDUINO_ARCH_ESP32` | Disconnecting while associated can take up to 100 ms. |
| [Pico W or Pico 2 W](#arduino-pico) | `ARDUINO_ARCH_RP2040` without mbed | Starting a join can take one attempt. Restarting reloads firmware. |
| [UNO R4 WiFi](#uno-r4-wifi) | `ARDUINO_UNOWIFIR4` with WiFiS3 | Each serial call can take 10 seconds if the module stops responding. With the health probes on, each probe takes about 1 s, or 2 s without a reply. |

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
| Join | `WiFi.STA.connect()` copies the credentials and reports whether this attempt started. `WiFi.begin()` can return an earlier attempt's status. By BSSID, `WiFi.STA.connect(ssid, password, channel, bssid)`. |
| Leave | `WiFi.disconnect()` waits up to 100 ms while associated. |
| Restart | Switch from `WIFI_OFF` to `WIFI_STA` with `WiFi.mode()`. A failed disconnect can prevent `WiFi.disconnect(true)` from powering off the radio. |
| Status | Read `WiFi.localIP()`, RSSI and `WiFi.BSSID()` while associated, and the channel from `esp_wifi_sta_get_ap_info()` (the joined access point's primary; `WiFi.channel()` is the radio's, which the background scan moves). |
| Timing and jitter | `millis()` and `esp_random()` |
| Scan | `WiFi.scanNetworks(true)`, then `WiFi.scanComplete()` from the polling task, which copies the results into the port's buffer at the end. |
| Probe | An `esp_ping` session per probe, through the same module as the [ESP-IDF probe](#esp-idf-probe), to `WiFi.gatewayIP()`. Nothing wakes `loop()`: the next poll sees the end. |
| Internet probe | The socket modules, as the [ESP-IDF port's](#esp-idf-probe); the DNS server for 0.0.0.0 is `WiFi.dnsIP(0)`. |

**Scanning.** The core's results live in a list that its event task frees and
reallocates when a scan ends, so only the polling task reads them, and the port never
calls `scanDelete()`. `join()` and `leave()` stop a scan still running with
`esp_wifi_scan_stop()`. While the core still runs a scan, a new one doesn't start and
that round goes in list order. Just as a scan ends, `scanNetworks(true)` can report a
start that didn't happen; the scan that just ended then counts, its results seconds old.

### arduino-pico

**Open networks are unsupported.** In arduino-pico 6.5.0, `CYW43shim.cpp`
calls `strlen()` on the null password of an open network. The port sets
`no_open_networks` so configuration returns `OWLINK_ERR_UNSUPPORTED` before
the driver sees that password.

**Joining.** `WiFi.setTimeout(0)` disables the core's retries. Despite its name,
`WiFi.beginNoBlock()` can wait for one attempt. If it returns `WL_IDLE_STATUS`,
the manager reports `DRIVER_ERROR`. The chip's link code may still describe
the last attempt. The core copies the SSID but retains a password pointer,
so the port keeps its own password copy. A join by BSSID passes it to
`WiFi.beginNoBlock(ssid, password, bssid)`, which copies it; the core takes no
channel hint, and its rejoins go by SSID ([BSSID joins](#bssid-joins)).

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

`info()` provides the address, RSSI, channel and BSSID. The core ignores the
result of its BSSID read, so the port reads into a zeroed buffer and takes all zero
as none. The clock uses `millis()` and jitter uses `rp2040.hwrand32()`.

**Scanning.** The port calls `cyw43_wifi_scan()` itself, as the Pico SDK port does,
rather than `WiFi.scanNetworks()`: the core keeps its results in a `std::map` that the
driver's callback writes while `scanNetworks()` may clear it. The port's buffer is
guarded by a `critical_section_t`, since under FreeRTOS the callback runs in the core's
lwIP task. The rules are the [Pico W's](#pico-w-scan-and-probe), stale scan and a result's
control channel included, and so is `OWLINK_DEBUG_SCAN_TRACE`. Its `info()` still gives
`WiFi.channel()`, the radio's current channel, which a scan moves.

**Probing.** The probe is the Pico W's lwIP raw socket, to `WiFi.gatewayIP()`. The port
takes no lwIP lock around it: the core wraps every `raw_*` and `pbuf_*` call, and
holding a lock there would deadlock. The probe's own state uses the same
`critical_section_t`. Nothing wakes `loop()`: the next poll sees the reply.

**The internet probe.** The Pico W's lwIP modules ([Internet probes](#internet-probes)), with
the same `critical_section_t` as their lock (never held across an lwIP call) and no notify. The
DNS server for 0.0.0.0 is `WiFi.dnsIP()`.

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

`info()` provides the address, RSSI and BSSID. While the board has an address, the
BSSID costs one more serial exchange (`+GETBSSID`) per `info()`, so per
`owlink_get_info()` and per call of the status lines. The clock uses `millis()`. For
jitter, `random(n)` uses the RA4M1 hardware random generator unless `randomSeed()`
switches it to `rand()`.

**No BSSID join.** `+BEGINSTA` takes an SSID and a password only, so the port has no
`join_bssid`: a pin or `scan_bssid` gives `OWLINK_ERR_UNSUPPORTED`.

**No scan.** `WiFi.scanNetworks()` holds `loop()` for the whole scan, seconds every
round, so the port offers none. `STRONGEST` and `SEEN` go in list order.

**The health probe is synchronous.** It is the one probe of all ports that holds
`loop()`. The port sends `+PING` as `WiFi.ping()` does, through the WiFiS3 modem
transport. The bridge firmware's ping waits out its 1 s interval before it answers.

| Cost | |
| --- | --- |
| Time per probe | about 1 s when answered, about 2 s when not, up to 12 s if the module hangs |
| Serial exchanges per probe | two with the gateway (`WiFi.gatewayIP()`, then `+PING`), one with a set `health_target`, plus `+FWVERSION` until the firmware version is known |
| `health_timeout_ms` | can't shorten any of it |

- **Bridge firmware 0.5.0 or later.** Older firmware answers `ERROR` to `+PING`, so the
  port asks for the version first and skips every probe below 0.5.0. A known version is
  kept. A module that doesn't answer `+FWVERSION` stays unknown and its probe is skipped;
  that costs 10 s per probe, though such a module normally reads `DOWN` first.
- **WiFiS3:** the port needs `ModemClass::timeout()`, in Arduino UNO R4 Boards 1.0.4
  and later (1.0.0 to 1.0.2 lack it). Built with 1.6.0.
- **A long period.** Use a `health_period_ms` of a few minutes on this board, such as
  300000 (5 minutes).
- A module that stops answering reads `DOWN` first, and the manager fails with
  `LINK_LOST` before any probe. The probe's value is the case where the module still
  answers but traffic doesn't pass.

### `owlink_arduino_port`

`owlink_result_t owlink_arduino_port(owlink_port_t *port)`

Call this in `setup()` before enabling Wi-Fi so the ESP32 handler sees the
first `STA_START` event. On success, the function clears `*port`, sets `ctx`
to `NULL` and installs the seven required callbacks, `join_bssid` and the scan
functions where the board has them, and its probe.

| Board | Setup |
| --- | --- |
| ESP32 | Reset the link record to `OFF`, disable automatic reconnects and persistence, call `Network.begin()` and register the handler once with `esp_event_handler_instance_register()`. |
| arduino-pico | Set up the port's critical section once, give it to the probe, reset the join tracker and call `WiFi.setTimeout(0)`. |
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

The scan buffer, the ICMP echo, the internet probe's bytes and the UNO R4's firmware check are
shared rules too.

| Function | What it does | Ports |
| --- | --- | --- |
| `owlink_scan_keep()` | Keep a result in a port's buffer: one per BSSID, the stronger reading; a full buffer swaps its weakest result for a stronger one. | every scanning port |
| `owlink_scan_set_ssid()` | Copy an SSID by its length (cyw43 gives 32 bytes without a terminator) and terminate it. | every scanning port |
| `owlink_cyw43_scan_may_start()` | Whether a scan may start while an abandoned one may still run, for at most a stale time. | Pico SDK, arduino-pico |
| `owlink_cyw43_record_ctl_ch()` | A scan result's control channel from the driver's raw BSS record: byte 100, read only when the record's version is 109 and its length at least 89; else 0. | Pico SDK, arduino-pico |
| `owlink_cyw43_scan_channel()` | The result's channel: the control channel when both are 1 to 14 and it equals the chanspec's channel or lies 2 from it, else the chanspec's. | Pico SDK, arduino-pico |
| `owlink_icmp_echo_build()` | Build an echo request: 8 bytes of header with its checksum, then 8 of payload. | Pico SDK, arduino-pico |
| `owlink_icmp_echo_match()` | Whether a packet, from its IPv4 header on, is the reply to an id and a sequence. The header's length is read from it; the checksum isn't checked. | Pico SDK, arduino-pico |
| `owlink_dns_query_build()` | Build a query for a name's A record, recursion desired, with an id: its length, 0 if it doesn't fit (`OWLINK_DNS_QUERY_MAX`, 271) or the name isn't valid. | the internet probe's ports, MicroPython |
| `owlink_dns_answer_parse()` | Read a reply as the answer to that query: `FOREIGN` (another id, not a response, another question: ignored), `ANSWER` (its RCODE and the first A record's address, CNAMEs before it skipped) or `MALFORMED` (ours, but cut short or broken). Names are skipped, never followed, so the walk is bounded by the reply's length. | the same |
| `owlink_http_request_build()` | Build the GET: `GET <path> HTTP/1.1`, `Host: <host>` (`:<port>` unless 80), `Connection: close`, `User-Agent: OpenWiFiLink`, sent by its length (`OWLINK_HTTP_REQUEST_MAX`, 457). | the same |
| `owlink_http_status_parse()` | Whether a response's first bytes decide its status line (13 bytes: `HTTP/1.x NNN` and a space or CR): the code, or -3 for a malformed line. | the same |
| `owlink_inet_ipv4_parse()`, `owlink_inet_host_valid()`, `owlink_inet_path_valid()` | A strict dotted IPv4 address (four parts of 0 to 255, no sign, no leading zero), and the configuration's host and path rules. | the core, the ports |
| `owlink_unor4_fw_has_ping()` | Read the bridge firmware's version: `PING` from 0.5.0, `NO_PING` below, `UNKNOWN` for no answer or not a version. | UNO R4 |
| `owlink_unor4_ping_ok()` | A `+PING` answer of 0 or more is a reply; `WL_PING_*` (-1 to -4) is not. | UNO R4 |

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

   A wrong password doesn't always end that way. On a Pico W (Pico SDK 2.3.0), the driver
   has also been seen to read code 1 (joining) for the whole `join_timeout_ms`, so the
   attempt ends as `JOIN_TIMEOUT` (raw 1), and on another attempt to fail as
   `ASSOC_FAILED`. Both count toward a radio restart: with the defaults, five of them before
   a connection restart the radio (`restart_after_failures`), which a wrong password doesn't
   fix. With several networks, a cooldown (`cooldown_ms`) rests the failing one meanwhile
   ([cooldown](api.md#cooldown)).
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

Seven callbacks are required. A missing callback causes `owlink_init()`
to return `OWLINK_ERR_PORT`. The [scan](#scanning), the [probe](#probes) and each
[internet probe](#internet-probes) kind are optional sets: leave a set's fields `NULL` when the
driver can't do it without blocking. Part of a set also returns `OWLINK_ERR_PORT`.
[`join_bssid`](#bssid-joins) is an optional callback of its own.

| Callback | Implementation |
| --- | --- |
| `join(ctx, ssid, password)` | Clear the previous attempt and start joining. Return `true` if it started. A `false` result causes `DRIVER_ERROR`. |
| `leave(ctx)` | Disconnect or cancel a join in progress and clear saved attempt data. |
| `link_status(ctx, &out)` | Fill in the [link reading](#the-link-reading). |
| `radio_restart(ctx)` | Power-cycle the radio or use the closest available reset. Enable the station interface again. |
| `now_ms(ctx)` | Return a millisecond counter that wraps at 2³². |
| `rand32(ctx)` | Return 32 random bits for retry jitter. |
| `info(ctx, &out)` | Provide IP address, RSSI, channel and BSSID where available. This callback must be safe from any task. |

**Credentials.** If the driver needs credentials after `join()` returns, copy
them before returning. The application can reuse the original buffers after
a network change. A `NULL` password means an open network. Set `no_open_networks`
to `true` if the driver can't join one. The manager then rejects that configuration
with `OWLINK_ERR_UNSUPPORTED`. The default value is `false`.

**Connection details.** The manager clears `owlink_info_t` before calling `info()`.
Set the appropriate `has_*` flag for each value you supply. Store the first
address octet in `ip[0]`, and the access point's MAC address in `bssid`, `bssid[0]`
first. Report an address only when `link_status()` would accept it.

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

### Scanning

`OWLINK_SELECT_STRONGEST` and `OWLINK_SELECT_SEEN` scan before choosing a network.
A port offers a scan with three callbacks, all of them or none.

| Callback | Implementation |
| --- | --- |
| `scan_start(ctx)` | Start a scan without waiting for it, and clear the port's results. Return `false` if it couldn't start; that round then goes in list order. |
| `scan_poll(ctx)` | Return `OWLINK_SCAN_RUNNING`, `OWLINK_SCAN_DONE` or `OWLINK_SCAN_FAILED`. Called from the polling task only, so the port may copy the driver's results here. |
| `scan_entry(ctx, index, &out)` | Copy result `index` of the port's buffer into `out`. Return `false` past the last one. Any task may call it. |

- **The buffer.** Keep up to 16 results under the port's own lock, one per access
  point, with `owlink_scan_keep()`. Copy each SSID by its length with
  `owlink_scan_set_ssid()`, since some drivers don't terminate it. `scan_entry()`
  reads only this buffer, never the driver's own list.
- **Results last until the next scan.** `leave()` and `join()` keep them, unlike
  what the port keeps for an attempt. `scan_start()` clears them.
- **Abandoning.** `join()`, `leave()` and a new `scan_start()` abandon a scan still
  running. Number each scan, and drop results that come from an abandoned one.
  Stop the driver's scan where it can: some drivers can't join while scanning.
- **Never block.** A driver whose scan waits for its results, such as the UNO R4's
  or MicroPython's, offers no scan.
- **Waking.** A port with a wake hook may call it when a scan ends. Otherwise the
  manager sees the end at its next poll.

### Probes

A health probe is one ICMP echo, a ping, to the gateway or to `health_target`. A port
offers it with two callbacks, both or none.

| Callback | Implementation |
| --- | --- |
| `probe_start(ctx, target, timeout_ms)` | Send one echo to `target`. A target of 0.0.0.0 is the station interface's gateway: resolve it before sending, and return `false` for 0.0.0.0. Return `false` when no probe could be sent: no gateway, no buffer, the port's own limit. `timeout_ms` is for SDKs that need one; the manager times the probe itself. |
| `probe_read(ctx)` | Return `OWLINK_PROBE_RUNNING`, `OWLINK_PROBE_OK` or `OWLINK_PROBE_FAILED` for the latest probe. Any task may call it. |

- **A send error is a failed probe, not a skipped one.** Once the packet is built,
  return `true` and let `probe_read()` report `FAILED`. A hung driver fails its sends,
  and that is the failure the probes are there to catch.
- **Abandoning.** `leave()` and the next `probe_start()` abandon a probe. Give each
  probe its own id and sequence number, or session, so a late reply never counts.
  An abandoned probe reads `RUNNING`.
- **Other packets.** A raw receive callback consumes only its own reply. Pass every
  other packet on, so the device still answers pings.
- **Never block.** The UNO R4's synchronous `+PING` is the one documented exception.
- **Waking.** A port with a wake hook calls it when a probe ends.
- **Helpers.** `owlink_icmp_echo_build()` and `owlink_icmp_echo_match()` build and
  match the echo ([Port rules](#port-rules)). On lwIP, `src/probes/lwip/owlink_lwip_icmp.{h,c}`
  is the whole probe (`owlink_lwip_icmp_setup()`, `_start()`, `_read()`, `_abandon()`,
  built with `OWLINK_LWIP_ICMP` or on arduino-pico, when lwIP has `LWIP_RAW` and `LWIP_ICMP`:
  `OWLINK_LWIP_ICMP_ON`):
  the port supplies the lock and unlock hooks and resolves the gateway. The lwIP calls run in
  whatever context the port makes legal. On ESP-IDF and the Arduino ESP32 core,
  `src/probes/esp_idf/owlink_esp_idf_ping.{h,c}` is the whole probe
  (`owlink_esp_idf_ping_setup()`, `_start()`, `_read()`, `_abandon()`): the port resolves the
  gateway and may supply a notify hook (ESP-IDF's wakes the polling task; the Arduino ESP32
  port has none). Each of these two ports' `leave()` abandons the probe after it releases its
  own lock.

### Internet probes

The [internet probe](api.md#internet-probe) is a DNS query of the port's own, or an HTTP GET
after resolving its host that way. A port offers each kind with two callbacks, both or none: a
pair missing leaves that kind refused (`OWLINK_ERR_UNSUPPORTED`), half a pair is
`OWLINK_ERR_PORT`.

| Callback | Implementation |
| --- | --- |
| `dns_start(ctx, probe)` | Start a query for `probe->host`'s address (A record) to `probe->dns_server` on port 53; 0.0.0.0 is the station's DNS server: resolve it, and return `false` without one. Return `false` when no query could start (no socket or PCB, no buffer). Never block. |
| `dns_read(ctx, &code)` | From the polling task only. Advance the query (it may read what arrived, apply the deadline, free its socket), then return `OWLINK_PROBE_RUNNING`, `OWLINK_PROBE_OK` with the answer's RCODE (0 a pass), or `OWLINK_PROBE_FAILED` with -1, -2 or -3 ([the codes](api.md#internet-probe)). |
| `http_start(ctx, probe)` | Start a GET of `probe->path` from `probe->host` on `probe->port`: a strict dotted IPv4 host connects at once, a name is resolved first by a query of the port's own. As `dns_start()` otherwise. |
| `http_read(ctx, &code)` | As `dns_read()`: `OWLINK_PROBE_OK` with the status once the status line has arrived (the manager compares it with `inet_status`), `OWLINK_PROBE_FAILED` with -1, -2 or -3. |

`owlink_inet_probe_t` carries `dns_server[4]`, `host`, `path`, `port` and `timeout_ms`; `host` and
`path` are the configuration's strings, which stay valid while the manager uses them.

- **Every stage that is ready, at each read.** The reads come from the polling task only, as
  `scan_poll()`, so a port without callbacks (sockets) advances the probe there: the answer,
  the connect, the send, the status line, as far as they go. The manager reads at least every
  20 ms while a probe is in flight.
- **The deadline is the port's too.** Close the probe at `timeout_ms` from its start, on the
  port's clock, both in the read and in `link_status()`: after `LINK_OFF` or a `RECOVERING`, the
  manager stops reading without a `leave()`, and nothing may stay open. A port may report its
  own result there (-2 while HTTP still resolves); the manager's timeout gives -1 and comes
  second.
- **Abandoning.** `leave()` and the next start abandon a probe: its result no longer counts
  (a new query id, a new connection) and it reads `RUNNING`.
- **A shortage at the start is a skip.** Make every socket or PCB the probe needs in its start,
  so a lack of them is a skipped probe, never a mid-probe failure. A send that fails once the
  probe started is -1 (-2 while an HTTP probe still resolves its host).
- **Waking.** A port with a wake hook may call it when a probe ends.
- **Helpers.** `owlink_dns_query_build()`, `owlink_dns_answer_parse()` (names skipped, never
  followed: bounded by the reply's length, no recursion), `owlink_http_request_build()` and
  `owlink_http_status_parse()` build and read the bytes, and `owlink_inet_ipv4_parse()` tells a
  strict address ([Port rules](#port-rules)); `OWLINK_DNS_REPLY_MAX` (512),
  `OWLINK_HTTP_REQUEST_MAX` (457) and `OWLINK_HTTP_STATUS_MAX` (16) size the buffers.

The supplied modules, in `src/probes/`:

| Module | Built | Ports |
| --- | --- | --- |
| `lwip/owlink_lwip_dns.{h,c}` | with `OWLINK_LWIP_DNS` (the Pico target defines it) or on arduino-pico, when lwIP has `LWIP_UDP` (`OWLINK_LWIP_DNS_ON`) | Pico SDK, arduino-pico |
| `lwip/owlink_lwip_http.{h,c}` | with `OWLINK_LWIP_HTTP` or on arduino-pico, when lwIP has `LWIP_UDP` and `LWIP_TCP` (`OWLINK_LWIP_HTTP_ON`) | Pico SDK, arduino-pico |
| `esp_idf/owlink_esp_idf_dns.{h,c}`, `esp_idf/owlink_esp_idf_http.{h,c}` | with `ESP_PLATFORM` (ESP-IDF and the Arduino ESP32 core), or `OWLINK_SOCKET_HOST_TEST` on a POSIX host (the tests N01 and N02) | ESP-IDF, Arduino ESP32 |

Each has `_start()`, `_read()`, `_check()` (the deadline, for `link_status()`) and `_abandon()`;
the lwIP ones also `_setup()` with the port's lock and unlock hooks and an optional notify hook.
`_start()`, `_read()` and `_check()` take the port's `now_ms()` reading. The port resolves 0.0.0.0
to the station's DNS server before the start, and needs none for a strict IPv4 HTTP host, which
the module parses itself; the socket modules also take the DNS port (53).

- **lwIP (raw API).** Every lwIP call runs where the port makes it legal (the Pico SDK under
  `cyw43_arch_lwip_begin()`, arduino-pico through the core's wrappers), and the module's lock
  is never held across one. The DNS module makes a UDP PCB per query, connected to the server,
  freed by the poller at the read that finds the result, at the deadline, on abandon and on the
  next start (lwIP never frees a UDP PCB by itself). The HTTP module has two slots, each a TCP
  PCB, so a start finds one while the last is still being aborted; with both taken the start is
  a skip. The poller never makes a `tcp_*` call on a PCB once `tcp_connect()` returned
  `ERR_OK` on it: abandoning marks it, and its own callbacks (the poll one within 500 ms) abort
  it. A PCB never connected is aborted by the poller; one whose `tcp_connect()` failed, by
  whoever called it. The err callback, which every end of a PCB calls, is the one place a slot
  is released; it records -1 (a refused or reset connection) when the probe has no result yet.
  A result reached in a callback is recorded, then the PCB aborted. Memory: about 2.5 KB of
  code and 2.1 KB of static RAM for both (Cortex-M0+, `-Os`), plus lwIP's own PCBs and pbufs.
- **Sockets.** No task and no callback: each read advances the probe (non-blocking `recv()`
  for the DNS answer, `select()` with a zero timeout for the connect, the send and the status
  line), so every call comes from the polling task and no lock is needed. Both of the HTTP
  probe's sockets are opened at the start. A non-blocking `connect()` that gave `EINPROGRESS`
  is done when the socket turns writable, and `SO_ERROR` tells whether it connected. The request
  goes from an offset: a partial send goes on at the next read, `EAGAIN` is not yet, any other
  error is -1. Every `send()` passes `MSG_NOSIGNAL` (lwIP ignores it). The sockets are closed at
  the result, the deadline, on abandon and on the next start.

| Port | DNS server for 0.0.0.0 | Notes |
| --- | --- | --- |
| Pico SDK | lwIP's first (`dns_getserver(0)`, with `LWIP_DNS`); none: skipped | the lwIP modules under the lwIP lock (the reads too: they may free PCBs); a probe's end calls the wake hook |
| arduino-pico | `WiFi.dnsIP()` | the lwIP modules, `s_crit` as their lock, no notify |
| ESP-IDF | `esp_netif_get_dns_info()`'s main server on the station netif, an IPv4 one only | the socket modules |
| Arduino ESP32 | `WiFi.dnsIP(0)` | the socket modules |
| UNO R4 WiFi | none | no internet probe: the bridge's DNS and TCP calls block |
| MicroPython | `ifconfig()[3]` | `Cyw43Link` and `Esp32Link` over non-blocking sockets and `select.poll()` (POLLOUT for the connect, POLLHUP or POLLERR for a refusal), where the build has them |

### BSSID joins

A port that can join a given access point offers one more callback, optional.

| Callback | Implementation |
| --- | --- |
| `join_bssid(ctx, ssid, password, bssid, channel)` | As `join()`: clear the previous attempt, start joining without waiting, return whether it started. Join the access point `bssid` (6 bytes, `bssid[0]` first) only. `channel` is a hint, 0 when unknown: pass it on where the driver takes one and joins with it. |

- **When the manager calls it:** instead of `join()`, whenever the join targets an access
  point: a pinned network ([`owlink_init_networks_bssid()`](api.md#owlink_init_networks_bssid)),
  or with `scan_bssid` the strongest access point the scan saw
  ([Pinned access points](api.md#pinned-access-points)). The link reading and `leave()` are as
  for `join()`.
- **Without it** (NULL), the manager refuses pins and `scan_bssid` with
  `OWLINK_ERR_UNSUPPORTED` and calls only `join()`.
- **Share `join()`'s steps.** The supplied ports run both through one helper with an optional
  BSSID, so a join by BSSID takes every step `join()` takes: abandoning a scan, arming a join
  tracker, keeping a copy of the password.
- **The driver's own rejoins.** A driver that rejoins by itself may do so by SSID: document it.
  On cyw43 a pin holds for the join only. The driver's rejoins after a PSK key timeout, an ICV
  error or an RSN mismatch go by SSID, and the firmware's roaming stays on. So on the Pico SDK,
  arduino-pico and MicroPython rp2 the station can end up on another access point of the SSID,
  and `info()`'s BSSID can differ from the pin.
- **The connected BSSID.** Report it in `info()` (`has_bssid`, `bssid`) where the driver can
  read it. Read it into a zeroed buffer and take all zero as none: some SDKs leave the buffer
  untouched when they can't read it.

| Port | `join_bssid` | The connected BSSID in `info()` |
| --- | --- | --- |
| Pico SDK | `cyw43_wifi_join()` with `CYW43_CHANNEL_NONE`, never the hint: with a channel the CYW43439 finds no network (link -2) at once (a Pico W with the Pico SDK 2.3.0), while without one the same BSSID joins | `cyw43_wifi_get_bssid()`, under the cyw43 lock while the station is up |
| ESP-IDF | `bssid_set`, `bssid` and `channel` in `esp_wifi_set_config()` | `esp_wifi_sta_get_ap_info()` |
| Arduino ESP32 | `WiFi.STA.connect(ssid, password, channel, bssid)` | `WiFi.BSSID()` |
| arduino-pico | `WiFi.beginNoBlock(ssid, password, bssid)`, no channel | `WiFi.BSSID()` |
| UNO R4 WiFi | none: `+BEGINSTA` takes an SSID and a password only | `WiFi.BSSID()`, one more serial exchange |
| MicroPython | `connect(..., bssid=...)`, never `channel=`: `Cyw43Link` drives the same CYW43439, and `Esp32Link` takes none | none: neither driver reports it |

### Roaming

[Roaming](api.md#roaming) needs nothing new from a port: it uses the scan, `join_bssid()` and
`info()`'s RSSI and BSSID. A port with the scan and `join_bssid` can roam; without either, the
manager refuses roaming with `OWLINK_ERR_UNSUPPORTED`.

- **Scanning while connected.** A roam scan runs while the station is associated, and traffic
  pauses while the radio is off the station's channel. `scan_start()` must not drop the
  association. A refused start is retried later; the manager never forces one.
- **`info()` decides.** Without an RSSI or without the connected BSSID (`has_rssi`,
  `has_bssid`), no roam: report both where the driver can read them.
- **The move** is a `leave()` followed, once the link stops reading `LEAVING`, by a
  `join_bssid()`, as any join after a leave: the same link reading rules apply.

| Port | A roam scan while connected | Its own roaming |
| --- | --- | --- |
| Pico SDK | `cyw43_wifi_scan()` runs while associated (it refuses only with the interface down); a scan abandoned by `leave()` or `join()` can make the next start wait up to 10 s, as [above](#pico-w-scan-and-probe) | the cyw43 firmware's roaming stays on: it may move the station to another access point by itself, which `info()`'s BSSID shows |
| ESP-IDF | `esp_wifi_scan_start(NULL, false)` with the driver's defaults: up to 120 ms per channel, back on the home channel for 30 ms between channels, so about 2 s for 13 channels | none by default: the port's join leaves `rm_enabled`, `btm_enabled`, `mbo_enabled` and `ft_enabled` off, and `CONFIG_ESP_WIFI_ENABLE_ROAMING_APP` is off unless the project turns it on (then leave the manager's roaming off) |
| Arduino ESP32 | `WiFi.scanNetworks(true)`, on the same driver; not while the core still runs a scan | none: `WiFi.STA.connect()` leaves `rm_enabled`, `btm_enabled`, `mbo_enabled` and `ft_enabled` off, and core 4.0.0 is built without the roaming app (its ESP32-C3 build has 802.11k/v/r compiled in, unused) |
| arduino-pico | `cyw43_wifi_scan()`, as the Pico SDK | the cyw43 firmware's, as the Pico SDK |
| UNO R4 WiFi, MicroPython | no scan: no roaming | |

### Adding a port

1. Implement the callbacks, the optional scan, probe and `join_bssid`, and configure
   `no_open_networks`.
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
