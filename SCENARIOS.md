# wifi_conn_mgr scenarios

The tested behaviour, one row per scenario. Two tests implement every row and name its ID:

- `tests/test_wifi_conn_mgr.c`: the C core, the port rules in `wifi_conn_mgr_map.c` and the
  status lines;
- `tests/test_wifi_conn_mgr.py`: the MicroPython twin.

A scenario that changes goes into both tests. The port rules M02, M03 and M06 are C only
(MicroPython has no ESP-IDF event record and no UNO R4), as is C04 (no NULL in Python); the
P rows are MicroPython only. The status lines (C rows) are `wifi_conn_mgr_status.c` in C and
`status_lines()` in Python.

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
| S18 | poll before it is due; and the returned wait | only `now_ms()` is called and the remaining time comes back (50 at once, 40 after 10 ms); never above 50; in BACKOFF with 30 ms left, 30 |
| S19 | clock starts 5000 before the 2^32 wrap; link JOINING | JOIN_TIMEOUT 20000 after entering JOINING, across the wrap |
| S20 | `config_defaults()`, NULL config; each zero period / timeout / base, base above max, jitter 101, NULL port or SSID, a lock without unlock, a missing port function | the documented defaults, the same with NULL; every invalid case rejected; `restart_after_failures` 0 accepted. MicroPython: the link without one of its methods is rejected too, and a period, timeout or backoff maximum above 2^28 ms (its timers run on `ticks_diff()`) |
| S21 | every scenario above | no port call and no callback with the lock held, no nested lock; the callback comes after the transition's port call (`join()` before JOINING, `radio_restart()` before RADIO_RESTARTED) |
| S22 | a failure; link DOWN during the backoff (the port after our `leave()`) | still 1 failure when the backoff ends |
| S23 | clock starts 5000 before the wrap; connected, polled once a day for 60 days; then link DOWN, `stop()`, and 60 more days | time in CONNECTED grows by exactly 60 days (past the 2^32 ms wrap, 49.7 days, and past MicroPython's shorter ticks period); then time in IDLE and the failure age grow by 60 days |
| S24 | restart after 1 failure, join timeout 1000: connect; link NO_IP; FAILED AUTH_FAILED raw 202; link JOINING until a restart; a failure, then link OFF when the backoff ends; `stop()` | one event per transition: STARTED, JOINING, CONNECTED; DISCONNECTED then LINK_INTERRUPTED, both with IP_LOST; FAILED with AUTH_FAILED, raw 202, retry 500; RADIO_RESTARTED; INTERFACE_OFF; STOPPED. Fields that don't apply are NONE / 0; every event name, and `?` out of range (C) |
| S25 | connected, then: link JOINING, then link DOWN / link FAILED AUTH_FAILED raw 202 / `stop()`; and 5 drops and reconnects | DISCONNECTED (LINK_LOST) just before LINK_INTERRUPTED, and none when RECOVERING then fails / DISCONNECTED (AUTH_FAILED, raw 202) after `leave()` and just before FAILED / DISCONNECTED (NONE) just before STOPPED; exactly 5 DISCONNECTED, 5 disconnects counted |
| S26 | join timeout 1000: 5 JOIN_TIMEOUTs (a restart due); `stop()` during the backoff; `start()`; FAILED AUTH_FAILED | the first backoff again (500 with `rand32()` 0) and no radio restart: `stop()` resets the backoff and the escalation count |

## Port rules (`wifi_conn_mgr_map.c`)

| ID | Scenario | Expected |
|---|---|---|
| M01 | ESP-IDF reasons 8; 202, 205, 15, 204; 201, 210, 211, 212; 203; 200, 2, 4 | DOWN; AUTH_FAILED; AP_NOT_FOUND; ASSOC_FAILED; LINK_LOST (unlisted reasons too); raw is the reason |
| M02 | ESP32 record: init; START; CONNECTED without / with address; DISCONNECTED 200; DISCONNECTED 8; `clear_failure()`; `mark_off()`; DISCONNECTED 202 and CONNECTED while off; START | OFF; DOWN; NO_IP / UP; FAILED LINK_LOST; still FAILED LINK_LOST (an 8 never replaces a failure); DOWN; OFF; still OFF; DOWN |
| M03 | Arduino ESP32 core's one-time retry: DISCONNECTED 202, then its own DISCONNECTED 8 and CONNECTED with an address; then our `join()` clears | FAILED AUTH_FAILED until cleared; then UP |
| M04 | cyw43 codes 3, 2, 1, -1, -2, -3, and 0, 7, -9 with no join armed | UP, NO_IP, JOINING, ASSOC_FAILED, AP_NOT_FOUND, AUTH_FAILED; DOWN |
| M05 | cyw43: arm; 1; 0; disarm; 0; arm; 3; 0 | JOINING; FAILED CONNECT_FAILED raw 0; DOWN; UP (disarms); DOWN |
| M06 | UNO R4 status 0; 3 with / without address; 1; 4; 5; 6; 2, 7, 8, 9; 255 | DOWN; UP / NO_IP; AP_NOT_FOUND; CONNECT_FAILED; LINK_LOST; DOWN; DOWN; DRIVER_ERROR |

## MicroPython twin only (`wifi_conn_mgr.py`)

| ID | Scenario | Expected |
|---|---|---|
| P01 | ESP32: `STAT_GOT_IP` with address 0.0.0.0 | NO_IP |
| P02 | ESP32: after a failure with 201, the next `connect()` still shows 201; then 202; then `GOT_IP` | no news while 201 shows; FAILED AUTH_FAILED on 202; UP |
| P03 | ESP32: the old code shows, `status('rssi')` answers (associated); at the join timeout | NO_IP; DHCP_TIMEOUT |
| P04 | rp2: after `connect()`, status 1 then 0 with no code | FAILED CONNECT_FAILED |
| P05 | ESP32: the driver refuses every call, with `OSError` / with `RuntimeError` (a code MicroPython doesn't name, such as `ESP_FAIL`) | `join()` returns false; `leave()`, `radio_restart()` and `info()` return; not associated; the interface reads OFF; through the manager, `poll()` never raises: DRIVER_ERROR, and `stop()` reaches IDLE |
| P06 | `radio_restart()` on rp2 / ESP32 | `deinit()` then `active(True)` (chip off, then up) / `active(False)` then `active(True)` |
| P07 | `link_for()`: no WLAN (a port without WiFi); the cyw43 driver; the ESP32 port's `WLAN`; another driver | CONNECTED through the host's network; the cyw43 link; the ESP32 link; `ValueError` |

## Status lines (`wifi_conn_mgr_status.c`)

| ID | Scenario | Expected |
|---|---|---|
| C01 | connected, IP 192.168.1.23, RSSI -54 | one line each, without a line ending: state CONNECTED, the SSID, the IP, `-54 dBm`, `Last failure: none`, the join counters, disconnects and restarts; no hint, no `Next retry`; the password never appears |
| C02 | in BACKOFF after AUTH_FAILED raw 202 | `AUTH_FAILED (code 202), 0 s ago`, the password hint, `Next retry` |
| C03 | connected, then the link drops (LINK_LOST) | `Last failure: LINK_LOST`, one disconnect, `Next retry`, no hint (LINK_LOST has none; JOIN_TIMEOUT has one) |
| C04 | a NULL manager or a NULL line callback | nothing emitted |
