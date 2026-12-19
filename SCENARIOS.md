# OpenWiFiLink scenarios

The tested behaviour, one row per scenario. Two tests implement every row and name its ID:

- `tests/test_owlink.c`: the C core, the port rules in `owlink_map.c` and the
  status lines;
- `tests/test_owlink.py`: the MicroPython twin.

A third, `tests/test_owlink_threads.c`, runs the C core under real threads with the host's
RTOS extension (the T rows).

A scenario that changes goes into both tests. The port rules M02, M03, M06, M07, M08 and M09 are C
only (MicroPython has no ESP-IDF event record, no UNO R4 and no lwIP access; its links have
the P rows instead), as is C04 (no NULL in Python), and so are S20's lock-hook checks and S21
(MicroPython has no lock) and the T rows; the P rows are MicroPython only. The
status lines (C rows) are `owlink_status.c` in C and `status_lines()` in Python.

**Conventions.** Times are milliseconds on a fake clock. The configuration is the default
(poll period 50, start timeout 5000, join timeout 20000, recovery timeout 20000, backoff
1000 to 30000, jitter 50 %, restart after 5 failures) unless a row says otherwise. "Link X"
is what the fake port's `link_status()` returns from then on. The backoff delay is
`nominal - span + rand32() % (2 * span + 1)` with `span = nominal * jitter / 100`, so a
`rand32()` of 0 gives the lowest delay.

## Core

