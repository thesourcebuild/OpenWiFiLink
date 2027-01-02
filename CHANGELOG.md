# Changelog

OpenWiFiLink's versions, newest first. From 0.6.0 on, each version has an **Upgrading** list:
what can break, and how to fix it. Back to the [README](README.md).

## 0.16.0

The setup page, extended: it can ask for the application's own settings and save them with the
network, list the saved networks with Up, Down, Forget and Forget all, and take the
application's title, colours, logo and texts. The setup network's channel now follows the
board's last connection, MicroPython keeps its setup network up during a try, and a trace
switch shows the CYW43 ports' scan records.

### New

- **Fields on the setup page** (`owlink_prov_config_t.fields`, `field_count`, `check`,
  `check_user`): up to 6 of the application's settings (text, password, number, checkbox), each
  with a label, a length, `required` and a hint, checked by the handler and by the application's
  callback in the poll, and saved in the store's record with the network, in the same write.
  **Save settings** saves them alone. `owlink_prov_value(p, key)` reads them, and the new event
  `VALUES` says when they were saved (or not). See
  [docs/provisioning.md](docs/provisioning.md#fields).
- **The saved networks on the page:** listed by name in the manager's order, each with **Up**,
  **Down** and **Forget**, then **Forget all** (both erasing ones confirmed first). Each action
  is an edit of the record the page showed, so a stale tab gets "the list changed" and never
  erases a newer list; the manager is given the new list at once; the new event `NETWORKS`
  carries the store's result. See [the saved networks](docs/provisioning.md#the-saved-networks).
- **Customisation:** `page_title`, `accent`, `accent_dark` (CSS colours), `logo_svg`, and every
  page text replaceable through `text` and `text_count`, indexed by `owlink_prov_text_t` (English
  built in; the twin's `strings`). The default texts are now plain UTF-8, and every text and
  value is HTML-escaped. See [customisation](docs/provisioning.md#customisation).
- **The store's values** (`owlink_store_read_values()`, `owlink_store_value()`,
  `owlink_store_values_t`): up to 480 bytes of sorted `key`/`value` pairs in every record, beside
  the networks; `owlink_store_save()` keeps them. **`owlink_store_edit()`** rewrites the current
  record in one save: put a network first, move one, forget one, set or remove values, checked
  against the sequence the caller saw (`OWLINK_ERR_STALE` when it changed). The twin:
  `Store.read_values()`, `Store.edit()`, `store_value()`. See
  [docs/storage.md](docs/storage.md#edit).
- **Build-wide switches:** `OWLINK_STORE_NETWORKS_MAX` (1 to 8, default 4, 2 on the UNO R4 WiFi),
  `OWLINK_PROV_FIELDS_MAX` (0 to 6, default 6, 0 on the UNO R4 WiFi), `OWLINK_PROV_NETWORK_EDIT`
  (1) and `OWLINK_WEB_BODY_MAX`; the root CMake project and the ESP-IDF component pass the first
  three when set (cache variables). See [the switches](docs/provisioning.md#the-switches).
- **One request buffer** for the web server's 3 connections, read one request at a time, which
  pays for the fields' RAM; a request body of up to 1664 bytes by default (a longer one is read
  to its end and answered with a page saying a field is too long).
- **The kept channel:** where the setup network stays up while the station joins (the Pico SDK,
  ESP-IDF, Arduino ESP32, MicroPython on the Pico W and Pico 2 W), a session starts the access
  point at once on the channel of the board's last connection this boot, read from the manager's
  `owlink_get_info()`, and scans with it up; the scan's rule applies only without one. The board
  usually rejoins that network, so the access point doesn't move and the phone keeps the page.
- **The Pico SDK port's channels:** a scan result's channel is the access point's control
  channel, read from the driver's raw record (`ctl_ch`; the driver gives a 40 MHz access point's
  centre channel), through the new `owlink_cyw43_record_ctl_ch()` and
  `owlink_cyw43_scan_channel()`; arduino-pico's scan does the same. The Pico SDK's `info()` now
  reports the station's channel, so its status lines show it.
- **`OWLINK_DEBUG_SCAN_TRACE`** (off by default) prints each CYW43 scan result's record version,
  length, control channel, chanspec channel, the channel kept and its RSSI, on the Pico SDK and
  arduino-pico; the Pico example has the option. See
  [tracing](docs/provisioning.md#tracing).
- **MicroPython:** `Prov(ap_with_sta=None)`, True on the Pico W and Pico 2 W, keeps the access
  point up during a try, as the C ports do, so the page reaches "Connected … and saved" (it was
  left at "Joining"); the ESP32 stays False. `Prov(scan=True)` runs MicroPython's blocking scan
  (about 0.7 s on a Pico W) for the page's list, the channel and Improv's 0x04. The twin also has
  the fields, the saved networks and customisation, byte for byte with the C.
- **Examples:** two fields (a device name checked as a host name, and an MQTT server), a page
  title, the values printed at boot and on `VALUES`, and the two new event names. The Pico W
  examples keep the setup network for 60 s after a join. The ESP-IDF example reads its BOOT
  button through an interrupt.

### Fixed

- **"Bad request" on a first tap:** a browser opens spare connections ahead of the next tap and
  sends nothing on them. The handler answered such a connection 400 (5 s after it was accepted
  in 0.15.0), and the browser could take that as the next tap's answer (a first **Forget** or
  **Down** showed "Bad request"). An idle connection is now closed unanswered, 10 s after it was
  accepted.
- **Arduino ESP32's `info()` channel** was `WiFi.channel()`, the radio's channel, which the
  core's background scan moves; it is now the joined access point's primary channel
  (`esp_wifi_sta_get_ap_info()`).
- **The store's sequence within a boot:** a reload or a rescan no longer lowers the highest
  sequence, so a save after an erase writes a new number; an edit's sequence check relies on it.

### Docs

- **[docs/provisioning.md](docs/provisioning.md):** fields, the saved networks, customisation and
  the texts table, the switches and their memory, the kept channel, the web server's one request
  buffer and its limits, the events each write raises, the scan trace, arduino-pico's Debug
  Port for every trace, MicroPython's `ap_with_sta`, `scan` and channel notes, and field notes (a
  40 MHz router's channel, a browser's spare connections, the Pico W's stall at the join).
- **[docs/storage.md](docs/storage.md):** the values block, edits, how many networks, the
  1816-byte record and slot, the save keeping values, reload keeping the sequence.
- **[docs/api.md](docs/api.md):** the results of the new store functions, `OWLINK_ERR_STALE`
  and `OWLINK_ERR_NETWORKS` widened.
- **[docs/ports.md](docs/ports.md):** the Pico W's `info()` channel, a scan result's control
  channel and the two new helpers, arduino-pico's scan, Arduino ESP32's channel.
- **The Pico W can stall a phone at the join:** as the station joins, even on the access point's
  own channel, a phone may get nothing through for up to about 30 s on some joins; set
  `ap_linger_ms` to 60000 there, as the examples do.

### Upgrading

- **Saved records from 0.15.0 aren't read:** the record is now 1816 bytes, always written
  whole, and an older record is invalid. An upgraded board opens with nothing stored (its
  defaults, or provisioning) and is provisioned once more.
- **4 saved networks by default, was 8** (2 on the UNO R4 WiFi): a save or `data_fill()` with
  more returns `OWLINK_ERR_NETWORKS`. Build with `OWLINK_STORE_NETWORKS_MAX` up to 8 for more; the
  record always has room for 8, and a build with a smaller limit loads the first ones.
- **The store's slot is at least 1816 bytes** (`OWLINK_ERR_PORT` below it): a backend of your own
  reads and writes pieces of up to 1816 bytes. The shipped backends already have room.
- **The switches are build-wide:** set them for the whole build (CMake, ESP-IDF, arduino-cli
  build properties), never with a `#define` in one file or a sketch, since they change
  structures' sizes.
- **Two new events**, `OWLINK_PROV_EVENT_VALUES` and `_NETWORKS`, appended to the enum: an
  event-name table indexed by the id needs two more names (the examples' and the twin's
  `EVENT_NAMES` have them).
- **`owlink_store_save()` keeps the stored values**; to change them, use `owlink_store_edit()`.
- **The handler saves by edits:** the reload before a merge and after a save are gone. A try
  that joins keeps what the application saved meanwhile; the page shows such a save at its next
  action or the next boot.
- **Busy until the manager holds the list:** the page's Connect, actions and Save settings, and
  Improv's 0x01, are refused as busy while a request to the manager is owed or no reading has
  confirmed the last list the handler gave it.
- **No timeout with nothing to give back:** a session on a board with nothing saved (and no
  network joined yet), or after **Forget all**, no longer ends on `timeout_ms`, so the board stays
  reachable; `owlink_prov_stop()` still ends it. After **Forget all** the manager stays stopped
  with its old list: an application that starts it then reloads the store first.
- **The web server reads one request at a time:** an idle connection is closed unanswered 10 s
  after it was accepted; a request that starts and stalls is answered 400 5 s after its first
  byte (0.15.0: 5 s after the connection was accepted).
  A body over 512 bytes is now read (up to `OWLINK_WEB_BODY_MAX`), and a longer one gets a page,
  not 400.
- **The page's bytes changed** (the texts in UTF-8, the new parts), and the Improv firmware
  version is 0.16.0.
- **The setup network's channel:** on the ports whose access point stays up while the station
  joins, a session begun after a connection this boot starts its access point at once on that
  channel, so an Improv network is no longer tried before it is up (0.15.0's scan-first rule now
  applies only without a kept channel). On the Pico SDK and arduino-pico,
  `owlink_get_scan_entry()`'s channel for a 40 MHz access point is its control channel, where it
  was the centre; on the Pico SDK a setup network that didn't move lingers `ap_linger_ms`, not
  always 30 s; and on Arduino ESP32 `info()`'s channel is the joined access point's primary.
- **MicroPython on the Pico W** keeps the access point up during a try (`ap_with_sta` True): the
  station reaches only its own subnet until the session ends, and the session's end resets the
  station, which then rejoins (a few seconds). Pass `ap_with_sta=False` for 0.15.0's behaviour.
  With `scan=False` (the default) and no kept channel, the access point may move at the join:
  set `ap_channel` to the router's channel, or `scan=True`.
- **CMake:** the root project's library is now `owlink_core` (the manager and the sources no
  switch changes) under `owlink` (the store, the handler and the web server); an application
  still links `owlink`.
- **Sizes** (Cortex-M0+, x86-64 in brackets): `owlink_prov_t` 7012 to 8332 bytes (7584 to 9016)
  with the defaults, 5816 with the UNO R4's; `owlink_store_t` 1364 to 1848 (1392 to 1872);
  `owlink_store_data_t` 1404 to 956 at 4 networks (1488 to 1008), 732 at 2. Code at `-Os`: the
  handler about 15.6 KB, the pages 10.9 KB, the store 5.5 KB. The UNO R4 example leaves about
  3.9 KB between its heap and stack (0.15.0: 2.5 KB).
- **The version is 0.16.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- The manager's behaviour, every existing function's signature, and every result code's number
  (no new codes: the store's edit reuses `OWLINK_ERR_STALE`).

### Tests

- C: K11 (values and edits; `tests/test_owlink_store.c` built at 4, 2 and 8 networks); V12 to
  V17 (fields, the saved networks, customisation, the build without fields or editing and the
  UNO R4's, in their own targets, and the shared request buffer); V04c's kept-channel cases; M16
  (the CYW43 channel helpers); V02, V06 and V06c repinned.
- MicroPython: P19's edits, P23's fields, saved networks and pages, `ap_with_sta`, `scan` and
  the kept channel.
- On boards, with a phone: the classic ESP32 (ESP-IDF) and the Pico W (C): fields shown and
  saved with a network, a refusal, Save settings, Up, Down, Forget, Forget all, the values kept
  across a reboot; on the Pico W a session begun while connected starting on the router's
  control channel. MicroPython 1.30 on the Pico W: the page reaching "Connected", the blocking
  scan's 0.7 s, the kept channel. Not run on a board: the ESP-IDF kept channel, the Arduino
  ESP32 and arduino-pico changes, and the scan trace (built and checked only).

## 0.15.0

A person can give the board a network without rebuilding the firmware: from a phone, through the
board's own access point and a setup page, or from a computer, over Improv Wi-Fi on a serial
port. The board tries the network first and saves it through the store only when it joins.

### New

- **The provisioning handler** (`src/extensions/provisioning/owlink_prov.{h,c}`): an object of its
  own with its own poll and events, polled right after `owlink_poll()`; the manager doesn't change
  and doesn't know it exists. A session starts when the application asks (`owlink_prov_start()`:
  when nothing is saved, a button, a menu), or after `cant_connect_ms` without a connection. A
  network received is tried: the manager joins it alone, and only a join saves it, merged with the
  stored networks and the stored configuration; a failure keeps what the board had. Events
  `STARTED`, `TRYING`, `SAVED`, `CONNECTED`, `FAILED`, `STOPPED`, and a status copy. See
  [docs/provisioning.md](docs/provisioning.md).
- **Retries within a try** are left to the manager's own backoff (a passing failure such as
  `ASSOC_FAILED` or `CONNECT_FAILED`): at most 4 joins, and the try ends at the failure that
  reaches `restart_after_failures`, before the manager's backoff ends in a radio restart, so a try
  never restarts the radio. A wrong password, no such network
  or the whole join timeout end the try at once.
- **The setup page:** a dropdown of the networks the board found (the 16 strongest, strongest
  first, each with a lock or "open" and its signal's bars) with **Other network…** for a name
  that isn't listed, a password with **Show password**, and a status page that follows the try
  in the background until the outcome comes (a plain reload without JavaScript). Phones'
  captive-portal checks are redirected to it, DNS answers every name with the access point, and
  on the Pico SDK the handler runs the DHCP server. Served on the access point only, during a
  session only.
- **The access point's channel:** where it stays up while the station joins (the Pico SDK,
  ESP-IDF, Arduino ESP32), a session scans first and starts it on the channel of the strongest
  network found, or of a network the board knows, so it needn't move (a phone may not follow a
  move, and the page then loses the board); after a join on another channel it lingers at least
  30 s.
