# Ports

Back to the [README](../README.md).

A port fills an `owlink_port_t` with the functions that drive one platform's Wi-Fi; the core
calls them and does all the timing. This page has each port's setup, the contexts its calls
and hooks run in, and its limits; the rules the ports share; and what a new port has to do.
Each core function, its results and its rules: [docs/api.md](api.md).

| Port | Platform | Setup |
|---|---|---|
| [Pico W](#pico-w) | `ports/pico_w`: the Pico SDK on the Pico W / Pico 2 W, bare metal or under FreeRTOS | [`owlink_pico_w_port()`](#owlink_pico_w_port); under an RTOS [`owlink_pico_w_set_wake()`](#owlink_pico_w_set_wake) |
| [ESP-IDF](#esp-idf) | `ports/esp_idf`: ESP-IDF v6.1 (FreeRTOS, the `esp_wifi` station) | [`owlink_esp_idf_create_sta_netif()`](#owlink_esp_idf_create_sta_netif), [`owlink_esp_idf_port()`](#owlink_esp_idf_port), [`owlink_esp_idf_set_wake()`](#owlink_esp_idf_set_wake) |
| [Arduino](#arduino) | `src/owlink_arduino*`: the Arduino ESP32 core 3.0 or later, arduino-pico (Pico W / Pico 2 W), the UNO R4 WiFi (WiFiS3) | [`owlink_arduino_port()`](#owlink_arduino_port) |

Also here: [Port rules](#port-rules) (`src/owlink_map.{h,c}`, shared by the ports) and
[Writing a port](#writing-a-port) (the port contract, the link reading, the lock and wake
hooks).

The setup functions return `owlink_result_t`, as the core's do: `OWLINK_OK`, or the
`OWLINK_ERR_*` code of the cause, which `owlink_result_name()` names for a log. Compare a
result with `OWLINK_OK`; never use it as a bool (`OWLINK_OK` is 0). Two setup functions
return something else: `owlink_esp_idf_create_sta_netif()` returns the netif the application
needs (NULL on failure), and `owlink_esp_idf_set_wake()` can't fail.

## One manager per port

Each port drives its platform's one station interface, and keeps its state in static
variables: the link record or join tracker, its event handlers, and on arduino-pico the
password copy its core keeps a pointer to. So a port serves one manager. Two managers on one
radio would be two owners: each would join its own network, leave the other's, and read the
other's link. Call a port's setup function for one manager, and keep that manager the radio's
only user.

The core has no global state: everything lives in each `owlink_t`. Managers on different
ports are independent, as on a board with two radios, or in the tests with their fake ports.

## Pico W

`ports/pico_w`, for the Pico SDK on the Pico W / Pico 2 W (`pico_cyw43_arch` with lwIP), bare
metal or under an RTOS. The port knows no RTOS.

- **Bare metal:** built and tested with `pico_cyw43_arch_lwip_threadsafe_background`. No
  lock: poll the manager and read its status from the superloop
  ([examples/pico/basic](../examples/pico/basic)).
- **Under an RTOS:** the same port, with the application's lock (`owlink_set_lock()`) and the
  port's wake hook ([`owlink_pico_w_set_wake()`](#owlink_pico_w_set_wake)): the port calls
  the hook when the station's link or address changes, so the polling task, waiting for the
  time `owlink_poll()` returned, wakes early and calls `owlink_wake()`. OpenRTOSAL
  (`lib/OpenRTOSAL`) has both for FreeRTOS (`rtosal_freertos_lock`, `rtosal_freertos_wake`);
  a FreeRTOS application uses `pico_cyw43_arch_lwip_sys_freertos`
  ([examples/pico/freertos](../examples/pico/freertos)). See
  [Pico W under an RTOS](#pico-w-under-an-rtos).
- **Build:** `ports/pico_w/CMakeLists.txt` defines the INTERFACE library `owlink_pico_w` (the
  core, the port rules, the status lines and this port; it links `pico_rand`). The
  application links a `pico_cyw43_arch_lwip_*` library and provides its `lwipopts.h`.
- **Setup:** `cyw43_arch_init()`, then [`owlink_pico_w_port()`](#owlink_pico_w_port), then
  `owlink_init()`; the station interface comes up (`cyw43_arch_enable_sta_mode()`, the boot
  bring-up) before `owlink_start()`. In short (the examples check each step the same way):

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

- **Blocking:** only `radio_restart()`, while the chip powers up and loads its firmware (the
  SDK's calls). The port itself waits for nothing.

### Pico W link and radio

- `join` = `cyw43_arch_wifi_connect_async()` (WPA2 AES; with a NULL password an open network,
  the SDK then picking the auth); `leave` = `cyw43_wifi_leave()`.
- The link comes from `cyw43_tcpip_link_status()`, which reports `DOWN`, never `OFF`. From the
  port's own `join()` until `UP`, `DOWN` means the attempt ended without a code (after a bad
  password the driver disassociates and resets its join state): `FAILED` with
  `CONNECT_FAILED` ([cyw43 join tracker](#cyw43-join-tracker)).
- **Before a join, the previous association's end:** `leave()` of an association (the netif
  link up) owes a `CYW43_EV_DISASSOC`, which resets the driver's join state; had it come
  after the next join started, it would end that join. So the link reads `LEAVING` until the
  code falls to `DOWN` (the event handled), and the manager holds the join meanwhile, on its
  own clock (`leave_timeout_ms`). In the poll mode the events are handled when the
  application calls `cyw43_arch_poll()` in its loop. When the join comes, a link still flagged
  up is taken down first (`netif_set_link_down()`, as the driver does on the event), so only
  this join's link-up counts, also after a same-SSID change of password. An event later than
  `leave_timeout_ms` can still end the new join: a spurious `CONNECT_FAILED`, then the usual
  backoff and retry.
- **The address counts once DHCP has confirmed it, after every join and rejoin**, the
  driver's own included. lwIP keeps the netif's address across a link-down and asks for it
  again at each link-up, so `cyw43_tcpip_link_status()` reports `UP` with the address held
  from before as soon as the link is up. Until DHCP has bound it (the router's ACK; a router
  that refuses it makes lwIP remove it, and a new lease then binds), 3 reads `NO_IP`, so
  `CONNECTED` never comes with an address the network may still refuse. With lwIP's address
  conflict check on (`LWIP_DHCP_DOES_ACD_CHECK`), the bind waits for that check too. With
  DHCP off (a static address) nothing changes. The rule is pure (`owlink_cyw43_link()` in
  `owlink_map.c`) and host-tested.
- `radio_restart` = `cyw43_deinit()` (the chip powered off, the driver reset) +
  `cyw43_arch_enable_sta_mode()` (powered up, firmware reloaded). lwIP stays up: the netif is
  removed and re-added, connections bound to the old address end, a listen PCB on any address
  survives. The LED on the Pico W is a CYW43 pin, so it goes off too: an application that
  uses it writes it again on `RADIO_RESTARTED`.
- **A static address.** Each time the driver brings the station interface up
  (`cyw43_cb_tcpip_init()`: in `cyw43_arch_enable_sta_mode()` at boot, and in the radio
  restart above), it adds the netif with no address and starts DHCP. So an application with a
  static address sets it after `cyw43_arch_enable_sta_mode()`, and again on
  `RADIO_RESTARTED`: under `cyw43_arch_lwip_begin()`, `dhcp_release_and_stop()` then
  `netif_set_addr()`. With DHCP off, code 3 counts as `UP` at once. Not set again after a
  restart, DHCP runs: the link reads `NO_IP` until a lease binds, and with no DHCP server the
  attempt times out.
- **A chip that doesn't power up** fails the next `join()` (`DRIVER_ERROR`), but the cyw43
  driver (1.1.0, pico-sdk 2.3.0) keeps the SPI bus it claimed for the failed bring-up: each
  later bring-up claims one more PIO state machine and two more DMA channels, and a Debug
  build asserts. So such a chip doesn't recover without a reset. Upstream:
  [georgerobotics/cyw43-driver#181](https://github.com/georgerobotics/cyw43-driver/issues/181).
- `now_ms` = `to_ms_since_boot()`, `rand32` = `get_rand_32()`. `info()`: the address, read
  under `cyw43_arch_lwip_begin()` and shown only when it counts (as above), and with it the
  RSSI from `cyw43_wifi_get_rssi()`; no channel.

### Pico W under an RTOS

The example is [examples/pico/freertos](../examples/pico/freertos) (FreeRTOS).

- **Lock:** the application's, with `owlink_set_lock()`, for one OpenRTOSAL's
  (`owlink_set_lock(&wifi, rtosal_freertos_lock, mutex)`). The port's join tracker is read
  and changed only under `cyw43_arch_lwip_begin()`, so `info()` (the status lines) is safe
  from another task too.
- **Wake:** [`owlink_pico_w_set_wake()`](#owlink_pico_w_set_wake), with
  `rtosal_freertos_wake` in the mode for FreeRTOS, `pico_cyw43_arch_lwip_sys_freertos`.
- **Setup:** `cyw43_arch_init()` runs in a task under FreeRTOS (the SDK needs the
  scheduler), then `owlink_pico_w_port()`, `owlink_init()` and `owlink_set_lock()`, from the
  task that will poll. The port waits for nothing; `radio_restart()` blocks in the SDK's
  calls, as above.

The example polls without a wake when the build has no netif callback:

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

Fills `*port`: zeroes it, sets the seven functions (`ctx` NULL), and disarms the port's
[cyw43 join tracker](#cyw43-join-tracker).

- **When:** after `cyw43_arch_init()` (under FreeRTOS, in a task), before `owlink_init()`,
  and before the manager polls: the tracker's reset isn't made under the cyw43 lock. Enable
  the station interface (`cyw43_arch_enable_sta_mode()`) before `owlink_start()`.
- **Results:** `OWLINK_ERR_NULL` for a NULL `port`, with nothing done; otherwise `OWLINK_OK`.
  It makes no SDK call that can fail.

### `owlink_pico_w_set_wake`

`owlink_result_t owlink_pico_w_set_wake(owlink_wake_fn_t fn, void *arg)`

The port calls `fn(arg)` on each change of the station netif's link or address: link up or
down (the old network's disassociation included, which ends `LEAVING`), the DHCP bind (also
of the same address as before), and the netif removed and added by a radio restart. These are
lwIP's `LWIP_NSC_LINK_CHANGED`, `LWIP_NSC_STATUS_CHANGED`, `LWIP_NSC_IPV4_ADDRESS_CHANGED`,
`LWIP_NSC_IPV4_SETTINGS_CHANGED`, `LWIP_NSC_IPV4_ADDR_VALID`, `LWIP_NSC_NETIF_ADDED` and
`LWIP_NSC_NETIF_REMOVED`, on the station netif only. A failed join (wrong password, no
network) leaves the netif alone: the next poll, at most `poll_period_ms` later, sees it. A
NULL `fn`: no more calls (its `arg` is dropped too).

- **Results:** `OWLINK_ERR_UNSUPPORTED`, doing nothing (`fn` and `arg` ignored), when the
  build lacks `#define LWIP_NETIF_EXT_STATUS_CALLBACK 1` in `lwipopts.h`; otherwise
  `OWLINK_OK`, a NULL `fn` included. Without the hook the manager still works: it sees each
  change at its next poll.
- **When:** after `cyw43_arch_init()`. The first call registers lwIP's netif extended-status
  callback; the hook and that registration are set under one hold of the cyw43 lock
  (`cyw43_arch_lwip_begin()`), since a callback added twice would point at itself and lwIP
  would loop in `netif_invoke_ext_callback()`. Later calls only change the hook. With
  OpenRTOSAL, call it in the task that waits, with that task's handle
  (`rtosal_freertos_wake_self()`).
- **Where `fn` runs:** always with lwIP's lock held, so it must return at once, never block,
  and never take the manager's lock (so it isn't `owlink_wake()` itself). In every arch mode
  it also runs synchronously inside the port's own calls, on the polling task (`join()`,
  `radio_restart()`, `cyw43_arch_enable_sta_mode()`): a wake of the polling task by itself
  only costs one extra check. Beyond that, by the cyw43 arch library:
  - `pico_cyw43_arch_lwip_sys_freertos`: tasks only, so `rtosal_freertos_wake` fits. **The
    mode for a FreeRTOS application**, as the SDK's docs say.
  - `pico_cyw43_arch_lwip_threadsafe_background`: the async context's low-priority interrupt
    **or** any task that releases the outermost cyw43 lock, so `fn` can't know its context.
    Fine on bare metal (set a flag); under FreeRTOS no OpenRTOSAL adapter fits: poll without
    a wake, or write a hook that checks the context (`portCHECK_IF_IN_ISR()`).
  - `pico_cyw43_arch_lwip_poll`: inside `cyw43_arch_poll()`, wherever the application calls
    it.

## ESP-IDF

`ports/esp_idf`, for ESP-IDF v6.1 (FreeRTOS, the `esp_wifi` station).

The event handlers only record what they see, under the port's spinlock. The manager runs in
its own task, which blocks until the time `owlink_poll()` returns or until the port's wake
hook ([`owlink_esp_idf_set_wake()`](#owlink_esp_idf_set_wake)) wakes it on a Wi-Fi or IP
event.

- **Locks:** the port's spinlock (a `portMUX_TYPE` critical section) guards only its own
  link record and wake hook, for a few instructions at a time, and the wake hook is called
  after it is released. The port takes no lock for the manager and never calls the manager's
  lock hook: an application that uses the manager from more than one task sets one with
  `owlink_set_lock()`, for one with OpenRTOSAL's FreeRTOS adapter (the component OpenRTOSAL,
  `lib/OpenRTOSAL`, with `REQUIRES OpenRTOSAL`):
  `owlink_set_lock(&wifi, rtosal_freertos_lock, mutex)`.
- **No NVS:** the port sets `esp_wifi_set_storage(WIFI_STORAGE_RAM)`, so the Wi-Fi
  configuration (the mode included, when [`owlink_esp_idf_port()`](#owlink_esp_idf_port) runs
  before `esp_wifi_set_mode()`) stays in RAM and no join writes flash. `nvs_flash_init()`
  stays in the application: with the default sdkconfig the driver itself uses NVS.
- **Blocking:** `esp_wifi_stop()` and `esp_wifi_start()` in `radio_restart()`, in the
  manager's task only (the SDK's calls).

### ESP-IDF setup

The order [examples/esp-idf/basic](../examples/esp-idf/basic) uses: `nvs_flash_init()`,
`esp_netif_init()`, `esp_event_loop_create_default()`;
[`owlink_esp_idf_create_sta_netif()`](#owlink_esp_idf_create_sta_netif) instead of
`esp_netif_create_default_wifi_sta()`; `esp_wifi_init()`, then
[`owlink_esp_idf_port()`](#owlink_esp_idf_port) right after it; `owlink_init()`,
`owlink_set_lock()` (`app_main` runs in a task), `owlink_set_event_cb()`;
`esp_wifi_set_mode(WIFI_MODE_STA)` and `esp_wifi_start()` (the boot bring-up);
`owlink_start()`; then the manager's task, which names its wake hook and polls.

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

The manager's task, with OpenRTOSAL's FreeRTOS adapter:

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

- **The wake** uses the task's notification `RTOSAL_FREERTOS_NOTIFY_INDEX` (0 by default;
  another index for the whole build with
  `idf_build_set_property(COMPILE_DEFINITIONS "RTOSAL_FREERTOS_NOTIFY_INDEX=1" APPEND)` in the
  project's `CMakeLists.txt`; it must be below `configTASK_NOTIFICATION_ARRAY_ENTRIES`).
  Without a task handle the task still polls on the poll's time, only never woken early.
- The example prints its status lines from the same task, on `esp_timer`'s clock, checked on
  each pass.
- **Build:** the component is `ports/esp_idf/owlink/` (named after its folder): the core, the
  port rules, the status lines and this port; the lock and the wake come from OpenRTOSAL's
  own component, which needs ESP-IDF's `esp_timer` (`PRIV_REQUIRES esp_timer`). The
  component's folder holds only its `CMakeLists.txt`: ESP-IDF counts every file under a
  component's folder as the component's, so the other ports, the tests and the examples stay
  out of it.

### ESP-IDF events and link

- **The handlers:** [`owlink_esp_idf_create_sta_netif()`](#owlink_esp_idf_create_sta_netif)
  registers two, before it creates the netif. The `WIFI_EVENT` handler (any id) records,
  under the spinlock, `STA_START` / `STA_STOP`, `STA_CONNECTED`, and `STA_DISCONNECTED` with
  its reason, in the [ESP32 link record](#esp32-link-record), then calls the wake hook. The
  `IP_EVENT` handler (any id) records nothing: on `IP_EVENT_STA_GOT_IP` and
  `IP_EVENT_STA_LOST_IP` it only calls the wake hook, so the manager's task reads the
  address now.
- **Registration order:** ESP-IDF runs an event's handlers in the order they were registered
  (its event loop docs, "Handler Registration and Handler Dispatch Order"), and the netif's
  own handlers come after the port's. So the port records "not associated" before the
  netif's disconnect handler clears the address, and never reads "associated, no address" in
  between (which would be a false `IP_LOST`). The IP handler only wakes the task, so its
  place among `IP_EVENT`'s handlers doesn't matter.
- **The record's rules** (in full under [ESP32 link record](#esp32-link-record)): a reason 8
  never replaces a kept failure. The port's own `join()` and `leave()` record "not
  associated" and clear a kept failure before the driver call, and `join()` records the SSID
  it joins: a `STA_CONNECTED` or `STA_DISCONNECTED` naming another SSID (a late event of the
  previous network, or any after `leave()`) changes nothing, except that any
  `STA_DISCONNECTED` ends a pending leave. One without a usable SSID (none, or longer than 32
  bytes) is taken, so a real failure is never dropped for it. A `leave()` of an association
  is pending until a `STA_DISCONNECTED` (or the next `join()`) comes, and the link reads
  `LEAVING` meanwhile: the manager holds the next join, polling, up to `leave_timeout_ms`, so
  the previous session's late events can't reach it. One that comes later than that and
  names the same SSID (a same-SSID change of password, or A, B and A again) can't be told from
  the new join's: it can make the join look connected for a moment, or fail it once.
- **Address:** read live with `esp_netif_get_ip_info()` (the lwIP netif's own address), and
  shown by `info()` only while associated. The link reading takes the address only from
  that: `IP_EVENT_STA_LOST_IP` changes no reading (ESP-IDF posts it only after its lost-IP
  timer, while lwIP removes the address the moment a lease expires); it only wakes the task
  early.
- `join` = `esp_wifi_set_config()` + `esp_wifi_connect()` (the SSID up to 32 bytes and the
  password up to 64, neither needing a terminator); `leave` = `esp_wifi_disconnect()`;
  `radio_restart` = `esp_wifi_stop()` + `esp_wifi_start()`, recording `OFF` first so a stale
  "up" can't be read before the new `STA_START` (a start that fails leaves the interface
  `OFF`: `STARTING` times out as `DRIVER_ERROR`).
- `now_ms` = `esp_timer_get_time() / 1000` (not the tick count, which jumps at its wrap unless
  the tick is 1 ms), `rand32` = `esp_random()`; RSSI and channel from
  `esp_wifi_sta_get_ap_info()`, which answers only while associated.
- A Wi-Fi disconnect clears the netif's address, which aborts the TCP connections bound to
  it: on ESP32 a TCP connection ends at any drop.

### `owlink_esp_idf_create_sta_netif`

`esp_netif_t *owlink_esp_idf_create_sta_netif(void)`

Resets the port's link record (`OFF`), registers the port's `WIFI_EVENT` handler and its
`IP_EVENT` handler (each once, any id, on the default event loop), then creates the default
station netif (`esp_netif_create_default_wifi_sta()`) and returns it. Once it has succeeded,
a later call returns the same netif and does nothing else.

- **When:** instead of `esp_netif_create_default_wifi_sta()`, after `esp_netif_init()` and
  `esp_event_loop_create_default()`, and before `esp_wifi_init()` and `owlink_esp_idf_port()`.
  It creates the netif itself so that its handler comes first
  ([registration order](#esp-idf-events-and-link)).
- **Returns** the netif, or NULL when a step failed, logged (`ESP_LOGE`, tag `owlink`:
  `station netif not created: <esp_err_to_name()>`). It returns the netif the application
  needs, so it isn't an `owlink_result_t`. The example ignores it
  (`(void)owlink_esp_idf_create_sta_netif();`): a failure shows as `owlink_esp_idf_port()`'s
  `OWLINK_ERR_NOT_INIT`.

### `owlink_esp_idf_port`

`owlink_result_t owlink_esp_idf_port(owlink_port_t *port)`

Sets the Wi-Fi storage to RAM (`esp_wifi_set_storage(WIFI_STORAGE_RAM)`), then fills
`*port`: zeroes it and sets the seven functions (`ctx` NULL). `*port` is written only on
`OWLINK_OK`.

- **When:** after `owlink_esp_idf_create_sta_netif()` and `esp_wifi_init()`, and before
  `esp_wifi_set_mode()` and `esp_wifi_start()`: the RAM storage then keeps the mode out of
  NVS too.
- **Results, in order:**
  1. `OWLINK_ERR_NULL`: `port` is NULL;
  2. `OWLINK_ERR_NOT_INIT`: the port's netif wasn't created
     (`owlink_esp_idf_create_sta_netif()` not called first, or it returned NULL);
  3. `OWLINK_ERR_NOT_INIT`: `esp_wifi_set_storage()` returned `ESP_ERR_WIFI_NOT_INIT`
     (`esp_wifi_init()` not called first);
  4. `OWLINK_ERR_PLATFORM`: `esp_wifi_set_storage()` refused for any other reason;
  5. `OWLINK_OK`.
- **Logged:** every failure (`ESP_LOGE`, tag `owlink`: `port init failed: <esp_err_to_name()>`,
  with `ESP_ERR_INVALID_ARG` for a NULL `port`, `ESP_ERR_INVALID_STATE` for a missing netif,
  or `esp_wifi_set_storage()`'s own code).

### `owlink_esp_idf_set_wake`

`void owlink_esp_idf_set_wake(owlink_wake_fn_t fn, void *arg)`

The port calls `fn(arg)` on each of the station's Wi-Fi events (`WIFI_EVENT_STA_START`,
`WIFI_EVENT_STA_STOP`, `WIFI_EVENT_STA_CONNECTED`, `WIFI_EVENT_STA_DISCONNECTED`) and IP
events (`IP_EVENT_STA_GOT_IP`, `IP_EVENT_STA_LOST_IP`: the address got or lost). A NULL `fn`:
no more calls (its `arg` is dropped too). It only stores the hook, under the port's spinlock,
so it can't fail and returns nothing; safe from any task.

`fn` runs in ESP-IDF's event-loop task, after the port's spinlock is released: it must
return at once and never block, and never take the manager's lock (so it isn't
`owlink_wake()` itself). `rtosal_freertos_wake` fits (the manager's task, above); any other
signal works too (a semaphore or an event group).

## Arduino

`src/owlink_arduino*`, for the Arduino ESP32 core (3.0 or later), arduino-pico (Pico W /
Pico 2 W) and the UNO R4 WiFi (WiFiS3). One file per core, each built only on its own board
(`ARDUINO_ARCH_ESP32`, `ARDUINO_ARCH_RP2040` without mbed, `ARDUINO_UNOWIFIR4`), so all of
them sit in the library's one `src/` folder.

- **Setup:** [`owlink_arduino_port()`](#owlink_arduino_port) sets the core up: call it in
  `setup()`, before `owlink_init()` and before `WiFi.mode(WIFI_STA)` (the UNO R4 has no
  `mode()`: its `begin()` selects station mode).
- **No lock:** poll the manager and read its status from `loop()`. There is no wake hook.
- **The UNO R4's status** is a serial round trip to its WiFi module: give it a poll period of
  250 ms.

[examples/arduino/basic](../examples/arduino/basic) does it this way:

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

- **3.0 or later**; an earlier core stops the build with `#error`.
- `WiFi.setAutoReconnect(false)`, so the manager owns the joins, except one retry the core
  makes by itself on the first disconnect after boot, whatever that setting says (the
  manager's `leave()` cancels it and forgets its association, and an 8 never replaces a kept
  failure).
- `WiFi.persistent(false)`: the configuration stays in RAM, as `WiFi.STA.connect()` sets it
  on every join.
- **The event handler** is registered on ESP-IDF's default loop for `WIFI_EVENT` with
  `ESP_EVENT_ANY_ID`, right after `Network.begin()` creates that loop and before
  `WiFi.mode()` creates the netif, so it runs before the netif's disconnect handler
  (registration order, as in the [ESP-IDF port](#esp-idf-events-and-link)). Not with
  `WiFi.onEvent()`, whose callbacks come later, from the core's own event queue, after the
  netif has cleared the address. It stays registered while `WIFI_OFF` unregisters the core's own event
  bridge.
- The rules are the ESP-IDF port's ([ESP32 link record](#esp32-link-record)), the SSID filter
  and the `LEAVING` reading until a left association's `STA_DISCONNECTED` included.
- `join` = `WiFi.STA.connect()`: it reports whether the join started (`WiFi.begin()` returns a
  status that can be the last attempt's) and copies the credentials. `leave` =
  `WiFi.disconnect()`, which waits up to 100 ms while associated. `radio_restart` =
  `WiFi.mode(WIFI_OFF)` + `WiFi.mode(WIFI_STA)`, not `WiFi.disconnect(true)`, which skips
  the radio when the disconnect fails.
- The address is read live from `WiFi.localIP()` and shown by `info()` only while
  associated, with the RSSI and the channel. `now_ms` = `millis()`, `rand32` = `esp_random()`.

### arduino-pico

- `WiFi.setTimeout(0)`, so the core's join code makes no retries of its own.
- **No open networks:** the core's CYW43 shim (`CYW43shim.cpp`, in 6.5.0 and on its master
  branch) calls `strlen()` on the NULL password of an open network, which is undefined. So
  the port sets `no_open_networks`: `owlink_init()`, `owlink_init_networks()` and
  `owlink_set_network(s)` return `OWLINK_ERR_UNSUPPORTED` for an open network, before
  anything is joined. Once an arduino-pico release fixes the shim, the port will accept open
  networks from that version on.
- `join` = `WiFi.beginNoBlock()`, which returns as soon as the join has started;
  `WL_IDLE_STATUS` means the core couldn't start it (`DRIVER_ERROR`, so a chip that can't
  start joins still escalates to a radio restart). The chip's link code then still shows the
  previous attempt, so that code can't decide.
- The core copies the SSID but keeps the caller's password pointer in the CYW43 shim, so the
  port passes its own copy (the manager's strings can change with the network).
- `beginNoBlock()` ends and begins the interface each time, and `LwipIntfDev::begin()` zeroes
  the address before DHCP, so a previous network's address never shows (the port passes
  `false, false` to the [cyw43 join tracker](#cyw43-join-tracker)).
- `leave` = `WiFi.disconnect()`; while the chip's link code still shows the left association
  (its disassociation not handled), the link reads `LEAVING`, as in the Pico SDK port.
- The link comes from `cyw43_wifi_link_status()` and `WiFi.localIP()` (the core's
  `WiFi.status()` folds the failure codes into one). `JOIN` without an address is `JOINING`,
  so a DHCP failure ends as `JOIN_TIMEOUT`; a drop is `DOWN` (the core's link-down hook clears
  the join state: a fresh join each time).
- `radio_restart` = `WiFi.powerOff()` + `WiFi.powerOn(false)` (the chip power-cycled, lwIP
  up). The Pico W's LED is a chip pin: a sketch that uses it sets it again after a restart.
- `now_ms` = `millis()`, `rand32` = `rp2040.hwrand32()`; `info()` gives the address, RSSI and
  channel.
- **Blocking:** `beginNoBlock()` can wait for one join attempt; `radio_restart()` waits for
  the firmware load.

### UNO R4 WiFi

- Every call is a serial exchange with the board's ESP32-S3, which runs Arduino's bridge
  firmware (0.6.1, on Arduino-ESP32 2.0.9): use a 250 ms poll period.
- The firmware's status is a cached value: 3 on association, 0 after any disconnect whatever
  the reason, so a failed join can't be classified and ends as `JOIN_TIMEOUT`. A wrong
  password or a missing access point escalates to `+SOFTRESETWIFI` every five failures; the
  status lines' hint covers it. `UP` needs 3 and an address (`+IPSTA`, read live; the
  mapping is under [UNO R4 status](#uno-r4-status)).
- Before each join the port sends the firmware's `+RECONNECT=0` through WiFiS3's modem
  transport (WiFiS3 defines the command but has no call for it), so the module doesn't
  reconnect by itself; a module that doesn't answer it fails the join. `WiFi.begin()` with
  `setTimeout(0)` returns at once.
- `radio_restart` = `WiFi.end()` (`+SOFTRESETWIFI`: every socket on the module deleted, then
  a disconnect). Nothing is powered off, but `+RESET` would restart the board's USB-serial
  bridge too. A sketch with a server ends its server object and begins it again after a
  restart.
- `rand32` uses the RA4M1's TRNG through `random(n)`, with no `randomSeed()`, which would
  switch it to `rand()`. `now_ms` = `millis()`; `info()` gives the address and RSSI.
- If the module stops answering, each call waits WiFiS3's 10 s timeout.
- WiFiS3 has no TCP keepalive, so a vanished TCP client is noticed only when output to it
  fails.
- Whether the firmware's cached 3 or its address survive `disconnect()` into the next
  `begin()` of another network (the stale-association rule) is checked on the board.

### `owlink_arduino_port`

`owlink_result_t owlink_arduino_port(owlink_port_t *port)`, one definition per core.

Sets this board's core up, then fills `*port`: zeroes it and sets the seven functions
(`ctx` NULL).

- **When:** in `setup()`, before `owlink_init()` and before `WiFi.mode(WIFI_STA)` (the UNO R4
  has no `mode()`: its `begin()` selects station mode). The port first: it sets the core up
  and, on ESP32, sees the first `STA_START`.
- **What it does first**, by core:
  - ESP32: resets the link record (`OFF`), `WiFi.setAutoReconnect(false)`,
    `WiFi.persistent(false)`, `Network.begin()` (which creates the default event loop), then
    registers the port's `WIFI_EVENT` handler (`esp_event_handler_instance_register()`), once;
  - arduino-pico: disarms the join tracker, `WiFi.setTimeout(0)`;
  - UNO R4: `WiFi.setTimeout(0UL)`.
- **Results:**
  - every core: `OWLINK_ERR_NULL` for a NULL `port`, with nothing done;
  - the ESP32 core only: `OWLINK_ERR_PLATFORM` when `Network.begin()` returned false or the
    handler's registration failed; `*port` isn't written, and the earlier steps stand. Once
    the handler is registered, a later call returns `OWLINK_OK` whatever `Network.begin()`
    says;
  - otherwise `OWLINK_OK`. arduino-pico and the UNO R4 return only `OWLINK_ERR_NULL` or
    `OWLINK_OK`.
- Nothing is logged on Arduino: the sketch prints `owlink_result_name()`. The `.ino` and the
  `.cpp` ports link `owlink_result_name()` from C++: `owlink_result.h` declares it with C
  linkage.

## Port rules

`src/owlink_map.{h,c}` holds the ports' rules as pure functions, with no platform headers, so
the host tests (`tests/test_owlink.c`, the M rows of [SCENARIOS.md](../SCENARIOS.md)) run the
code the ports use: the platform code mappings, the ESP32 link record, the cyw43 join tracker
and the UNO R4 status read. It is internal to the ports.

The numbers are the platforms' own: `OWLINK_ESP_REASON_*` are ESP-IDF's disconnect reasons
(`wifi_err_reason_t`), used by the ESP-IDF and Arduino ESP32 ports; `OWLINK_CYW43_LINK_*` the
cyw43 link codes (`CYW43_LINK_*`), used by the Pico SDK and arduino-pico ports; `OWLINK_WL_*`
Arduino's `wl_status_t` values (`WL_*`), used by the UNO R4 port. Each port checks at compile
time (`_Static_assert` in C, `static_assert` in C++) that its SDK's names still have them, so
an SDK that renumbers fails the build instead of mapping wrongly.

`owlink_map_esp_reason()` turns an ESP-IDF disconnect reason into a link reading: 8 (our own
leave) is `DOWN`; every other reason is `FAILED` with the table's reason, and a reason not in
the table is `LINK_LOST`. The table is the README's [Code mapping](../README.md#code-mapping).

### ESP32 link record

`owlink_esp_record_t`, used by the ESP-IDF port and the Arduino ESP32 port: what the event
handlers saw, kept under the port's spinlock. The handlers call `owlink_esp_on_start()`,
`owlink_esp_on_stop()`, `owlink_esp_on_connected()` and `owlink_esp_on_disconnected()` (with
the event's SSID, and the reason); the port's own calls `owlink_esp_on_join()`,
`owlink_esp_on_leave()` and `owlink_esp_mark_off()`; `owlink_esp_link()` gives the link
reading, with the address the port reads live.

- An 8 (`OWLINK_ESP_REASON_ASSOC_LEAVE`, our own leave) never replaces a kept failure; any
  other reason in a `STA_DISCONNECTED` about the join is kept, and read as `FAILED` until the
  port's next `join()` or `leave()`, its radio stop, or the next `STA_START`.
- While `OFF` (before `STA_START`, after `STA_STOP` or the port's own radio stop) only
  `STA_START` changes anything. `owlink_esp_mark_off()`, before the port stops the radio,
  makes the record read `OFF` until the next `STA_START`.
- `UP` needs an association and an address; associated without an address is `NO_IP`.
- The port's own `join()` and `leave()` mark the record not associated and clear the kept
  failure at once, before the driver call. `join()` also records the SSID it joins (at most
  `OWLINK_SSID_MAX_LEN` bytes) and ends a leave still pending; `leave()` clears the joined
  SSID.
- **The SSID filter:** a `STA_CONNECTED` or `STA_DISCONNECTED` that names another SSID than
  the port's latest join (a late event of the previous network, or any after `leave()`, which
  cleared the joined SSID) changes nothing, except that a `STA_DISCONNECTED` ends a pending
  leave (below). One without a usable SSID (none, or longer than `OWLINK_SSID_MAX_LEN`) is
  taken, so a real failure is never dropped for it.
- **A pending leave:** a `leave()` of an association expects that association's
  `STA_DISCONNECTED`. Until any `STA_DISCONNECTED` (whatever SSID it names) or the next join
  comes, the leave is pending (`owlink_esp_leave_pending()`) and the link reads `LEAVING`, so
  the manager holds the next join (without blocking, up to its `leave_timeout_ms`) and the
  previous session's late events can't reach it. The `STA_DISCONNECTED` that ends it changes
  nothing else when it names an SSID, since `leave()` cleared the joined one. A `leave()`
  while not associated starts no new wait; a repeated `leave()` preserves a pending wait.
- **Limit:** a same-SSID event that comes after that time can't be told from the new join's.

### cyw43 join tracker

`owlink_cyw43_join_t`, used by the Pico SDK port and the arduino-pico port. The port's
`join()` arms it (`owlink_cyw43_arm()`, before the driver call); a radio restart, or a join
that didn't start, disarms it (`owlink_cyw43_disarm()`: no event of the old driver follows);
the port's `leave()` calls `owlink_cyw43_leave()`; `owlink_cyw43_link()` turns a cyw43 link
code into a link reading (codes outside -3..3 are `DOWN`). It tells three things apart.

- **An attempt that ends without a code.** `cyw43_wifi_join()` sets the join state before it
  returns, but an attempt can end back at 0 without a failure code staying visible (after a
  bad password the driver disassociates). So from the port's own `join()` until `UP`, `DOWN`
  means the attempt ended: `FAILED` with `CONNECT_FAILED`. After `UP`, `DOWN` is `DOWN`.
- **An address DHCP hasn't confirmed.** lwIP keeps the netif's address across a link-down,
  and each link-up asks DHCP for that address again, so `cyw43_tcpip_link_status()` reports
  `UP` as soon as the link is up. So code 3 counts as `UP` only once DHCP has bound the
  address (when DHCP runs on the netif), after every join and every rejoin of the driver's;
  until then it reads `NO_IP`, and an armed tracker stays armed. `owlink_cyw43_link()` takes
  `dhcp_running` (DHCP runs on the station netif) and `dhcp_bound` (it has bound the
  address); a port whose stack clears the address itself passes `false, false` (arduino-pico
  does). `owlink_cyw43_counts_up()` answers whether code 3 counts as `UP` without changing
  anything, for the port's `info()`.
- **A pending leave.** A `leave()` of an association owes a disassociation event, which
  resets the driver's join state: had it come after the next join started, it would end that
  join. `owlink_cyw43_leave()` with `associated` true (the link was up, so a disassociation
  event will come) makes the tracker read `LEAVING` until the code falls to `DOWN` (the event
  handled), which ends it; so the manager holds the next join without blocking. A repeated
  `leave()` preserves the wait. The port's next `owlink_cyw43_arm()` ends it too.

### UNO R4 status

`owlink_wl_link()` turns a UNO R4 status (the bridge firmware's cached value, Arduino's
`wl_status_t`) and the live address into a link reading:

| Status | Reading |
|---|---|
| 3 (`WL_CONNECTED`) | `UP` with an address, `NO_IP` without (the firmware sets 3 on association) |
| 1 (`WL_NO_SSID_AVAIL`) | `FAILED`, `AP_NOT_FOUND` |
| 4 (`WL_CONNECT_FAILED`) | `FAILED`, `CONNECT_FAILED` |
| 5 (`WL_CONNECTION_LOST`) | `FAILED`, `LINK_LOST` |
| 255 (`WL_NO_MODULE`) | `FAILED`, `DRIVER_ERROR` |
| 0, 6 and the rest | `DOWN` (0 is also what a read the module doesn't answer returns) |

## Writing a port

A port is an `owlink_port_t`: function pointers plus a context, `ctx`, passed back as each
function's first argument. Fill all seven: `owlink_init()` returns `OWLINK_ERR_PORT` for a
port without one. The functions keep their own return types (`join()` returns `bool`, the
others `void` or a number), not `owlink_result_t`.

- The manager never holds its lock while it calls any of them.
- A port knows no RTOS and takes no lock for the manager: that is the application's
  (`owlink_set_lock()`, the README's [Locks and waking](../README.md#locks-and-waking-rtos)).
  A port may guard its own state (the ESP-IDF port's spinlock).
- Ports keep no timers and never wait: the core does all the timing. Each port documents
  which of its SDK's calls block.
- A port that drives one interface may keep its state static, as these do, and then serves
  one manager ([One manager per port](#one-manager-per-port)). A port that drives several
  keeps each one's state behind `ctx`, one port structure per interface.

### The port's functions

| Function | Contract |
|---|---|
| `join(ctx, ssid, password)` | Start a join: `true` when it started, `false` when it could not start (the manager then fails the attempt with `DRIVER_ERROR`). Clears what the port kept from the previous attempt. Never keeps the `ssid` / `password` pointers after it returns: copy them if the driver needs them later (the manager's strings can change with the network). A NULL `password` is an open network |
| `leave(ctx)` | Leave the network (also an attempt in progress); clears what the port kept |
| `link_status(ctx, &out)` | Read the link: [the link reading](#the-link-reading) |
| `radio_restart(ctx)` | Power-cycle the radio, or the closest the platform offers, and bring the station interface up again |
| `now_ms(ctx)` | Milliseconds that wrap only at 2^32 |
| `rand32(ctx)` | 32 random bits, for the backoff jitter |
| `info(ctx, &out)` | The address, RSSI and channel where available (`owlink_info_t`, zeroed before the call: set each `has_*` flag with its value; `ip[0]` is the first number). Callable from any task, without the manager's lock (`owlink_get_info()`). The address only when `link_status()` would count it |
| `no_open_networks` | Not a function: `true` when the port can't join an open network (a NULL `password`). The manager then refuses one with `OWLINK_ERR_UNSUPPORTED` when it is configured (`owlink_init()`, `owlink_init_networks()`, `owlink_set_network(s)`), so `join()` never gets a NULL password. `false`, as a zero-filled structure has it: it can |

### The link reading

`link_status()` fills an `owlink_link_status_t`: `link`, `reason` and `raw`.

| `link` | Meaning |
|---|---|
| `OWLINK_LINK_OFF` | the interface isn't up. Ports whose interface is always up after the boot bring-up report `DOWN`, never `OFF` |
| `OWLINK_LINK_DOWN` | up, not joined, no failure reported |
| `OWLINK_LINK_JOINING` | joining, also the driver's own rejoin |
| `OWLINK_LINK_NO_IP` | associated, no address |
| `OWLINK_LINK_UP` | associated with an address |
| `OWLINK_LINK_FAILED` | the attempt failed: `reason` and `raw` say how |
| `OWLINK_LINK_LEAVING` | the port's `leave()` of an association hasn't finished (below) |

- **`reason`:** with `FAILED`, the failure (an `owlink_reason_t`). With `JOINING`, a failure
  this attempt already met while the platform keeps retrying by itself: the manager takes it
  as the attempt's result if the join times out. Never a code left from an earlier attempt:
  a driver that then hangs would fail with it every time and, with a reason that doesn't
  escalate (such as `AUTH_FAILED`), never reach a radio restart.
  With every other `link`, `OWLINK_REASON_NONE`.
- **`raw`:** the platform's own code, shown in the status lines (`Last failure: AUTH_FAILED
  (code 202)`) and passed on in the events' `raw`.
- **`LEAVING`:** the driver hasn't yet handled the disassociation of the association the
  port's `leave()` left, and its late event would end a join started now. A port reads it
  where it can see that. Before a join (`STARTING`, `BACKOFF`), the manager holds the next
  join, without blocking (it keeps polling), until the reading changes or `leave_timeout_ms`
  (300; 0 = no wait) has passed; the port's next `join()` ends `LEAVING`. Anywhere else
  (`JOINING`, `CONNECTED`, `RECOVERING`) it is read as `DOWN`.
- **After an explicit `join()`**, the previous association or address must not count as this
  join's; what a port can't tell apart, it documents (each port's section above). The
  credential and stale-association rules were checked against Pico SDK 2.3.0 (cyw43-driver
  and lwIP), arduino-pico 6.5.0 and the Arduino ESP32 core 4.0.0; ESP-IDF's event structures
  carry the SSID they are about. The driver's own recovery (`RECOVERING`) is untouched by
  these rules: only an explicit `join()` is held or checked.

### The lock hook

`typedef bool (*owlink_lock_fn_t)(void *arg, bool lock)`: the application's, given to
`owlink_set_lock()`, never the port's. `fn(arg, true)` takes the lock, waiting as long as it
takes; `fn(arg, false)` gives it back; each returns `true` when done and `false` when it
failed. `arg` is the one given to `owlink_set_lock()`, first as in every hook here.

- The manager never nests it and never holds it across a port call or the event callback, so
  a plain (non-recursive) mutex is enough. It is never called from an interrupt.
- Its shape is OpenRTOSAL's `rtosal_lock_fn_t`, so its adapters (`rtosal_freertos_lock`, ...)
  pass in directly.
- What the manager makes of a `false`: in a public call, a failed take is
  `OWLINK_ERR_LOCK` (the call changed nothing) and a failed give `OWLINK_ERR_UNLOCK` (the
  call took effect, and the lock is in an unknown state); `owlink_set_lock()`'s trial (a
  take, then a give) reports either as `OWLINK_ERR_LOCK` and doesn't keep the hook; the
  polling task's own failures are counted in `counters.lock_failures`. Each call's results:
  [docs/api.md#owlink_set_lock](api.md#owlink_set_lock).

### The wake hook

`typedef void (*owlink_wake_fn_t)(void *arg)`, for the ports that see Wi-Fi events
(`owlink_pico_w_set_wake()`, `owlink_esp_idf_set_wake()`). Such a port keeps the hook and its
`arg` from a setup call of its own, and calls `fn(arg)` in its event context when the
station's link or address may have changed; a NULL `fn` means no more calls.

- The hook must return quickly, never block and never take the manager's lock, so it is
  never `owlink_wake()` itself (which takes it).
- It signals the task that polls, with whatever the application chose (OpenRTOSAL's wake, a
  semaphore or an event group); that task then calls `owlink_wake()` and `owlink_poll()`, so
  the next poll runs at once instead of waiting out the poll period. Without a hook, an
  event is seen at the next poll, at most `poll_period_ms` later.
- `arg` is the one given with it. Its shape is OpenRTOSAL's `rtosal_wake_fn_t`
  (`rtosal_freertos_wake`, ...).
- A port documents where it calls the hook (an event task, an interrupt, inside its own
  calls), since that decides which adapter fits.

### Adding a port

- Fill the structure, and map the platform's codes in `owlink_map.c` (pure functions, with a
  [SCENARIOS.md](../SCENARIOS.md) row and a host test).
- Check the numbers against the SDK's names at compile time (`_Static_assert`, as
  `ports/pico_w` does), so an SDK that renumbers fails the build instead of mapping wrongly.
- A setup function of the port's own returns `owlink_result_t`: `OWLINK_ERR_NULL` for a NULL
  argument, `OWLINK_ERR_NOT_INIT` when a setup step that comes before it wasn't done,
  `OWLINK_ERR_PLATFORM` when the SDK refused a step, `OWLINK_ERR_UNSUPPORTED` for what the
  build leaves out, else `OWLINK_OK`.
- A platform that can't join an open network sets `no_open_networks`, rather than failing
  the join at run time: a configuration it can't serve is refused when it is given.
- Document the port as the sections above do: its setup, which of its calls block, where its
  hooks run, and what it can't tell apart.