| ID | Scenario | Expected |
|---|---|---|
| S01 | `start()`; link DOWN; then link UP | IDLE → STARTING → JOINING (one `join()`) → CONNECTED; 1 attempt, 1 success, 0 failures |
| S02 | `start()`; link OFF for 5000 | stays STARTING, then BACKOFF with DRIVER_ERROR; no `join()`, no `leave()` |
| S03 | `join()` returns false | JOINING, then BACKOFF with DRIVER_ERROR; one `leave()` |
| S04 | joining; link FAILED AUTH_FAILED raw 202 | BACKOFF with AUTH_FAILED, last raw 202; one `leave()` |
| S05 | joining; link FAILED LINK_LOST | BACKOFF with CONNECT_FAILED (no link existed yet) |
| S06 | joining; link NO_IP for 20000 / link JOINING for 20000 / link DOWN for 20000 / link JOINING with reason AP_NOT_FOUND (a code still showing) for 20000 | BACKOFF with DHCP_TIMEOUT / JOIN_TIMEOUT / JOIN_TIMEOUT / AP_NOT_FOUND, at exactly 20000; one `leave()` each |
| S07 | joining; link OFF | BACKOFF with DRIVER_ERROR; no `leave()` |
| S08 | connected; link JOINING; then link UP | RECOVERING (event LINK_INTERRUPTED, reason LINK_LOST), then CONNECTED; 1 disconnect, 0 failures, still 1 success |
| S09 | connected; link NO_IP | RECOVERING (event LINK_INTERRUPTED, reason IP_LOST) |
| S10 | recovering for 20000 | BACKOFF with RECOVERY_TIMEOUT; one `leave()` |
| S11 | connected; link DOWN / FAILED AUTH_FAILED / OFF; recovering; link DOWN | BACKOFF with LINK_LOST + `leave()` / AUTH_FAILED + `leave()` / DRIVER_ERROR, no `leave()`; LINK_LOST + `leave()` |
| S12 | repeated AUTH_FAILED, `rand32()` 0; then connected and one more failure | delays 500, 1000, 2000, 4000, 8000, 15000, 15000 (nominal 1, 2, 4, 8, 16, 30, 30 s); after connecting 500 again |
| S13 | first failure with `rand32()` 0 / 1000 / 1001 | delay 500 / 1500 / 500 (the range is 500 to 1500) |
| S14 | join timeout 1000; link JOINING throughout | after the 5th JOIN_TIMEOUT and its backoff: one `radio_restart()`, then STARTING, then JOINING; the 2nd restart only after 5 more; connecting resets the count (3 JOIN_TIMEOUTs, connected, a drop, then 5 more: the restart only after those 5) |
| S15 | 3 JOIN_TIMEOUTs, 10 AUTH_FAILED, AP_NOT_FOUND and CONNECT_FAILED, then 2 JOIN_TIMEOUTs | no restart during the 10; the restart after the 5th restartable failure (the others leave the count as it is); with `restart_after_failures` 0, 12 JOIN_TIMEOUTs restart nothing |
| S16 | backoff ends with link OFF; then link DOWN | STARTING (event INTERFACE_OFF) with no `join()`; then JOINING |
| S17 | connected: `stop()` / running: `start()` / idle: `start(); stop()` / connected: `stop(); start()` / `stop()` from the callback | IDLE + one `leave()` / no change / stays IDLE / stays CONNECTED / IDLE at the next due poll |
| S18 | poll before it is due; `wake()`, the link DOWN, and a poll 5 ms after the last; one more poll; and the returned wait | only `now_ms()` is called and the remaining time comes back (50 at once, 40 after 10 ms); never above 50; after `wake()` that poll runs at once (the link read: BACKOFF), and the next early one only reads the clock again; in BACKOFF with 30 ms left, 30 |
| S19 | clock starts 5000 before the 2^32 wrap; link JOINING | JOIN_TIMEOUT 20000 after entering JOINING, across the wrap |
| S20 | `config_defaults()`, NULL config; each zero period / timeout / base, base above max, jitter 101, NULL port or SSID, a missing port function; an SSID of 0, 1, 32 and 33 bytes, a password of 0, 64 and 65 bytes | the documented defaults (`leave_timeout_ms` 300), the same with NULL; `leave_timeout_ms` 0 accepted (no wait); every invalid case rejected; `restart_after_failures` 0 accepted; the SSIDs of 1 and 32 bytes and the passwords of 0 and 64 accepted, the others rejected; `init_networks()` accepts a list of 1 to 255 valid networks and rejects a NULL list, a count of 0, 256 or 257 (checked before it is narrowed), an entry with a NULL or 33-byte SSID or a 65-byte password, and what `init()` rejects. C only, the lock hook: `set_lock()` on a NULL or a never-initialised (zero-filled) manager is rejected; NULL `fn` is no lock (the requests then take none); `init()` clears a lock set before. MicroPython: the link without one of its methods is rejected too, and a period, timeout or backoff maximum above 2^28 ms (its timers run on `ticks_diff()`); lengths count UTF-8 bytes (16 × "é" is 32), and an SSID or password that isn't a `str` (`bytes`, an int) or holds a NUL is rejected; `networks=` takes 1 to 255 (ssid, password) pairs instead of `ssid` and `password` (256, a non-list, a string or a 1- or 3-item entry rejected, and so is `networks` with `ssid` or `password`), frozen: changing the caller's list or its entries later changes nothing |
| S21 | every scenario above, the fake lock set with `set_lock()` after every `init()` and its count zeroed | the scenario's own calls took the lock (a count above 0, so a lost lock fails), no port call and no callback with the lock held, no nested lock; the callback comes after the transition's port call (`join()` before JOINING, `radio_restart()` before RADIO_RESTARTED) |
| S22 | a failure; link DOWN during the backoff (the port after our `leave()`) | still 1 failure when the backoff ends |
| S23 | clock starts 5000 before the wrap; connected, polled once a day for 60 days; then link DOWN, `stop()`, and 60 more days | time in CONNECTED grows by exactly 60 days (past the 2^32 ms wrap, 49.7 days, and past MicroPython's shorter ticks period); then time in IDLE and the failure age grow by 60 days |
| S24 | restart after 1 failure, join timeout 1000: connect; link NO_IP; FAILED AUTH_FAILED raw 202; link JOINING until a restart; a failure, then link OFF when the backoff ends; `set_network(NetB)`; `stop()` | one event per transition: STARTED, JOINING, CONNECTED; DISCONNECTED then LINK_INTERRUPTED, both with IP_LOST; FAILED with AUTH_FAILED, raw 202, retry 500; RADIO_RESTARTED; INTERFACE_OFF; NETWORK_CHANGED; STOPPED. Fields that don't apply are NONE / 0; every event name, and `?` out of range (C) |
| S25 | connected, then: link JOINING, then link DOWN / link FAILED AUTH_FAILED raw 202 / `stop()`; and 5 drops and reconnects; connected, the callback unsets itself on DISCONNECTED, then link DOWN | DISCONNECTED (LINK_LOST) just before LINK_INTERRUPTED, and none when RECOVERING then fails / DISCONNECTED (AUTH_FAILED, raw 202) after `leave()` and just before FAILED / DISCONNECTED (NONE) just before STOPPED; exactly 5 DISCONNECTED, 5 disconnects counted; the rest of that transition's events still arrive (FAILED), and none after (no JOINING when the backoff ends), with no error |
| S26 | join timeout 1000: 5 JOIN_TIMEOUTs (a restart due); `stop()` during the backoff; `start()`; FAILED AUTH_FAILED | the first backoff again (500 with `rand32()` 0) and no radio restart: `stop()` resets the backoff and the escalation count |
| S27 | connected (connection 1): `report_no_traffic(1)` / joining: a report with any number / a report from `link_status()` during the JOINING read that sees UP, and one from the CONNECTED callback with its number / RECOVERING then CONNECTED: the old number and the new one / a report and link DOWN at the same poll / a report then `report_traffic_ok()` before the poll / connection 0xFFFFFFFF, then NO_IP and UP / the status's number while joining, connected, recovering, in backoff, then after `stop()`, a new connection and a change of networks | one `leave()`, DISCONNECTED (NO_TRAFFIC) then FAILED NO_TRAFFIC retry 500, 1 disconnect, 1 failure counted under NO_TRAFFIC; the reason is named NO_TRAFFIC / false / the first false (not yet CONNECTED), the second recorded and carried out at the next due poll / false, then recorded / FAILED LINK_LOST (the driver's row first), no NO_TRAFFIC / no failure / the next connection is 1 (0 is skipped) / 0, 1, 0, 0; then 2 and 3 (the numbers keep counting; the old one is refused) |
| S28 | connected; 5 times: a NO_TRAFFIC report, and the rejoin connects at once / 2 such cycles, `report_traffic_ok()`, then 5 more / `report_traffic_ok()` with no NO_TRAFFIC before / a cycle, then `report_traffic_ok()` and link NO_IP at the same poll / a cycle, then `report_traffic_ok()` from inside the read that reports NO_IP / a cycle, then RECOVERING and CONNECTED | every backoff 500 (connecting resets the backoff); no restart after 4, one `radio_restart()` after the 5th backoff (the reconnects keep the count) / the count starts over: the restart only after the 5 more / no event, nothing changes / the OK is applied (count 0) and RECOVERING follows / recorded and applied at that poll (count 0), then RECOVERING / the count (1) and the unproven mark are kept |
| S29 | networks NetA, NetB, NetC (open): joins that fail 3 times / NetA fails, NetB connects, then a drop / then a RECOVERY_TIMEOUT / then a NO_TRAFFIC; `stop()`, `start()` / join timeout 1000, link JOINING throughout / NetA, NetB: NetA connects but carries no traffic | joins NetA, NetB, NetC, NetA, each with its own SSID and password; FAILED names the network that failed, the status the one tried next (its index and the count) and the failure's network; STARTED and JOINING name NetA / the next join is NetB again (DISCONNECTED and FAILED name NetB) / NetB again / NetC; STOPPED names NetC, the status shows NetA, the next join is NetA / joins NetA, NetB, NetC, NetA, NetB, then one radio restart (the count spans the networks) / the next join is NetB; the SSID can't be assigned (MicroPython) |
| S30 | connected to TestNet: `set_network(NetB)` / in IDLE: `set_network(NetB)`, then `start()` / in IDLE: `set_network(NetB)` and `start()` / connected: `stop()` and `set_network(NetB)` / NetB then NetC / NetB, then NetC requested from inside this poll's `leave()` / NetB requested from inside `join()` (the STARTING step) / `set_network(TestNet, new-pass)` while connected / NetB, then NetD requested from the DISCONNECTED callback / NetB, then invalid requests (an empty or 33-byte SSID, a NULL or empty list, a NULL manager) / `set_networks(NetA, NetB, NetC)`, then `set_network(Solo)` / join timeout 1000: 5 JOIN_TIMEOUTs (a restart due), `set_network(NetB)` in the backoff / C: the init string reused in the DISCONNECTED callback once the status shows no change pending | pending until the next due poll; then DISCONNECTED (NONE, TestNet), NETWORK_CHANGED (NetB), one `leave()`, STARTING, then a join with NetB's SSID and password; 1 disconnect, 2 attempts, 2 connected / no event, nothing pending, the status shows NetB; the first join is NetB / STARTED and JOINING name NetB, no NETWORK_CHANGED / STOPPED names TestNet, no NETWORK_CHANGED; the next start joins NetB / NetC / NetC (carried out in this poll's commit) / the JOINING of TestNet unchanged, NETWORK_CHANGED (NetB) at the next due poll / NETWORK_CHANGED, then a join with TestNet and new-pass / NETWORK_CHANGED (NetB), the change pending again, a second NETWORK_CHANGED (NetD) at the next due poll, still 1 disconnect / false (C) or `ValueError` (MicroPython), and NetB is carried out / NetA with 3 networks, then Solo with 1, the next join Solo (MicroPython: the list is copied, later changes don't count) / NETWORK_CHANGED, the escalation count 0: no restart through 5 new failures, one after the 5th backoff / the event still names BufNetA (the manager's copy) |
| S31 | connected, `set_network(NetB)`, the port reading LEAVING: polled for 250 ms, then DOWN / LEAVING throughout / jitter 100 % (`rand32()` 0: no backoff delay), a failure, then LEAVING for 200 ms, then DOWN / `leave_timeout_ms` 0 with LEAVING / LEAVING while JOINING, CONNECTED, RECOVERING | no join while LEAVING, and every poll returns a wait above 0 (no spin), never above the period; the join at the next due poll after DOWN / the join once 300 ms have passed in STARTING / no join during the 200 ms, the join after DOWN / the join at once / read as DOWN: JOINING continues, CONNECTED and RECOVERING fail with LINK_LOST |

## Port rules (`owlink_map.c`)

| ID | Scenario | Expected |
|---|---|---|
| M01 | ESP-IDF reasons 8; 202, 205, 15, 204; 201, 210, 211, 212; 203; 200, 2, 4 | DOWN; AUTH_FAILED; AP_NOT_FOUND; ASSOC_FAILED; LINK_LOST (unlisted reasons too); raw is the reason |
| M02 | ESP32 record: init; START; `on_join(NetA)`; CONNECTED (NetA) without / with address; DISCONNECTED (NetA) 200; DISCONNECTED (NetA) 8; `on_leave()`; `on_join(NetA)` and CONNECTED; `mark_off()`; DISCONNECTED 202 and CONNECTED while off; START; STOP | OFF; DOWN; DOWN (not associated); NO_IP / UP; FAILED LINK_LOST; still FAILED LINK_LOST (an 8 never replaces a failure); DOWN; UP; OFF; still OFF; DOWN; OFF |
| M03 | Arduino ESP32 core's one-time retry: `on_join(NetA)`, DISCONNECTED 202, then its own DISCONNECTED 8 and CONNECTED with an address; our `leave()`; our `join()`; its CONNECTED | FAILED AUTH_FAILED; LEAVING (the retry's association left, its DISCONNECTED owed); DOWN (until this join's CONNECTED); UP |
| M04 | cyw43 codes 3, 2, 1, -1, -2, -3, and 0, 7, -9 with no join armed | UP, NO_IP, JOINING, ASSOC_FAILED, AP_NOT_FOUND, AUTH_FAILED; DOWN |
| M05 | cyw43: arm; 1; 0; disarm; 0; arm; 3; 0 | JOINING; FAILED CONNECT_FAILED raw 0; DOWN; UP (disarms); DOWN |
| M06 | UNO R4 status 0; 3 with / without address; 1; 4; 5; 6; 2, 7, 8, 9; 255 | DOWN; UP / NO_IP; AP_NOT_FOUND; CONNECT_FAILED; LINK_LOST; DOWN; DOWN; DRIVER_ERROR |
| M07 | ESP32 record, joined NetA and UP: `on_leave()` then CONNECTED (NetA); `on_join(NetB)`; late CONNECTED (NetA) and DISCONNECTED (NetA) 202; DISCONNECTED 201 naming NetBB, then Net; DISCONNECTED 201 without an SSID; DISCONNECTED 202 with a NULL SSID of length 4, and 203 naming a 33-byte SSID; `on_join(NetB)`, CONNECTED (NetB) without / with address; a 32-byte SSID joined and connected | LEAVING (nothing joined; the leave's DISCONNECTED owed), then DOWN after `on_join(NetB)`; DOWN; still DOWN, no failure (another network's events); still DOWN; FAILED AP_NOT_FOUND (taken); AUTH_FAILED, then ASSOC_FAILED (no usable SSID: taken); NO_IP / UP; UP |
| M08 | cyw43 tracker: `arm(NetA)`, 2 and 3 with DHCP running, unbound then bound / `arm(NetB)`: 3 with DHCP running and unbound, then 0 / `arm(NetB)`: 3 unbound, then bound / `arm(NetB)` again: 3 unbound / bound on NetA, `arm(NetB)` never seen UP, then `arm(NetA)`: 3 unbound, then bound / `leave(associated)`: 3, 1, then 0 / `leave(not associated)`: 3 / `leave(associated)`, then `arm(NetB)`: 1 / `leave(associated)`, then `disarm()`: 0 / `arm(NetC)`: 3 with DHCP off | distrusted (a first join); NO_IP, then UP and trusted / distrusted; NO_IP raw 3, still armed (`counts_up()` false and changes nothing), then FAILED CONNECT_FAILED / NO_IP, then UP, and NetB is the bound SSID / not distrusted: UP at once / the address nobody's after `arm(NetB)`; NetA distrusted, NO_IP, then UP and NetA bound again / LEAVING raw 3 (`counts_up()` false), LEAVING, DOWN (ended), DOWN / UP / JOINING (the join ended it) / DOWN / distrusted, but UP at once (a static address) |
| M09 | ESP32 record: `on_leave()` while joining (not associated) / associated: `on_leave()`, then NetA's DISCONNECTED 8 / associated, `on_leave()`, a DISCONNECTED without an SSID / associated, `on_leave()`, then `on_join(NetB)` (the manager's wait ran out) and NetA's late DISCONNECTED 8 / associated, `on_leave()`, `mark_off()` / then STOP | nothing pending / pending and LEAVING (with or without an address), then DOWN / nothing pending / the join ends it: DOWN, and NetA's late event changes nothing / nothing pending / nothing pending |