- **Improv Wi-Fi over serial** on any serial port the application gives: Wi-Fi settings, state,
  device info and the networks found; and `tools/owlink_improv.py`, a client for a computer
  (`--mask` hides SSIDs and BSSIDs, `--no-reset` suits ESP32 boards).
- **A port for each platform:** the Pico SDK (link `owlink_prov_pico`: the access point beside
  the station, the page over lwIP's raw API, Improv over USB stdio), ESP-IDF (`WIFI_MODE_APSTA`
  at 20 MHz, the page over non-blocking sockets, Improv on a UART or USB-Serial-JTAG), and Arduino
  (`owlink_prov_arduino_port()` and `owlink_prov_serial_arduino()`: the ESP32 core, arduino-pico
  and the UNO R4 WiFi).
- **Serial helpers:** a lock-free ring (`serial/owlink_ring`), and an interrupt-driven driver for
  the RP2040/RP2350 hardware UARTs (`owlink_prov_uart_rp2_init()`), safe across both cores.
- **`owlink_store_reload()`:** the open store's slots read again, as open reads them, without
  `init()` or defaults; a failed read leaves the store open. The twin: `Store.reload()`.
- **Tracing:** `OWLINK_DEBUG_PROV_TRACE` (off by default) prints the page's requests, drops,
  state changes, refused access point starts and Improv commands through `OWLINK_DEBUG_PRINTF`;
  `owlink_prov_lwip_stats()` counts the page's connections.
- **Examples:** [examples/pico/provisioning](examples/pico/provisioning) (Improv over USB, or on
  uart1; presets `pico-w-provisioning` and `pico2-w-provisioning`),
  [examples/esp-idf/provisioning](examples/esp-idf/provisioning) (preset `esp-idf-provisioning`),
  [examples/arduino/provisioning](examples/arduino/provisioning) and
  [examples/micropython/prov_basic.py](examples/micropython/prov_basic.py).
- **MicroPython:** `micropython/owlink_prov.py` (`Prov`), its pages and Improv byte for byte with
  the C.

### Docs

- **[docs/provisioning.md](docs/provisioning.md):** the handler, its configuration, sessions and
  tries, the page, Improv, each platform's port and serial ports, tracing, and field notes (a
  router that ignores a board just reset, the Windows Wi-Fi list's lag, phones' captive checks).
- **MicroPython on a Pico W needs compiled modules:** the board can't compile `owlink.py` in its
  heap; `mpy-cross` them and copy the `.mpy` files (README). Use MicroPython 1.25 or later on the
  Pico W and Pico 2 W: before 1.25, `WLAN.active()` reads the link's state.