## Threads (`tests/test_owlink_threads.c`, C only)

Real threads and the host's clock, with the host's extension (Win32 on Windows, else
pthread). The manager's lock is the extension's, wrapped to record which thread holds it;
every port call and the callback check that the calling thread doesn't, and a nested take
is counted and refused.

| ID | Scenario | Expected |
|---|---|---|
| T01 | poll period 1000; the poller in the extension's loop; joining, then the fake link UP and the extension's wake; then DOWN and the wake | CONNECTED, then FAILED, each within 500 ms of its wake (without the wake: about 1000) |
| T02 | for 3 s: the poller; a thread reading the status every 1 ms; a thread cycling traffic reports, `set_network()`, `set_networks()`, `wake()`, `stop()` and `start()`; a thread flipping the link (UP, NO_IP, DOWN, JOINING) with a wake each time | no nested lock, no give by a non-owner, no port call or callback under the lock; every status consistent (`network < network_count`, the SSID one of the lists'); over 1000 lock takes, and more than 10 polls and 10 events |

ThreadSanitizer (WSL, `-fsanitize=thread`, run under `setarch $(uname -m) -R`) reports nothing
on them. The Zephyr extension runs the same two checks on Zephyr's `native_sim` (not in this
repository).

## MicroPython twin only (`owlink.py`)

| ID | Scenario | Expected |
|---|---|---|
| P01 | ESP32: `STAT_GOT_IP` with address 0.0.0.0 | NO_IP |
| P02 | ESP32: after a failure with 201, the next `connect()` still shows 201; then 202; then `GOT_IP` | no news while 201 shows; FAILED AUTH_FAILED on 202; UP |
| P03 | ESP32: the old code shows, `status('rssi')` answers (associated); at the join timeout | NO_IP; DHCP_TIMEOUT |
| P04 | rp2: after `connect()`, status 1 then 0 with no code | FAILED CONNECT_FAILED |
| P05 | ESP32: the driver refuses every call, with `OSError` / with `RuntimeError` (a code MicroPython doesn't name, such as `ESP_FAIL`) | `join()` returns false; `leave()`, `radio_restart()` and `info()` return; not associated; the interface reads OFF; through the manager, `poll()` never raises: DRIVER_ERROR, and `stop()` reaches IDLE |
| P06 | `radio_restart()` on rp2 / ESP32 | `deinit()` then `active(True)` (chip off, then up) / `active(False)` then `active(True)` |
| P07 | `link_for()`: no WLAN (a port without WiFi); the cyw43 driver; the ESP32 port's `WLAN`; another driver | CONNECTED through the host's network; the cyw43 link; the ESP32 link; `ValueError` |
| P08 | `run()` with a scripted `poll()` (50, 0, 20, 0, 7, ...) and a fake sleep; then cancelled / `_default_sleep()` of a module with `sleep_ms` / with only `sleep` / MicroPython: `run()` with the default sleep for 30 ms | it sleeps exactly what each `poll()` returns, 0 included; cancelling ends it with `CancelledError` and no poll follows / `sleep_ms(ms)` / `sleep(ms / 1000)` / it polls (the real `asyncio.sleep_ms`) |
| P09 | rp2 (`ipconfig()`, MicroPython 1.24+), bound on NetA and UP, `leave()` with the event late; then 0; `join(NetB)`, 3 unbound, 0, 3 bound / the event never coming, `join(NetB)` while the old link is still up: 3, 1, 3 unbound, 3 bound / the link already down at `leave()` / `join(NetA)` again with DHCP renewing / NetA, NetB never seen UP, then NetA: 3 unbound, then bound / a first join: 2, then 3 bound / no `ipconfig()`, the old link still up: 3, 1, 3 / through the manager, NetA's link stays up through `leave()` and the switch to NetB (join timeout 1000) | LINK_LEAVING raw 3, no address; DOWN; NO_IP (no address shown); FAILED CONNECT_FAILED (still armed); UP with the address / LEAVING, then (the join ends it) JOINING (no address), JOINING, NO_IP, UP / DOWN, never LEAVING / UP at once / NO_IP, then UP / NO_IP, then UP / JOINING, JOINING, UP / the join held through the backoff (500) and `leave_timeout_ms` (300), then JOINING until the join timeout: JOIN_TIMEOUT |
| P10 | ESP32, UP on NetA, then `leave()` with GOT_IP still showing; then the disconnect (8); `join(NetB)`, then GOT_IP / the event never coming: `join(NetB)`, then 8, then GOT_IP / `leave()`, status 8 already, `join(NetB)`, then GOT_IP / through the manager, GOT_IP never clears after `leave()` (join timeout 1000) | LINK_LEAVING, no address; DOWN; JOINING (8 is from before this `connect()`), then UP with the address / LEAVING, then (the join ends it) JOINING, DOWN, UP / DOWN, UP / held as LEAVING, joined, then JOIN_TIMEOUT |

## Status lines (`owlink_status.c`)

| ID | Scenario | Expected |
|---|---|---|
| C01 | connected, IP 192.168.1.23, RSSI -54 | one line each, without a line ending: state CONNECTED, the SSID, the IP, `-54 dBm`, `Last failure: none`, the join counters, disconnects and restarts; no hint, no `Next retry`; the password never appears |
| C02 | in BACKOFF after AUTH_FAILED raw 202 | `AUTH_FAILED (code 202), 0 s ago`, the password hint, `Next retry` |
| C03 | connected, then the link drops (LINK_LOST) | `Last failure: LINK_LOST`, one disconnect, `Next retry`, no hint (LINK_LOST has none; JOIN_TIMEOUT has one) |
| C04 | a NULL manager or a NULL line callback | nothing emitted |
| C05 | networks of a 32-byte SSID and NetB: the first fails with RECOVERY_TIMEOUT raw -2147483648 / one network: NO_TRAFFIC / three networks, a failure on NetA, then `set_networks()` to two | `SSID : NetB (2 of 2)` and the whole failure line with ` on ` and the 32-byte SSID (not cut short) / `SSID : TestNet`, `Last failure: NO_TRAFFIC (code 0)`, its hint, and no ` of ` or ` on ` / the failure's network unknown (`failure_ssid` empty), the failure still shown, without ` on ` |