- **Applying a save:** initialise the manager with `data.has_config ? &data.config :
  &app_config` ([docs/storage.md](docs/storage.md#applying-a-save)).

### Upgrading

- **Nothing changes until provisioning is used:** the manager and the store behave as before, and
  no structure they use changed.
- **A board provisioned from nothing saves no configuration**, so the next open gives
  `has_config` false and the library's defaults. An application with its own configuration
  initialises the manager with `data.has_config ? &data.config : &app_config`, not
  `&data.config` alone.
- **New source files**, for a build that lists them by hand: `src/extensions/provisioning/`
  `owlink_prov.c`, `owlink_improv.c`, `owlink_web.c`, `owlink_dhcpd.c` and `serial/owlink_ring.c`;
  on the Pico SDK also `pico_sdk/owlink_prov_pico.c`, `lwip/owlink_prov_lwip.c` and
  `serial/owlink_prov_uart_rp2.c` (with `OWLINK_PROV_PICO=1`, `OWLINK_PROV_LWIP=1` and
  `OWLINK_PROV_UART_RP2=1`; or link `owlink_prov_pico`); on ESP-IDF `esp_idf/owlink_prov_esp_idf.c`
  and `esp_idf/owlink_prov_sockets.c`. The root CMake target and the ESP-IDF component build them
  (the component's `PRIV_REQUIRES` gains `esp_driver_uart` and `esp_driver_usb_serial_jtag`); the
  Arduino library compiles them already. Each platform file compiles to nothing elsewhere (the
  sockets interface to a stub that returns `OWLINK_ERR_UNSUPPORTED`).
- **lwIP's heap on the Pico SDK:** the setup page needs `MEM_SIZE` of about 16 KB (the Pico SDK
  examples' common `lwipopts.h` has 4000); the example sets it in its own `lwipopts.h`.
- **ESP-IDF:** create the access point's netif with `owlink_prov_esp_idf_create_ap_netif()`,
  after the station's and before `esp_wifi_init()`.
- **Arduino ESP32:** Improv on a `HardwareSerial` needs core 4.0 or later (the manager still
  supports core 3.0).
- **MicroPython:** copy `owlink_prov.py` (compiled) to use provisioning; on an ESP32 it needs a
  board with PSRAM (or the modules frozen into the firmware).
- **Sizes:** `owlink_prov_t` is 7000 bytes on a Cortex-M0+ (7576 on x86-64); the handler, the
  pages, Improv, DHCP and the ring add about 18.7 KB of code at `-Os`; the UART driver's rings
  1.5 KB.
- **The version is 0.15.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- The manager's behaviour, every existing function's signature and every result code's number;
  no new event or reason; the store's record format.

### Tests

- C: V01 to V11 (`tests/test_owlink_prov.c`, the handler with the real manager on a fake port, a
  fake network interface and a RAM store, pinned page and packet bytes; `tests/test_owlink_ring.c`
  under two threads), built a second time with `OWLINK_DEBUG_PROV_TRACE`; K10 (the reload); L02
  (the lwIP interface against lwIP's headers and a fake of its calls); N03 (the sockets interface
  on real sockets, on Linux).
- MicroPython: P23 (the twin's handler, its bytes against the C's, its platform paths).
- On a Pico W: Improv from a PC, the access point beside the station, the UART driver on its own
  loopback (bare metal, with UART stdio, and under FreeRTOS SMP with the polls on core 1), the
  setup page from a phone, the arduino-pico sketch, and MicroPython 1.30. On a classic ESP32: the
  ESP-IDF example (Improv with the access point up, the record in NVS, a reboot, a wrong
  password), the Arduino sketch, and MicroPython 1.30. The ESP32-S3 and C3: builds.

## 0.14.0

The networks and the whole configuration can be kept in the board's own storage and loaded at
boot, safe from a power cut during a save: the store, with a backend for every platform and an
interface for any other storage.

### New

- **The store** (`src/extensions/storage/owlink_store.{h,c}`): up to 8 networks (SSID, password
  or open, an optional pin) and every `owlink_config_t` field, in two slots of non-volatile
  storage. `owlink_store_open()` loads the newest valid record, `owlink_store_save()` writes the
  slot that isn't current and reads it back, `owlink_store_erase()` forgets both (a factory
  reset). A power cut during a save leaves the previous record loadable. The record is a fixed
  layout with a version and a length, fields only ever appended, and a CRC-32, so a firmware
  update needs no migration. See [docs/storage.md](docs/storage.md).
- **The application's defaults:** `owlink_store_open()` takes a callback
  (`owlink_store_default_fn`, named `app_owlink_store_load_default()` in the examples) that
  fills the result through the new `owlink_store_data_fill()` when nothing valid is saved; the
  store never saves them, so new firmware defaults reach boards that never saved.
- **Backends:**
  - **Pico SDK:** two flash sectors through `flash_safe_execute()`, interrupts off only for each
    erase and page (link the new `owlink_store_pico` library);
  - **ESP-IDF and the Arduino ESP32 core:** NVS, encrypted when the partition is;
  - **arduino-pico:** flash;
  - **UNO R4 WiFi:** data flash;
  - **every Arduino board:** one call, `owlink_store_arduino()`;
  - **any other storage** (SD, SPI flash, I²C EEPROM, FRAM) through a backend of four functions:
    init, read, write, erase ([the backend contract](docs/storage.md#the-backend-contract)).
- **`owlink_config_check()` and `owlink_networks_check()`:** the checks `owlink_init()` makes
  that need no port, so a configuration or a list can be checked before it is stored.
- **`OWLINK_ERR_STORAGE`** (16): the storage refused a read, a write or an erase, or a save read
  back different.
- **Examples:** [examples/pico/storage](examples/pico/storage) (bare metal and FreeRTOS SMP;
  presets `pico-w-storage` and `pico2-w-storage`), [examples/arduino/storage](examples/arduino/storage)
  and [examples/micropython/store_basic.py](examples/micropython/store_basic.py): each runs on
  the defaults until `s` on the serial console saves them, and `e` erases.
- **MicroPython:** `micropython/owlink_store.py` writes the same records (`Store`, with
  `load_default` and `store.loaded`, and `FileBackend`), and `owlink.py` gains `check_config()`
  and `check_networks()`.

### Docs

- **The cyw43 join tracker:** on a Pico W a wrong password has also been seen to read "joining"
  for the whole `join_timeout_ms`, ending as `JOIN_TIMEOUT`, or to fail as `ASSOC_FAILED`; both
  count toward a radio restart ([docs/ports.md](docs/ports.md#cyw43-join-tracker)).

### Upgrading

- **A new result code:** `OWLINK_ERR_STORAGE` is 16. A `switch` that names every code needs the
  case, and a table of codes sized by its own count the entry; `owlink_result_name()` knows it.
  Only the store returns it.
- **New source files**, for a build that lists them by hand: `src/extensions/storage/owlink_store.c`,
  and for the platform's backend `pico_sdk/owlink_store_pico_flash.c` (with
  `OWLINK_STORE_PICO_FLASH=1`, `pico_flash` and `hardware_flash`), `esp_idf/owlink_store_nvs.c`
  (with `nvs_flash`), or `arduino/owlink_store_rp2040.cpp` / `owlink_store_unor4.cpp`. The root
  CMake target builds the store; on the Pico SDK link `owlink_store_pico`; the ESP-IDF component
  builds the store and the NVS backend and now has `nvs_flash` in its `PRIV_REQUIRES`; the
  Arduino library compiles them already. Each backend compiles to nothing on other platforms.
- **The storage regions:** the Pico SDK backend's default region is the two sectors below the
  last 8 KB (12 KB on the RP2350) of the flash: 0x1FC000 on a Pico W. arduino-pico's is the two
  sectors below its file system. The UNO R4's is the first 4 KB of the data flash, which the
  core's EEPROM library also uses. An application that keeps its own data there moves one: the
  Pico SDK backend takes another offset. On a 2 MB board whose arduino-pico flash menu reserves
  no file system, the Pico SDK and arduino-pico regions overlap, so erase the store when
  switching between the two.
- **Nothing changes until the store is used:** `owlink_init()` checks as before (the same codes
  in the same order), and no structure the manager uses changed.
- **Sizes:** `owlink_store_t` is 1364 bytes on a Cortex-M0+ (1408 on x86-64) and
  `owlink_store_data_t` 1404 (1504); the backends' contexts add about 280 bytes (Pico SDK) or 2 KB
  (NVS, its blob cache). The core's code grew by about 130 bytes at `-Os` (the two checks); the
  store adds about 2.9 KB where it is linked.
- **MicroPython:** copy `owlink_store.py` next to `owlink.py` to use the store.
- **The version is 0.14.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- The manager's behaviour, every existing function's signature and every existing result
  code's number; no new event or reason.

### Tests

- C: K01 to K09 (`tests/test_owlink_store.c`, on a RAM fake storage that fails, tears or changes
  each step: round trips, the slots and sequences, power cuts and failures, the record's checks,
  every result, fixed bytes, the backend contract, the core's checks, the defaults); S33 counts
  17 codes.
- MicroPython: P19 to P22 (the twin's store, its bytes against the C's, `FileBackend`, the
  defaults).
- On a Pico W: the Pico SDK backend bare metal and under FreeRTOS SMP (saves while connected,
  the record kept across a reflash, the older record loaded when the newest is damaged, a save
  refused before the scheduler starts), the storage examples, and the Arduino example on
  arduino-pico.

## 0.13.0

The manager can check the internet beyond the router while connected: a DNS query or an HTTP GET
(the internet probe), with an event when the internet goes down and when it comes back.

### New

- **The internet probe** (off by default): with `inet_period_ms` set, a DNS query for
  `inet_host` (`OWLINK_INET_DNS`, of the new `owlink_inet_t`), or an HTTP GET of `inet_path`
  from `inet_host` on `inet_port` (`OWLINK_INET_HTTP`) that passes on `inet_status` (204), to
  `inet_dns_server` (0.0.0.0: the station's own), each probe within `inet_timeout_ms`. The first
  probe comes at the first poll that reads the link `UP` after `CONNECTED`, then one a period
  after each result. A dead upstream link, a DNS server that doesn't answer (the DNS kind, or
  HTTP by name) and a captive portal's redirect (the HTTP kind) fail it while the gateway's ping
  passes. See
  [Internet probe](docs/api.md#internet-probe).
- **The notices `OWLINK_EVENT_INTERNET_UP` and `OWLINK_EVENT_INTERNET_DOWN`:** `inet_failures` (2)
  failed probes in a row raise `INTERNET_DOWN`, and the station stays connected; the next pass,
  and the first of each connection, raise `INTERNET_UP`. They enter no state, carry the probe's
  code in `raw` and the connection's number, and the history keeps them. With `inet_rejoin` the
  limit rejoins with `NO_TRAFFIC` instead, as the health probes do. A pass proves the connection
  as a traffic OK report does.
- **The result codes:** an HTTP status, a DNS RCODE (0 a pass), or -1 (no answer), -2 (no
  address), -3 (a malformed reply).
- **`owlink_status_t.inet_on`, `inet_state`** (`OWLINK_INTERNET_UNKNOWN`, `_OK`, `_DOWN`, of the
  new `owlink_internet_t`) **and `inet_code`**; `counters.inet_probes`, `inet_failures` and
  `inet_skipped`; an `Internet` status line, and the notices' codes in the history lines.
- **Port functions** `dns_start()` / `dns_read()` and `http_start()` / `http_read()`, each pair
  both or none, the starts taking an `owlink_inet_probe_t`
  ([docs/ports.md](docs/ports.md#internet-probes)):
  - the Pico SDK and arduino-pico ports run them over lwIP's UDP and TCP
    (`src/probes/lwip/owlink_lwip_dns.{h,c}` and `owlink_lwip_http.{h,c}`);
  - ESP-IDF and Arduino ESP32 over non-blocking sockets
    (`src/probes/esp_idf/owlink_esp_idf_dns.{h,c}` and `owlink_esp_idf_http.{h,c}`);
  - the UNO R4 has none: its bridge's DNS and TCP calls block.
- **The shared helpers** in `owlink_map.h`: `owlink_dns_query_build()`,
  `owlink_dns_answer_parse()` (no recursion: names are skipped, never followed),
  `owlink_http_request_build()`, `owlink_http_status_parse()`, `owlink_inet_ipv4_parse()`,
  `owlink_inet_host_valid()`, `owlink_inet_path_valid()`.
- **MicroPython:** the same keywords, `INET_DNS` and `INET_HTTP`, the notices, `status()` keys,
  counters and line; `Cyw43Link` and `Esp32Link` run the probe over non-blocking sockets and
  `select.poll()`.

### Fixed

- **A BSSID join with a channel hint on the Pico SDK port** failed at once with
  `AP_NOT_FOUND` (cyw43 link -2) on a Pico W with the Pico SDK 2.3.0: the CYW43439 finds no
  network when `cyw43_wifi_join()` gets a channel hint, and joins the same BSSID without one.
  The joins that carried a hint were affected: `scan_bssid`, and pins chosen after a `STRONGEST`
  or `SEEN` scan (since 0.10.0), and roaming (since 0.12.0; each roam fell back to the network it
  left). The Pico SDK port no longer passes the hint, nor does MicroPython's
  `Cyw43Link.join_bssid()`, which the manager never gave a channel (its board links can't scan);
  arduino-pico never did. A roam between two networks then worked on the board, offline about
  5 s from the move to `CONNECTED`, DHCP included.
- **The ESP32 socket probe's reset:** a connection reset after part of the status line gives
  -1, as a reset does on the other ports (it gave -3).

### Upgrading

- **New source files**, for a build that lists them by hand: `src/owlink_inet.c` in the core;
  for a port's own build, `src/probes/lwip/owlink_lwip_dns.c` and `owlink_lwip_http.c` (with
  `OWLINK_LWIP_DNS=1` and `OWLINK_LWIP_HTTP=1` on the Pico SDK), or
  `src/probes/esp_idf/owlink_esp_idf_dns.c` and `owlink_esp_idf_http.c` (ESP-IDF). The root
  CMake target, the `owlink_pico_w` target, the ESP-IDF component and the Arduino library list
  them already.
- **Two new events that enter no state:** `OWLINK_EVENT_INTERNET_UP` is 11 and
  `OWLINK_EVENT_INTERNET_DOWN` 12, so `OWLINK_EVENT_COUNT` is 13. They come only with the probe
  on, in `CONNECTED`. A `switch` that names every event needs the cases, a table of events sized
  by its own count the entries, and code that maps each event to the state it enters must skip
  these two.
- **`owlink_port_t` has four more fields** at its end. A port that fills it field by field must
  zero it first (`memset()`), as the supplied ports do; one written in an initializer leaves them
  NULL.
- **A configuration filled field by field:** the ten `inet_*` fields come last;
  `owlink_config_defaults()` leaves the probe off.
- **lwIP options for the probe:** the Pico SDK's `lwipopts.h` needs `LWIP_UDP` (and `LWIP_TCP`
  for HTTP); 0.0.0.0 as the DNS server also needs `LWIP_DNS`, for `dns_getserver()`. The HTTP
  probe takes up to two TCP PCBs and one UDP PCB from lwIP's pools while it runs. On ESP-IDF it
  takes two of lwIP's sockets (`CONFIG_LWIP_MAX_SOCKETS`).
- **A BSSID join on the Pico SDK port no longer passes the channel hint** (above): nothing to
  change, unless a port of your own on cyw43 passes one.
- **Sizes:** `owlink_t` grew from 736 to 848 bytes on a Cortex-M0+ (864 to 1000 on x86-64),
  `owlink_config_t` from 80 to 112 (80 to 120), `owlink_port_t` from 60 to 76 (120 to 152),
  `owlink_counters_t` from 120 to 128 and `owlink_status_t` from 248 to 264 (256 to 272). The
  core's code grew by about 3.4 KB on a Cortex-M0+ at `-Os` (15 940 to 19 353 bytes, the status
  lines included), the probe on or off; the lwIP modules add about 2.5 KB of code and 2.1 KB of
  static RAM where they are built. Rebuild everything that includes `owlink.h`.
- **MicroPython:** `EVENT_NAMES` has `INTERNET_UP` and `INTERNET_DOWN`, `status()` the keys
  `inet_on`, `inet_state` and `inet_code`, and `counters` the keys `inet_probes`,
  `inet_failures` and `inet_skipped`. `Cyw43Link.join_bssid()` ignores its channel.
- **The version is 0.13.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- With the probe off (the default) the manager behaves as 0.12.0, but for the BSSID join fix.
- Every existing function's signature and every result code's number; no new result code, no
  new reason.

### Tests

- C: S58 (the DNS probe: passes, failures, skips, leaving `CONNECTED`), S59 (the HTTP probe:
  the arguments, every code, `inet_status`, the deadlines), S60 (`inet_rejoin`, the order of a
  poll, the health probe, roaming's holds, the waits), S61 (the configuration), S62 (the
  notices' commits), M14 and M15 (the DNS and HTTP bytes, the IPv4 rule), C10 (the `Internet`
  line) and the notices in C08's history lines; S20 and S24 updated. T02 runs with a DNS probe.
- L01 runs the lwIP modules against lwIP's own headers with a fake of its calls that counts a
  violation for an lwIP call or an err callback under the module's lock, a poller `tcp_*` call
  after a successful connect, or a failed connect's PCB not aborted once. N01 and N02 run the
  socket modules against local servers (POSIX hosts). CMake finds lwIP in `OWLINK_LWIP_DIR`, by
  default the Pico SDK's; `OWLINK_REQUIRE_L01` makes a missing one an error.
- Python: S58 to S61, C10 and C08's notices, P16 (the helpers against M14's and M15's bytes),
  P17 and P18 (the board links' probe on fake sockets); P15 updated.
- On a Pico W: a DNS pass, an HTTP 204 pass, a wrong path (404), a dead DNS server (-1), and a
  refused port probed across eight rejoins and a radio restart with no probe skipped.

## 0.12.0

The manager can move to a stronger access point while connected (roaming), and the sources are
split into modules.

### New

- **Roaming** (off by default): while connected, a roam scan when the RSSI reads below
  `roam_rssi_dbm` twice in a row (read every `roam_check_ms`, 5 s), or every `roam_scan_ms`, or
  both; roam scans at least `roam_scan_min_ms` apart (60 s), never during a health probe. After
  a scan, a move to the strongest access point that reads `roam_margin_db` (8 dB) stronger than
  the current one: of the network in use with `roam_scope` `OWLINK_ROAM_SAME_SSID` (the default,
  of the new `owlink_roam_t`), or of any network of the list that isn't cooling with
  `OWLINK_ROAM_LIST`. See [Roaming](docs/api.md#roaming).
- **The move** is break-before-make: `leave()`, then `DISCONNECTED` and `JOINING` with the new
  reason `OWLINK_REASON_ROAMING` (the `JOINING` naming the target's BSSID), and `join_bssid()` to
  the target once the old association has gone. A failed roam retries the network it left by
  SSID (or its pin), counts towards no cooldown, and its target is skipped by the next 5 roam
  scans that report done.
- **Roaming needs a port with the scan and `join_bssid`:** the Pico SDK, ESP-IDF, Arduino ESP32
  and arduino-pico ports. On the UNO R4 the init functions return `OWLINK_ERR_UNSUPPORTED`.
- **`counters.roams`** and **`roam_scans`**, **`owlink_status_t.roam_on`**, and a `Roaming` status
  line.
- **MicroPython:** the same keywords, `ROAM_SAME_SSID` and `ROAM_LIST`, the reason `ROAMING`, the
  counters, `status()["roam_on"]` and the line. The board links can't scan, so roaming raises
  `ValueError` on them.

### Changed

- **The source layout.** The core's new modules are `src/owlink_radio.{h,c}` (the link reading,
  the backoff, the escalation), `owlink_scan.{h,c}`, `owlink_history.{h,c}` and
  `owlink_roam.{h,c}`, sharing `owlink_internal.h`. The probes the ports share moved to
  `src/probes/`: the lwIP probe is now `src/probes/lwip/owlink_lwip_icmp.{h,c}`, and the
  `esp_ping` code that the ESP-IDF and Arduino ESP32 ports each carried is one module,
  `src/probes/esp_idf/owlink_esp_idf_ping.{h,c}`, with its own lock. The Pico W and ESP-IDF
  ports are each a setup, a radio and a scan file with a private header. A check matched every
  function of the old files to its new place: the move changes no behaviour.
- **`lib/OpenRTOSAL` moves from 0.6.2 to 0.6.3:** an unlock could touch a mutex that another
  thread had already deleted and freed (Win32, and POSIX threads without
  `pthread_mutex_clocklock()`). The calls OpenWiFiLink uses are unchanged. See OpenRTOSAL's
  [CHANGELOG](https://github.com/thesourcebuild/OpenRTOSAL/blob/main/CHANGELOG.md).

### Upgrading

- **New source files**, for a build that lists them by hand: `src/owlink_radio.c`,
  `src/owlink_scan.c`, `src/owlink_history.c` and `src/owlink_roam.c` in the core; for a port's
  own build, `src/probes/lwip/owlink_lwip_icmp.c` (was `src/owlink_lwip_ping.c`),
  `src/probes/esp_idf/owlink_esp_idf_ping.c`, `ports/pico_w/owlink_pico_w_radio.c` and
  `_scan.c`, `ports/esp_idf/owlink_esp_idf_radio.c` and `_scan.c`. The root CMake target, the
  `owlink_pico_w` target, the ESP-IDF component and the Arduino library list them already.
- **A port of your own on the lwIP probe:** include `probes/lwip/owlink_lwip_icmp.h`. Its calls
  are `owlink_lwip_icmp_setup()`, `_start()`, `_read()` and `_abandon()` (were
  `owlink_lwip_ping_*`), its hook type `owlink_lwip_icmp_hook_t`, and its macros
  `OWLINK_LWIP_ICMP`, which the build defines (was `OWLINK_LWIP_PING`), and
  `OWLINK_LWIP_ICMP_ON`.
- **The new reason:** `OWLINK_REASON_ROAMING` is 12, so `OWLINK_REASON_COUNT` is 13 and
  `counters.failures_by_reason` has one more entry (never counted). A `switch` that names every
  reason needs a case; a table of reasons sized by its own count needs an entry.
- **Events, with roaming on:** `JOINING` can come from `CONNECTED`, right after `DISCONNECTED`,
  both with reason `ROAMING`. Code that treats `DISCONNECTED` as offline and `CONNECTED` as
  online stays right.
- **A port's `info()`** is also called from `owlink_poll()` with roaming on (it already had to
  work from any task), and decides roaming: report `has_rssi` and `has_bssid` where the driver
  can.
- **Sizes:** `owlink_t` grew from 624 to 736 bytes on a Cortex-M0+ (752 to 864 on x86-64),
  `owlink_config_t` from 64 to 80, `owlink_counters_t` from 112 to 120 and `owlink_status_t`
  from 240 to 248 (248 to 256). The core's code grew by about 2.4 KB on a Cortex-M0+ at `-Os`
  (13.4 to 15.8 KB), roaming on or off; the split alone, about 0.1 KB. Rebuild everything that
  includes `owlink.h`.
- **A configuration filled field by field:** the six roaming fields come last;
  `owlink_config_defaults()` leaves roaming off.
- **MicroPython:** `REASON_NAMES` has `ROAMING`, `status()` the key `roam_on`, and `counters`
  the keys `roams` and `roam_scans`.
- **The submodule:** `git submodule update --init lib/OpenRTOSAL` moves a checkout to 0.6.3. On
  Win32, rebuild everything that includes `rtosal_win32.h`: its mutex's storage changed.
- **The version is 0.12.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- With roaming off (the default) the manager behaves as 0.11.0.
- Every existing function's signature and every result code's number; no new result code.
- What each port does: the split moves its code without changing it.

### Tests

- C: S52 (the weak-signal trigger, the candidates, the margin), S53 (the periodic trigger, both
  triggers, the minimum), S54 (the scope, pins, cooling networks, ties), S55 (a failed roam, the
  owed join, the scan's interplay with the link and the probes, the waits), S56 (the
  configuration), S57 (retried commits, a port's reading with `ROAMING`), C09 (the `Roaming`
  line) and a roam in C08's history lines; S20 and S33 updated. T02 runs with roaming on.
- Python: S52 to S56, S57's readings, C08's roam and C09, as in C where the twin has the case.

## 0.11.0

The manager can keep its latest events, to read or print later.

### New

- **Event history:** `owlink_set_history()` keeps the latest events in an array the
  application owns (a count of 0, the default, turns it off; at most `OWLINK_HISTORY_MAX`,
  65535). Each entry, `owlink_history_entry_t`, is an event as the callback gets it, with
  copies of its SSID and BSSID, its running number and the manager's clock. See
  [`owlink_set_history()`](docs/api.md#owlink_set_history).
- **`owlink_get_history()`** copies the oldest kept entry numbered after a given one: a reader
  gets every event once, in order, and sees from the numbers how many it missed.
- **`owlink_history_lines()`** prints the history as text lines, oldest first, as the status
  lines print the status (`owlink_status.c`).
- **Event numbers:** every event, the `DISCONNECTED` before another included, now gets a running
  number, `owlink_event_t.number`; `counters.events` is the latest.
  `owlink_status_t.history_capacity` and `history_count` show the history.
- **MicroPython:** `set_history(count)`, which keeps its own list (0 to 65535, else
  `ValueError`), `get_history()`, `history_lines()`, which returns the lines, and
  `Event.number`.

### Upgrading

- **Sizes:** `owlink_t` grew from 608 to 624 bytes on a Cortex-M0+ (728 to 752 on x86-64),
  `owlink_counters_t` from 104 to 112, `owlink_status_t` from 224 to 240 (232 to 248) and
  `owlink_event_t` from 28 to 32 (40 to 48). A history entry is 80 bytes (88 on x86-64), so 16
  entries take about 1.3 KB of the application's memory. Rebuild everything that includes
  `owlink.h`.
- **Results:** no new code. `owlink_set_history()` returns `OWLINK_ERR_CONFIG` for a count above
  `OWLINK_HISTORY_MAX` and `OWLINK_ERR_NULL` for no array with a count; `owlink_get_history()`
  returns `OWLINK_ERR_NO_ENTRY` when it has nothing to give.
- **An event callback** that copies `owlink_event_t` field by field: the new `number` comes
  last.
- **No new source file:** a build that lists the files by hand needs no change.
- **MicroPython:** `Event` has a `number`, `status()` the keys `history_capacity` and
  `history_count`, and `counters` the key `events`. A link written for an earlier version
  keeps working.
- **The version is 0.11.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- Without `owlink_set_history()` the manager behaves as 0.10.0. The callback gets the same
  events, from `owlink_poll()` without the lock.
- Every existing function's signature and every result code's number.

### Tests

- C: S50 (recording and reading: the fields, the ring, the numbers' wrap, a smaller array,
  off, set again), S51 (the results, a retried commit) and C08 (the history lines, a dump
  during events, the lock); S20 updated. T02 reads the history from the reader thread while
  the requester swaps its array.
- Python: S50, S51 and C08, as in C where the twin has the case.

## 0.10.0

A network can be pinned to one access point, a scan's choice can join the strongest access
point it saw, and a network that keeps failing can be rested while the others are tried.

### New

- **BSSID pins:** `owlink_init_networks_bssid()` and `owlink_set_networks_bssid()` take an
  `owlink_bssid_t` array beside the list (NULL: no pins; an all-zero entry: no pin for that
  network). A pinned network joins that access point only. `owlink_network_t` is unchanged. See
  [Pinned access points](docs/api.md#pinned-access-points).
- **`scan_bssid`** (off by default): after a `STRONGEST` or `SEEN` scan, join the chosen
  network's strongest access point by its BSSID and channel. With it a single network is
  scanned too, before each join that chooses.
- **Cooldowns:** `cooldown_ms` (0, off, by default) and `cooldown_failures` (3). A network that
  fails that many joins in a row (`NO_TRAFFIC` included, `DRIVER_ERROR` not) is skipped for
  `cooldown_ms` while another network is available. When every network is cooling, the one
  whose cooldown ends soonest goes next, so the manager never waits longer than its backoff.
  See [Cooldown](docs/api.md#cooldown).
- **`owlink_get_network_state()`** reads a network's failures and cooldown.
  `owlink_status_t.cooldown_on` and `networks_cooling` and `counters.cooldowns` are new too.
- **The access point in view:** `owlink_info_t.has_bssid` and `bssid` (the access point the
  station is on), `owlink_event_t.has_bssid` and `bssid` (on `JOINING`, the one the join
  targets). The status lines add a `BSSID` line, and a `Cooldown` line with cooldowns on.
- **The result `OWLINK_ERR_BSSID` (15):** a pin that is a group (broadcast or multicast)
  address.
- **An optional port function, `join_bssid()`** ([BSSID joins](docs/ports.md#bssid-joins)):
  - **Pico SDK:** `cyw43_wifi_join()` with the channel hint. `info()` also reports the BSSID,
    and now reads it and the RSSI under the cyw43 lock while the station is up.
  - **ESP-IDF:** `bssid_set`, `bssid` and `channel` in the station's configuration.
  - **Arduino ESP32:** `WiFi.STA.connect(ssid, password, channel, bssid)`.
  - **arduino-pico:** `WiFi.beginNoBlock(ssid, password, bssid)`, without a channel hint.
  - **UNO R4 WiFi:** none, since its bridge joins by SSID only. `info()` reads the BSSID, one
    more serial exchange.
  - **MicroPython:** a `networks=` entry may be `(ssid, password, bssid)`, and `Cyw43Link` and
    `Esp32Link` join a pin. The twin has the cooldowns and `get_network_state()` too.

### Fixed

- **In rounds (`prefer_last`, `STRONGEST`, `SEEN`), a failure in `STARTING` or `SCANNING`
  moved list order back to the network the manager was on.** So after a radio restart and a
  start timeout, or after a scan the interface going off interrupted, the next join in list
  order retried the network whose join had just failed, where list order without rounds moves
  on. Now only a failed join, a `NO_TRAFFIC` and a failure after a connection move it.

### Upgrading

- **A new result:** `OWLINK_ERR_BSSID` (15), from `owlink_init_networks_bssid()` and
  `owlink_set_networks_bssid()` only. A table indexed by result needs one more entry.
  `OWLINK_ERR_UNSUPPORTED` also comes from a pin, or `scan_bssid`, on a port without
  `join_bssid`, and `OWLINK_ERR_NO_ENTRY` from `owlink_get_network_state()` past the list.
- **Sizes:** `owlink_t` grew from 448 to 608 bytes on a Cortex-M0+ (552 to 728 on x86-64),
  `owlink_port_t` from 56 to 60 (112 to 120), `owlink_config_t` from 56 to 64,
  `owlink_event_t` from 20 to 28 (32 to 40) and `owlink_info_t` from 10 to 18.
  `owlink_status_t`, `owlink_counters_t` and `owlink_network_t` keep their sizes. Rebuild
  everything that includes `owlink.h`.
- **A port of your own:** `join_bssid` comes last in `owlink_port_t`, and NULL means no BSSID
  joins: nothing to change if the port fills it with `memset()` or an initializer. One that
  sets the fields one by one on a stack copy must zero it first. Its `info()` may report the
  BSSID in the new `has_bssid` and `bssid`.
- **A configuration:** the new fields come last in `owlink_config_t`.
  `owlink_config_defaults()` gives `scan_bssid` false, `cooldown_ms` 0 and
  `cooldown_failures` 3. Left at 0, they keep 0.9.x's behaviour.
- **`ORDER` with cooldowns goes in rounds:** outside `JOINING`, `CONNECTED` and `RECOVERING`
  the status shows the latest network tried, not the next one, as with the other policies.
- **The fix above** can change where a join in list order goes after a radio restart and a
  `STARTING` timeout, or after the interface went off during a scan, with `prefer_last`,
  `STRONGEST` or `SEEN`: to the next network, not to the one that just failed.
- **MicroPython:** `OWLink` takes `scan_bssid`, `cooldown_ms` and `cooldown_failures`. A
  `networks=` entry may have a third item, the BSSID as 6 bytes or `None`; a pin, or
  `scan_bssid`, on a link without `join_bssid()` raises `ValueError`. `Event` has a `bssid`,
  and the board links' `info()` a `"bssid"` key (always `None`: neither driver reports it). A
  link written for an earlier version keeps working.
- **The version is 0.10.0** (`version`, `library.json`, `library.properties`).

### Unchanged

- With the default configuration the manager behaves as 0.9.1: joins by SSID, no cooldowns.
- Every existing function's signature, every result code's number, and `owlink_network_t`.

### Tests

- C: S44 and S45 (pins, the scan's access point), S46 to S49 (cooldowns, their configuration
  and view, retried commits, the eight tracked networks) and C07 (the `BSSID` and `Cooldown`
  lines); S20 and S33 updated. T02 runs with cooldowns and a failing link, and reads the
  networks' states from the reader thread.
- Python: S44 to S47, S49 and C07, as in C; P15 (the board links' `join_bssid()`).

## 0.9.1

The examples and the threaded test use OpenRTOSAL 0.6.2.

### Changed

- **`lib/OpenRTOSAL` moves from 0.4.0 to 0.6.2.** OpenWiFiLink uses its lock, its wake and its
  mutex helpers: the FreeRTOS examples (Pico W, ESP-IDF) and the threaded test (POSIX threads,
  Win32). None of those calls changed. In between, OpenRTOSAL:
  - put its POSIX threads and Win32 mutexes on the system's own lock, much faster when several
    threads want one mutex (0.6.1), and fixed a timed lock that could miss its wake-up (0.6.2);
  - stopped Win32 timed waits from ending up to a tick early (0.6.0);
  - added calls OpenWiFiLink doesn't use: detached threads, calloc and free, sleep and the
    scheduler (0.6.0).

  The rest is in OpenRTOSAL's
  [CHANGELOG](https://github.com/thesourcebuild/OpenRTOSAL/blob/main/CHANGELOG.md).

### Upgrading

- **The submodule:** `git submodule update --init lib/OpenRTOSAL` moves a checkout to 0.6.2. A
  build that names its own copy with `OWLINK_RTOSAL_DIR` works with OpenRTOSAL 0.4.0 or later.
- **FreeRTOS:** since OpenRTOSAL 0.6.0, `configUSE_TASK_NOTIFICATIONS 0` stops the build with an
  `#error`. The wake is a task notification; FreeRTOS's default, 1, is what the examples use.
- **The version is 0.9.1** (`version`, `library.json`, `library.properties`).

### Unchanged

- OpenWiFiLink's own code, its ports, the Arduino library and the MicroPython twin, none of
  which use OpenRTOSAL.

### Tests

- Rerun with the submodule at 0.6.2: the C tests and the threaded test with MinGW, MSVC, and on
  Linux under ASan, UBSan and ThreadSanitizer; the Python tests; the Pico W FreeRTOS and ESP-IDF
  examples.

## 0.9.0

The manager can scan before joining and choose the strongest network in range, and it can
check the connection itself with a ping of the gateway.

### New

- **Choosing the network:** `owlink_config_t.select`, `prefer_last` and `scan_timeout_ms`.
  `OWLINK_SELECT_STRONGEST` scans before a join and joins the strongest network the scan saw;
  `OWLINK_SELECT_SEEN` joins the networks it saw in list order. The networks it didn't see,
  hidden ones included, come after them. `prefer_last` tries the network that last connected
  first. Joins then go in rounds that try each network at most once, and the scan runs once per
  round, when two or more networks are left to try. `OWLINK_SELECT_ORDER`, the default, keeps
  0.8.0's list order. See [Choosing the network](docs/api.md#choosing-the-network).
- **The state `SCANNING` and the event `OWLINK_EVENT_SCANNING`,** between `STARTING` or
  `BACKOFF` and `JOINING`. The interface going off during a scan is a `FAILED` with
  `DRIVER_ERROR`.
- **`owlink_get_scan_entry()`** reads the latest scan's results as `owlink_scan_entry_t` (SSID,
  BSSID, RSSI, channel, open). The new result `OWLINK_ERR_NO_ENTRY` (14) says there is no
  result at that index.
- **Health probes:** `health_period_ms`, `health_timeout_ms`, `health_failures` and
  `health_target`. With a period set, the manager pings the gateway (or `health_target`) while
  connected, and `health_failures` failed pings in a row (2 by default) make it rejoin with
  `NO_TRAFFIC`. They are off by default. They are counted in `counters.probes`,
  `probe_failures` and `probes_skipped`; `owlink_status_t.health_on` says whether they are on,
  and the status lines add a `Health` line. See [Health probes](docs/api.md#health-probes).
- **Optional port functions:** a scan (`scan_start`, `scan_poll`, `scan_entry`) and a probe
  (`probe_start`, `probe_read`), each a set to supply whole or leave out
  ([Scanning](docs/ports.md#scanning), [Probes](docs/ports.md#probes)).
- **In the ports:**
  - **Pico SDK:** scans with `cyw43_wifi_scan()`. It pings over lwIP's raw API
    (`src/owlink_lwip_ping.{h,c}`) when `lwipopts.h` sets `LWIP_RAW`.
  - **ESP-IDF:** scans with `esp_wifi_scan_start()` and pings with `esp_ping`. The wake hook
    also runs when a scan or a ping ends.
  - **Arduino ESP32:** scans with `WiFi.scanNetworks(true)` and pings with `esp_ping`.
  - **arduino-pico:** scans with `cyw43_wifi_scan()`, not `WiFi.scanNetworks()`, whose result
    map the driver's callback writes while `scanNetworks()` may clear it. It pings as the
    Pico SDK port does.
  - **UNO R4 WiFi:** pings with `+PING`, which holds `loop()` about 1 s per ping (bridge
    firmware 0.5.0 or later). It has no scan, since the board's scan blocks.
  - **MicroPython:** the same policies and health probes. The board links ping over a raw
    socket where the build has `socket.SOCK_RAW`. They have no scan, since `wlan.scan()`
    blocks; `get_scan_entry()` serves a link that can scan.
- **Port rules** (`owlink_map.h`): `owlink_scan_keep()`, `owlink_scan_set_ssid()`,
  `owlink_cyw43_scan_may_start()`, `owlink_icmp_echo_build()`, `owlink_icmp_echo_match()`,
  `owlink_unor4_fw_has_ping()` and `owlink_unor4_ping_ok()`.
- **Examples:** the Pico SDK and ESP-IDF examples take an optional second network
  (`WIFI_SSID2`, `WIFI_PASSWORD2`) through `owlink_init_networks()`, scan and join the stronger
  one, print the scan's results, and ping the gateway every 30 s.

### Upgrading

- **New enum values:** `OWLINK_STATE_SCANNING` and `OWLINK_EVENT_SCANNING`, each just before its
  `_COUNT`. A `switch` that lists every value (`-Wswitch-enum`) needs a case for them, and a
  table indexed by state or event needs an entry.
- **Results:** `OWLINK_ERR_NO_ENTRY` (14) is new, from `owlink_get_scan_entry()` only.
  `OWLINK_ERR_UNSUPPORTED` can now also come from `owlink_init()` and `owlink_init_networks()`,
  when health probes are on and the port has no probe, and from `owlink_get_scan_entry()`.
  `OWLINK_ERR_PORT` also means a port with part of the scan or the probe functions.
- **Sizes:** `owlink_t` grew from 312 to 448 bytes on a Cortex-M0+ (400 to 552 on x86-64),
  `owlink_port_t` from 36 to 56, `owlink_config_t` from 32 to 56 and `owlink_status_t` from
  208 to 224. Rebuild everything that includes `owlink.h`.
- **A port of your own:** nothing to change if it fills `owlink_port_t` with `memset()` or an
  initializer: the new fields come last, and NULL means no scan and no probe. A port that sets
  the fields one by one on a stack copy must zero it first, or `owlink_init()` may return
  `OWLINK_ERR_PORT`. Fill the new fields in to offer the policies and the health probes.
- **A configuration:** the new fields come last in `owlink_config_t`.
  `owlink_config_defaults()` gives their defaults, and left at 0 they keep 0.8.0's behaviour:
  list order, no scan, no health probes.
- **Pico SDK:** the probe needs `LWIP_RAW 1` in the application's `lwipopts.h` (the examples set
  it). Without it the port offers no probe, and health probes on give
  `OWLINK_ERR_UNSUPPORTED`. The `owlink_pico_w` target now defines `OWLINK_LWIP_PING` for
  the code that links it.
- **ESP-IDF:** the `owlink` component now needs `lwip` (privately, for `esp_ping`), which every
  ESP-IDF has.
- **UNO R4:** the port now needs Arduino UNO R4 Boards 1.0.4 or later, for
  `ModemClass::timeout()`.
- **The examples' `wifi_credentials.h`:** one made from an earlier example still compiles, with
  one network. Copy `WIFI_SSID2` and `WIFI_PASSWORD2` from `wifi_credentials.example.h` for a
  second.
- **Event and status SSIDs, with `STRONGEST`, `SEEN` or `prefer_last`:** `STARTED` and
  `NETWORK_CHANGED` still name the list's first network, but the first join may go to another;
  `JOINING` names the network joined. Outside `JOINING`, `CONNECTED` and `RECOVERING`, the
  status shows the latest network tried (the list's first before any join), not the next one.
  `ORDER` without `prefer_last` changes nothing.
- **MicroPython:** `OWLink` takes the keywords `select`, `prefer_last`, `scan_timeout_ms` and
  `health_*`. `Cyw43Link` and `Esp32Link` take optional `socket_mod`, `select_mod`, `now_ms`
  and `ticks_diff` (for tests). A link with part of the scan or probe methods raises
  `ValueError`.

### Unchanged

- With the default configuration the manager behaves as 0.8.0: list order, no scan, no health
  probes.
- Every existing function's signature and every result code's number.

### Tests

- C: S36 to S40 (choosing by scan, rounds, no scan, the scan's configuration and view, retried
  commits) and S41 to S43 (health probes, health rejoins, the health configuration and the next
  wait), M10 to M13 (the scan buffer, a stale cyw43 scan, the ICMP echo, the UNO R4's firmware
  and ping) and C06 (the `Health` line); S20, S24 and S33 updated. T02 scans and pings under four
  threads.
- Python: S36 to S39, S41 to S43 and C06, as in C; P12 (the ICMP helpers, against M12's bytes),
  P13 (the raw-socket probe, on fake socket and select modules) and P14 (when a link offers a
  probe).

## 0.8.0

The Pico W reports `CONNECTED` only once DHCP has confirmed the address.

### Fixed

- **After a rejoin, the Pico W reported `CONNECTED` before DHCP had confirmed the address.**
  lwIP keeps the station's address across a link drop and asks the router to confirm it at
  each link-up, but the cyw43 driver reports the link up as soon as it rejoins, with that
  address still held. On a rejoin of the same SSID, the driver's own included, the address
  counted at once. So a router that refused it (one that restarted and lost its leases, for
  one) gave `CONNECTED`, then `DISCONNECTED` with `IP_LOST` when lwIP removed the address,
  then `CONNECTED` again with the new lease. Now the address counts only once DHCP has bound
  it, after every join and rejoin, as on ESP32, where a disconnect clears the address; until
  then the link reads `NO_IP`. A lease renewal doesn't interrupt `CONNECTED`. In the Pico SDK
  port and MicroPython's `Cyw43Link` (MicroPython 1.24 or later, whose `ipconfig()` shows the
  DHCP state); the arduino-pico port already cleared the address at each join.

### Upgrading

- A custom cyw43 port: `owlink_cyw43_arm()` takes no SSID any more, and
  `owlink_cyw43_distrusts()` and the tracker's SSID fields are gone (`owlink_map.h`).
- After a drop, `CONNECTED` comes once DHCP has confirmed the address: one DHCP exchange
  later, usually milliseconds on a LAN, plus lwIP's address conflict check when
  `LWIP_DHCP_DOES_ACD_CHECK` is on. A DHCP server that doesn't answer after a rejoin now ends
  in the usual timeouts (`RECOVERY_TIMEOUT`, or `DHCP_TIMEOUT` after a join), as on ESP32.

### Tests

- M08 and P09 cover the driver's own rejoin, a rejoin of the same network and a refused
  address: `NO_IP` until DHCP has bound the address, then `UP`.

## 0.7.4

Fixes for the Arduino ESP32 core 3.0, MicroPython's ESP32 link and the asyncio example.

### Fixed

- **The Arduino ESP32 port didn't build on core 3.0.x.** It checked three disconnect reasons
  (210 to 212: no AP with compatible security, none in the auth-mode threshold, none in the
  RSSI threshold) by their ESP-IDF names, which ESP-IDF added in 5.2; core 3.0.x ships ESP-IDF
  5.1. Those three are now checked only on ESP-IDF 5.2 or later; on 5.1 no reason uses 210 to
  212, so the reason table is unchanged. Built with core 3.0.0.
- **MicroPython's `Esp32Link` could hold back the radio restart.** From MicroPython 1.22
  on, the previous attempt's failure code (201, 202 and, from 1.23, 210-212) still shows after
  `connect()`, until `GOT_IP` or a new disconnect. The link took it, when the join timed out, as the
  attempt's result: after one `AUTH_FAILED`, a driver that never answered failed every join
  with `AUTH_FAILED`, which never escalates, and the radio was never restarted. Now a code
  that showed before `connect()` and still shows after it reads as no news until the status
  changes, so such a join ends in `JOIN_TIMEOUT` (the code still in the status), which
  escalates. A repeat of the same failure, such as the same wrong password, can't be told
  from it and ends so too. On 1.20 and 1.21, which show `STAT_CONNECTING` after `connect()`,
  only a code that lands during `connect()` reads differently: it fails the join at once when
  it differs from the code before, and reads as no news when it is the same.
- **The asyncio example's probe stopped the traffic check on a full heap.** `probe_once()`
  handled `OSError(ENOMEM)` but not `MemoryError`, which MicroPython raises when the socket
  or a buffer can't be allocated, and `check_traffic()` ended. A `MemoryError` anywhere in the
  probe now counts as a probe the board couldn't make: nothing reported, checked again later.
  `probe_once()` has one return again.

### Upgrading

- Nothing to change in code. A custom port that reports `JOINING` with a reason should
  report only a failure this attempt has met while the platform retries by itself, never a
  code left from an earlier attempt ([the link reading](docs/ports.md#the-link-reading)).

### Tests

- The ESP32 fake models MicroPython's state (the latest reason, cleared only on `GOT_IP`;
  connected; a requested `connect()` and its reconnect count) and its `status()` before and
  from 1.22. P02 covers both: the old code as no news on 1.24, a new code after it, a code
  landing right after `connect()`, and an old `AUTH_FAILED` with a driver that never answers,
  which ends in `JOIN_TIMEOUT` and a radio restart (fails on 0.7.3 with 1.24). P03 and P10 run
  on both. P11: `MemoryError` when the socket is created and during the exchange, and the
  checker goes on after it (fails on 0.7.3).

## 0.7.3

A fix to 0.7.2's clock for `owlink_get_status()`.

### Fixed

- **`owlink_get_status()`'s times could wrap after a failed lock take, well inside 0.7.2's
  limit.** To read the time after its lock take, 0.7.2's poll stored the clock only up to the
  previous due poll, and a poll whose take failed stored nothing; the status then added the
  time since an older reading. Polls on days 0 and 20 and a failed take on day 40 made the
  status on day 50 read about 7 hours in the state instead of 50 days. The poll now reads
  `now_ms()` just before its take and stores the clock up to that reading, as 0.7.1 did; the
  time read after the take still decides whether the poll is due and drives the step, so
  0.7.2's fix stands. `now_ms()` is still never called with the lock held.

### Upgrading

- Nothing to change in code: the API, the results and the lock takes are the same.
  `owlink_get_status()` needs only the poll's successful takes to come less than 49.7 days
  apart again (0.7.2 asked for 24.8 days, and that wasn't enough).
- A poll reads `now_ms()` once more: twice for an early poll, before its take and after it.

### Tests

- S23: polls on days 0 and 20, a failed take on day 40, the status on day 50 reads 50 days
  (fails on 0.7.2, passes on 0.7.1). S18 and S32 count two `now_ms()` reads for an early poll.

## 0.7.2

A fix to 0.7.1's poll under a lock that blocks.

### Fixed

- **A poll whose lock take blocked decided on the time from before the take.** 0.7.1 read
  `now_ms()` and then took the lock; a take that waited for another task could carry the poll
  past its deadline, and the poll still returned the wait left before it, or ran its step on
  the old time (a timeout reached during the take waited for the next poll). The poll now
  takes the lock first and reads the time after it, as 0.7.0 did, so both the decision whether
  it is due and the step's timeouts use the time after the take. `now_ms()` is still never
  called with the lock held.
- To read the time after the take, that take no longer stores the clock with it: it stores the
  clock up to the previous poll's reading, and the step works the current time out from it.
  The change of networks in `IDLE` without a start, which needs a due poll, takes the lock in
  the step, only when one is pending.

### Upgrading

- Nothing to change in code: the API and the results are the same. Takes per due poll stay at
  2 in `CONNECTED` and 1 in the other states, plus 1 per transition. A due poll in `IDLE` with
  a change of networks pending goes from 1 take to 2; a failed second take leaves the change
  pending for the next due poll.
- Polls must now come less than 24.8 days (2^31 ms) apart for `owlink_get_status()`'s times to
  be right (49.7 days before): keep the poll period, the timeouts and the largest backoff with
  its jitter below that.

### Tests

- S35: a take that blocks while the fake clock moves on. A poll 10 ms before it is due whose
  take lasts 15 ms runs and returns a full period; 990 ms into a 1000 ms join timeout, it
  fails with `JOIN_TIMEOUT` at that poll. Both fail on 0.7.1 and pass on 0.7.0.
- S32: the takes of a due poll in `IDLE` (1, and 2 with a change of networks pending; an early
  poll doesn't make the change), and a failed take for that change. S23: the time in state
  from the first poll on.

## 0.7.1

The polling task takes the lock fewer times: a due poll takes it at most twice, plus once per
transition, where it took it up to six times. Nothing else changes.

### Changed

- **One take at the start of each poll** covers the wake flag and, on a due poll, the clock
  and the stop, start and network requests (three takes before). The time is read before it,
  since `now_ms()` is a port call.
- **No take for the next wait:** the polling task works the clock out from its own fields,
  which only it writes.
- **One take for the traffic report** in `CONNECTED`, right after the link read (one for an
  OK report and another for a no-traffic report before). A no-traffic report on a link that
  isn't `UP` is dropped at that poll: the driver's row wins, as before, and the next connection
  gets a new number, so the report could never have matched again.
- Takes per due poll: `CONNECTED` 6 → 2, the other states 4 → 1, plus 1 per transition; an
  early poll stays at 1.

### Upgrading

- Nothing to change in code: the API, the results and the state machine are the same.
- With a lock that fails, `counters.lock_failures` grows more slowly (one failure per poll for
  the start, instead of up to three), and the separate wake-flag, clock and requests failures
  are one: no step, the wake flag kept, and a due poll waits a poll period.

### Unchanged

- The public calls (one take each) and their results, the transition commits and their
  retry, and the rule that the lock is never held across a port call or the event callback.
- The MicroPython twin (it has no lock).

### Tests

- S32 counts the takes per poll, and its wake-flag and requests cases are one case, the poll's
  take; the clock's case is gone.
- T02 (`tests/test_owlink_threads.c`) checks each thread's progress (polls, status reads,
  requests, link flips) instead of a total of lock takes, which the host's timer resolution
  decided.

## 0.7.0

A port can say that it can't join an open network, and the manager then refuses one when it
is configured, instead of failing every join. The arduino-pico port does, because its core
can't join an open network safely. The MicroPython twin's timers stay right at the largest
backoff and allocate nothing per poll, and the asyncio example tells a probe it couldn't make
from a link without traffic.

### New

- **`owlink_port_t.no_open_networks`**: `true` when the port can't join an open network (a
  NULL password). `owlink_init()`, `owlink_init_networks()`, `owlink_set_network()` and
  `owlink_set_networks()` then return `OWLINK_ERR_UNSUPPORTED` for one, after the SSID and
  password checks and before the lock, and change nothing. The field is the last one, so a
  zero-filled `owlink_port_t`, as every port builds it, keeps it `false`: open networks
  allowed.
- **asyncio example: `probe_target(ip, port)`** works the probe's address out once at startup
  and raises `ValueError` unless `PROBE_IP` is an IPv4 address.
- **Tests:** scenario S34 (a port without open networks); S19 (MicroPython: the largest
  backoff with +100 % jitter, with and without a leave to wait for); P11 reworked for the
  example's probe.

### Upgrading

- **arduino-pico:** an open network is refused with `OWLINK_ERR_UNSUPPORTED` when it is
  configured. In 0.6.1 the port passed the NULL password to the core, whose CYW43 shim
  (`CYW43shim.cpp`, 6.5.0 and its master branch) calls `strlen()` on it, which is undefined.
  Use a secured network until an arduino-pico release fixes the shim; the port will then accept
  open networks from that version on.
- **A port of your own:** nothing to change if it fills `owlink_port_t` with `memset()` or a
  positional initializer: the new last field is `false`. Rebuild, since the structure grew.
  Set the field only if the platform can't join an open network.
- **`OWLINK_ERR_UNSUPPORTED`** can now come from `owlink_init()`, `owlink_init_networks()`,
  `owlink_set_network()` and `owlink_set_networks()`.
- **asyncio example:** `probe_once(target)` and `check_traffic(wifi, target)` take the address
  from `probe_target()` instead of a host and a port. `PROBE_IP` must be an IPv4 address: a
  name stops the example at startup.

### Fixed

- **MicroPython twin, the largest backoff:** with `backoff_max_ms` at its limit (2^28 ms) and
  +100 % jitter, the backoff reached half the ticks period, where `ticks_diff()` stops being
  right; with a wait for a leaving link on top, the retry never came. The timers now count the
  ms in the current state, advanced with the long clock, so they are right however long a
  state lasts, and stay small ints (below 2^30): a poll allocates nothing, however long the
  manager runs.
- **asyncio example:** a probe the board couldn't make (no socket, no memory or buffers for it)
  is skipped and logged, not reported as `NO_TRAFFIC`: a local shortage made the manager rejoin
  Wi-Fi, which can't help.

### Changed

- **arduino-pico port:** `join()` handles secured networks only; the code for an open
  network's join, which can't happen any more, is gone.
- `src/owlink.c`: whitespace only.
- **Docs: [one manager per port](docs/ports.md#one-manager-per-port).** Every port drives one
  station interface and keeps static state, so it serves one manager; the docs now say so.

### Unchanged

- Every function's signature, the result codes' numbers, the state machine.
- The MicroPython API (only the asyncio example changed).

## 0.6.1

Fixes in the reconnect timing, the leave rules, the MicroPython Pico W link, and the asyncio
example's probe.

### Fixed

- **A second `leave()` before the driver's disconnect event** no longer ends the wait for it
  (the ESP32 link record, the cyw43 join tracker, and the MicroPython links). Before, the next
  join could take the old association's late event as its own.
- **Retry timing:** the next wait uses the leave timeout only when the step held a join back
  for a leaving link. A zero backoff (+100 % jitter) retries at once instead of up to one poll
  period late. And with `start_timeout_ms` below `leave_timeout_ms`, `STARTING` no longer
  returns a wait of 0 on every poll while it holds a join, which made the polling loop spin.
- **MicroPython, Pico W (`Cyw43Link`):** a join made while the previous association still shows
  (also a change of password on the same network) counts only once the old link is seen gone;
  until then it reads `JOINING`. The C Pico W port already takes the old link down before
  joining.
- **asyncio example:** a failed address lookup or socket creation no longer ends the traffic
  check's task.

### Upgrading

- **asyncio example:** it runs only as the main script, so `mpremote run asyncio_basic.py`,
  or saved on the board as `main.py`; importing it starts nothing.
- `library.json` and `library.properties` still said 0.6.0 in this version; 0.7.0 corrects
  them.

## 0.6.0

Every public function that can fail returns `owlink_result_t`: `OWLINK_OK` (0), or the one
`OWLINK_ERR_*` code that names the cause. A call whose lock take fails, which returned
nothing before, now says so. The headers keep short comments; their long text moved to
[docs/api.md](docs/api.md) and [docs/ports.md](docs/ports.md). The submodule
`lib/OpenRTOSAL` moves to OpenRTOSAL 0.4.0.

### New

- **`owlink_result_t`**, in `src/owlink_result.h` (which `owlink.h` includes). The numbers are
  fixed; a new code is added at the end.

  | Code | Value | Cause |
  |---|---|---|
  | `OWLINK_OK` | 0 | done |
  | `OWLINK_ERR_NULL` | 1 | a required pointer is NULL |
  | `OWLINK_ERR_NOT_INIT` | 2 | the manager, or the port's setup step before this one, not done |
  | `OWLINK_ERR_SSID` | 3 | an SSID NULL, empty or over `OWLINK_SSID_MAX_LEN` bytes |
  | `OWLINK_ERR_PASSWORD` | 4 | a password over `OWLINK_PASSWORD_MAX_LEN` bytes |
  | `OWLINK_ERR_NETWORKS` | 5 | a list count of 0 or over `OWLINK_NETWORKS_MAX` |
  | `OWLINK_ERR_CONFIG` | 6 | an invalid configuration value |
  | `OWLINK_ERR_PORT` | 7 | the port lacks a required function |
  | `OWLINK_ERR_LOCK` | 8 | a failed take, or `owlink_set_lock()`'s trial: nothing changed |
  | `OWLINK_ERR_UNLOCK` | 9 | the lock wasn't given back; the call itself ran |
  | `OWLINK_ERR_NOT_CONNECTED` | 10 | a traffic report outside `CONNECTED` |
  | `OWLINK_ERR_STALE` | 11 | a traffic report about a connection that isn't current |
  | `OWLINK_ERR_UNSUPPORTED` | 12 | not in this build (the Pico W wake without lwIP's netif callback) |
  | `OWLINK_ERR_PLATFORM` | 13 | the SDK refused a step of the port's setup |

- **`owlink_result_name()`**: the code's name without `OWLINK_` (`"OK"`, `"ERR_LOCK"`, ...),
  `"?"` for a value out of range; for logs. The examples print it when a setup step fails.
- **`OWLINK_DEFAULT_POLL_PERIOD_MS`** (50): the default poll period, which
  `owlink_config_defaults()` fills in and `owlink_poll()` returns for a manager it can't run.
- **`docs/api.md`**: each public function with its results, in the order it checks them,
  where it may be called, and the rules the headers carried (network changes and storage
  lifetime, the traffic reports' numbering, the lock's failures, the configuration, the
  status, the events).
- **`docs/ports.md`**: each port's setup, contexts and limits (the README's port sections, and
  the port headers' long comments), the port rules (`owlink_map.h`), and writing a port.
- **`owlink_status_lines()`** prints `Status      : not initialised` for an uninitialised
  manager.
- **Tests:** scenario S33, the result codes: every public function with each of its failures,
  in its order of checks.

### Upgrading

- **Every changed signature.** Each one returned `bool` or `void` in 0.5.2:

  | Function | 0.5.2 | 0.6.0 |
  |---|---|---|
  | `owlink_config_defaults(cfg)` | `void` | `owlink_result_t` |
  | `owlink_init(m, port, cfg, ssid, password)` | `bool` | `owlink_result_t` |
  | `owlink_init_networks(m, port, cfg, networks, count)` | `bool` | `owlink_result_t` |
  | `owlink_set_network(m, ssid, password)` | `bool` | `owlink_result_t` |
  | `owlink_set_networks(m, networks, count)` | `bool` | `owlink_result_t` |
  | `owlink_set_event_cb(m, cb, user)` | `void` | `owlink_result_t` |
  | `owlink_set_lock(m, fn, arg)` | `bool` | `owlink_result_t` |
  | `owlink_start(m)`, `owlink_stop(m)` | `void` | `owlink_result_t` |
  | `owlink_wake(m)` | `void` | `owlink_result_t` |
  | `owlink_get_status(m, out)` | `void` | `owlink_result_t` |
  | `owlink_get_info(m, out)` | `void` | `owlink_result_t` |
  | `owlink_report_no_traffic(m, connection)`, `owlink_report_traffic_ok(m, connection)` | `bool` | `owlink_result_t` |
  | `owlink_status_lines(m, emit, ctx)` (`owlink_status.h`) | `void` | `owlink_result_t` |
  | `owlink_pico_w_port(port)` | `void` | `owlink_result_t` |
  | `owlink_pico_w_set_wake(fn, arg)` | `bool` | `owlink_result_t` |
  | `owlink_esp_idf_port(port)` | `bool` | `owlink_result_t` |
  | `owlink_arduino_port(port)` (each core) | `bool` | `owlink_result_t` |

  The checks of a former `bool` function change as follows:

  | 0.5.2 | 0.6.0 |
  |---|---|
  | `if (!owlink_init(...))` | `if (owlink_init(...) != OWLINK_OK)` |
  | `if (owlink_set_network(...))` | `if (owlink_set_network(...) == OWLINK_OK)` |
  | `bool ok = owlink_set_lock(...);` | `owlink_result_t result = owlink_set_lock(...);`, then compare `result` with `OWLINK_OK` |
  | `ASSERT_TRUE(owlink_report_no_traffic(...))` | `ASSERT_EQ(owlink_report_no_traffic(...), OWLINK_OK)` |

For example:

```c
owlink_result_t result = owlink_init(&wifi, &port, NULL, SSID, PASSWORD);

if (result != OWLINK_OK)
{
  printf("Wi-Fi: %s\n", owlink_result_name(result));   /* e.g. ERR_SSID */
}
```

- **A `bool`-style use of a former `bool` function compiles without a warning and now means
  the opposite.** `OWLINK_OK` is 0, so `!f()`, `if (f())`, `bool b = f()`, `f() && x`,
  `f() || x`, `f() ? a : b`, a `return f()` from a `bool` function and a test's
  `ASSERT_TRUE(f())` are true on a failure and false on success. The compiler doesn't catch
  it: search for every call of `owlink_init`, `owlink_init_networks`, `owlink_set_network`,
  `owlink_set_networks`, `owlink_set_lock`, `owlink_report_no_traffic`,
  `owlink_report_traffic_ok`, `owlink_pico_w_set_wake`, `owlink_esp_idf_port` and
  `owlink_arduino_port`, and compare each result with `OWLINK_OK` or a code.
- **A former `void` function's bare call still compiles and works as before.** Its result
  can be ignored (cast it to `(void)`, as the examples do) or checked: `owlink_set_event_cb()`,
  `owlink_start()`, `owlink_stop()`, `owlink_wake()` and `owlink_get_status()` return
  `OWLINK_ERR_LOCK` when the lock's take fails (they change nothing, as before), and
  `OWLINK_ERR_NULL` or `OWLINK_ERR_NOT_INIT` for a manager they can't use.
- **A failed give of the lock now returns `OWLINK_ERR_UNLOCK`, although the call took
  effect.** In 0.5.2 a lock hook whose give failed was ignored: the call returned `true` or
  simply ran. Now the call still does its work (the request recorded, the callback set, the
  status filled; a traffic report recorded only if it would have been `OWLINK_OK`), then
  returns `OWLINK_ERR_UNLOCK`, which wins over every other code: the lock is in an unknown
  state. A mechanical `!= OWLINK_OK` conversion reads it as "nothing happened". Where that
  matters, tell `OWLINK_ERR_LOCK` (nothing changed) apart from `OWLINK_ERR_UNLOCK` (done).
  `owlink_set_lock()`'s trial is the exception: a failed give there is `OWLINK_ERR_LOCK`,
  and the hook isn't kept. The polling task's own failures stay in
  `counters.lock_failures`.
- **`owlink_status_lines()` keys its "unavailable" line on the result:**
  `Status      : unavailable (lock)` comes when `owlink_get_status()` returns
  `OWLINK_ERR_LOCK`, no longer whenever `network_count` is 0. An uninitialised manager, which
  printed that line in 0.5.2, prints `Status      : not initialised`. A NULL manager or
  `emit` still prints nothing, and returns `OWLINK_ERR_NULL`. Code that parses the lines for
  "unavailable" to detect an uninitialised manager checks the result instead.
- **`owlink_poll()` returns 50, not 0, for a NULL or uninitialised manager**
  (`OWLINK_DEFAULT_POLL_PERIOD_MS`), so a loop that waits what it returns never spins. Code
  that took 0 to mean "not initialised" checks `owlink_init()`'s result instead.
- **The ports' setup results:** `owlink_esp_idf_port()` returns `OWLINK_ERR_NOT_INIT` when
  `owlink_esp_idf_create_sta_netif()` or `esp_wifi_init()` didn't come first, and
  `OWLINK_ERR_PLATFORM` for another refusal of `esp_wifi_set_storage()` (still logged);
  `owlink_pico_w_set_wake()` returns `OWLINK_ERR_UNSUPPORTED` without
  `LWIP_NETIF_EXT_STATUS_CALLBACK`; `owlink_arduino_port()` returns `OWLINK_ERR_PLATFORM` on
  the ESP32 core when `Network.begin()` or its event handler's registration was refused.
  Each returns `OWLINK_ERR_NULL` for a NULL `port` ([docs/ports.md](docs/ports.md)).
- **OpenRTOSAL 0.4.0** (the submodule `lib/OpenRTOSAL`; an existing clone runs
  `git submodule update --init` after pulling). Its
  [CHANGELOG, 0.4.0](https://github.com/thesourcebuild/OpenRTOSAL/blob/main/CHANGELOG.md#040)
  has the whole Upgrading list; these items touch an OpenWiFiLink build:
  - FreeRTOS (the Pico FreeRTOS example, ESP-IDF): the adapter links FreeRTOS's event-group
    functions. A build without FreeRTOS's `event_groups.c` defines `configUSE_EVENT_GROUPS 0`
    in its `FreeRTOSConfig.h`.
  - CMSIS-RTOS2: the adapter links the layer's `osTimer` and `osEventFlags` functions. A
    CMSIS-FreeRTOS build without them defines `RTOSAL_CMSIS_NO_TIMERS` /
    `RTOSAL_CMSIS_NO_EVENT_FLAGS` for the whole build. `RTOSAL_CMSIS_WAKE_FLAG` must be a
    single bit below bit 31, else the build stops with an `#error`.
  - ThreadX, Zephyr, POSIX threads and Win32: the thread records grew; recompile every file
    that declares a thread's storage.
  - Minimum versions for its new features: FreeRTOS V10.4.4 for timers; Zephyr 4.3 for
    event and thread flags, 4.2 for CMSIS-RTOS2 thread flags on Zephyr's CMSIS layer, 4.5.1
    for timers with `CONFIG_SMP`. Below them those functions aren't declared; the lock, the
    wake and the wait OpenWiFiLink uses keep 0.3.0's requirements.
  - ESP-IDF: OpenRTOSAL's component has `PRIV_REQUIRES esp_timer`, which ESP-IDF provides;
    only a build that leaves `esp_timer` out has to bring it back.
  - Its headers keep short comments too; each RTOS's details are in its `docs/<rtos>.md`.

### Fixed

- **A failure reason out of range from a port**, past the end of the reason enum or
  negative (MSVC's enums are signed), was taken as a valid reason: it was stored, and
  counted in `counters.failures_by_reason` at that index, outside the array. It is now
  read as no reason (`CONNECT_FAILED` while joining, else `LINK_LOST`), as one past the end
  already was.
- `owlink_state_name()`, `owlink_reason_name()` and `owlink_event_name()` give `"?"` for a
  negative value too, instead of reading before their tables.

### Unchanged

- `owlink_is_connected()`: still `bool`, a predicate (false also when it can't tell;
  `owlink_get_status()` says why). `owlink_poll()` still returns the wait in ms, and the
  name functions (`owlink_state_name()`, `owlink_reason_name()`, `owlink_event_name()`,
  `owlink_reason_hint()`) their strings. `owlink_esp_idf_create_sta_netif()` still returns
  the netif (NULL on failure), and `owlink_esp_idf_set_wake()` nothing.
- The port contract: `owlink_port_t`'s functions keep their `bool` / `void` returns, and the
  lock hook `owlink_lock_fn_t` stays `bool`, so OpenRTOSAL's adapters
  (`rtosal_freertos_lock`, ...) still pass in directly.
- MicroPython: no API change (`ValueError` for bad arguments, `True` / `False` from the
  traffic reports).
- The state machine, its events and reasons.

## 0.5.2

Nothing in OpenWiFiLink's own API changes.

- **OpenRTOSAL 0.3.0** (the submodule `lib/OpenRTOSAL`; an existing clone runs
  `git submodule update --init` after pulling). Its creation helpers say which memory they
  use: `_create_static()` in your memory, ended by `_delete_static()`; `_create_heap()` where
  the helper allocates, ended by `_delete_heap()`. The examples, this README and the threaded
  test use the new names. **Code copied from 0.5.1's examples renames
  `rtosal_freertos_mutex_init()` to `rtosal_freertos_mutex_create_static()`**; the old names
  no longer exist (an error with GCC 14+, Clang 16+ and C++; elsewhere a warning, then a link
  error). OpenRTOSAL's ["Changes in 0.3.0"](https://github.com/thesourcebuild/OpenRTOSAL/blob/main/CHANGELOG.md#030) maps every old name.
- **On POSIX and Win32 the lock must now be made by `rtosal_<host>_mutex_create_static()` or
  `_create_heap()`.** A raw `pthread_mutex_t` or `SRWLOCK`, which 0.5.1 accepted, no longer
  works: in practice `owlink_set_lock()` then returns false, even for
  `rtosal_win32_mutex_t m = SRWLOCK_INIT;`, which still compiles.
- **CMSIS-RTOS2 builds:** OpenRTOSAL 0.3.0 changes what its CMSIS adapter needs from the
  layer; see its ["Changes in 0.3.0"](https://github.com/thesourcebuild/OpenRTOSAL/blob/main/CHANGELOG.md#030).

## 0.5.1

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

## 0.5.0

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

## 0.4.0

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
  wait on a notification, an event group or a semaphore.
- **`extensions/`:** the lock, the wake and the wait for FreeRTOS, CMSIS-RTOS2, ThreadX,
  Zephyr, pthread and Win32 ([Locks and waking](README.md#locks-and-waking-rtos)). The ESP-IDF
  component compiles the FreeRTOS one; the Pico FreeRTOS and ESP-IDF examples use it.
- **The Pico W port knows no RTOS:** it no longer `#error`s on
  `configSUPPORT_STATIC_ALLOCATION` or `LWIP_NETIF_EXT_STATUS_CALLBACK`; without the latter,
  `owlink_pico_w_set_wake()` returns false.
- **Tests:** the threaded test (`tests/test_owlink_threads.c`), run by ctest.

## 0.3.0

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
