"""
WiFi connection manager for MicroPython: the twin of the C library in this repository
(src/), for the cyw43 (Pico W, Pico 2 W) and ESP32 drivers.

One state machine owns the station's connection: it joins, backs off with jitter after a
failure, waits for the driver's own recovery, and restarts the radio after repeated failures
that a restart can help with. It never resets the board. The states, the transition table,
the reasons, the backoff, the escalation, the counters and the status lines are the C
library's; SCENARIOS.md lists the behaviour both implement, and the tests name its rows.

    wlan = network.WLAN(network.STA_IF)
    wlan.active(True)                        # the boot bring-up, before link_for()
    wifi = WifiConnMgr(link_for(wlan), SSID, PASSWORD)
    wifi.start()
    while True:
        wait_ms = wifi.poll()                # limits its own rate: call it on every pass
        ...                                  # wait at most wait_ms before the next call

A link adapts the board's WLAN: Cyw43Link (rp2: Pico W, Pico 2 W), Esp32Link (ESP32), and
HostLink for a port without WiFi (unix: the host's network, always up).
"""

import os
import sys
import time

# States
IDLE, STARTING, JOINING, CONNECTED, RECOVERING, BACKOFF = range(6)
STATE_NAMES = ("IDLE", "STARTING", "JOINING", "CONNECTED", "RECOVERING", "BACKOFF")

# Reasons, kept apart from the state
(NONE, AUTH_FAILED, AP_NOT_FOUND, ASSOC_FAILED, CONNECT_FAILED, DHCP_TIMEOUT, JOIN_TIMEOUT,
 LINK_LOST, IP_LOST, RECOVERY_TIMEOUT, DRIVER_ERROR) = range(11)
REASON_NAMES = ("NONE", "AUTH_FAILED", "AP_NOT_FOUND", "ASSOC_FAILED", "CONNECT_FAILED",
                "DHCP_TIMEOUT", "JOIN_TIMEOUT", "LINK_LOST", "IP_LOST", "RECOVERY_TIMEOUT",
                "DRIVER_ERROR")

# A link's reading: (link, reason, raw code)
LINK_OFF, LINK_DOWN, LINK_JOINING, LINK_NO_IP, LINK_UP, LINK_FAILED = range(6)

# Events: what happened, one per transition, each implying the state it enters; leaving
# CONNECTED also raises EVENT_DISCONNECTED first
(EVENT_STARTED, EVENT_JOINING, EVENT_CONNECTED, EVENT_LINK_INTERRUPTED, EVENT_FAILED,
 EVENT_RADIO_RESTARTED, EVENT_INTERFACE_OFF, EVENT_STOPPED, EVENT_DISCONNECTED) = range(9)
EVENT_NAMES = ("STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED", "FAILED",
               "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED")
# The state each event enters (EVENT_DISCONNECTED enters none)
_EVENT_STATES = (STARTING, JOINING, CONNECTED, RECOVERING, BACKOFF, STARTING, STARTING, IDLE)


class Event:
    """An event, as the callback gets it. The fields that don't apply to its id are NONE / 0.

    - id: EVENT_STARTED (start() carried out: STARTING, waiting for the interface),
      EVENT_JOINING (a join attempt started), EVENT_CONNECTED (joined with an address),
      EVENT_LINK_INTERRUPTED (the link or the address went; the driver recovers by itself),
      EVENT_FAILED (a failure: BACKOFF until retry_ms has passed), EVENT_RADIO_RESTARTED
      (repeated failures restarted the radio), EVENT_INTERFACE_OFF (the backoff ended with the
      interface off), EVENT_STOPPED (stop() carried out) or EVENT_DISCONNECTED (left
      CONNECTED: raised just before the event of the transition that left it)
    - reason: FAILED: the failure; LINK_INTERRUPTED: LINK_LOST (the driver rejoins) or
      IP_LOST (DHCP renews); DISCONNECTED: the reason of the event that follows
    - raw: FAILED (and the DISCONNECTED before it): the platform's own code
    - retry_ms: FAILED: time until the next attempt
    """

    def __init__(self, event_id, reason=NONE, raw=0, retry_ms=0):
        self.id = event_id
        self.reason = reason
        self.raw = raw
        self.retry_ms = retry_ms


# Failures a radio restart can help with; the others never escalate
_RESTARTABLE = (JOIN_TIMEOUT, ASSOC_FAILED, DHCP_TIMEOUT, RECOVERY_TIMEOUT, DRIVER_ERROR)

# The backoff exponent stops growing here (the delay reaches the maximum long before)
_BACKOFF_N_MAX = 31

# The timers use ticks_diff(), right only within half the ticks period (2^29 ms, 6.2 days,
# on rp2 and ESP32): periods, timeouts and the backoff maximum stay below this, with margin
# for the jitter and a late poll
_MAX_TIMER_MS = 1 << 28

# The long clock (time in state, failure age) takes in the ticks at least this often, so a
# ticks_diff() over the ticks since is always in range
_FOLD_MS = 3600000

# What the ESP32 driver raises when it refuses a call: OSError for the codes MicroPython
# names, RuntimeError for the rest, ESP_FAIL among them (network_common.c)
_ESP32_ERRORS = (OSError, RuntimeError)

# The methods a link provides
_LINK_METHODS = ("join", "leave", "read", "radio_restart", "info")

# ESP-IDF disconnect reasons, as MicroPython's ESP32 status() passes them on
_ESP_ASSOC_LEAVE = 8
_ESP_AUTH = (202, 205, 15, 204)
_ESP_NO_AP = (201, 210, 211, 212)
_ESP_ASSOC_FAIL = 203

# MicroPython ESP32 status() values that are not disconnect reasons (modnetwork.h)
_STAT_IDLE = 1000
_STAT_CONNECTING = 1001
_STAT_GOT_IP = 1010

# cyw43 link codes (cyw43_tcpip_link_status(), which rp2's status() returns)
_CYW43_UP = 3


def map_esp_reason(code):
    """An ESP-IDF disconnect reason as (link, reason): 8 is our own leave; reasons not in
    the table are LINK_LOST."""
    if code == _ESP_ASSOC_LEAVE:
        return LINK_DOWN, NONE
    if code in _ESP_AUTH:
        return LINK_FAILED, AUTH_FAILED
    if code in _ESP_NO_AP:
        return LINK_FAILED, AP_NOT_FOUND
    if code == _ESP_ASSOC_FAIL:
        return LINK_FAILED, ASSOC_FAILED
    return LINK_FAILED, LINK_LOST


def map_cyw43(code, armed):
    """A cyw43 link code as (link, reason). With a join of ours armed, 0 means the attempt
    ended without leaving a code (after a bad password the driver disassociates)."""
    if code == _CYW43_UP:
        return LINK_UP, NONE
    if code == 2:
        return LINK_NO_IP, NONE
    if code == 1:
        return LINK_JOINING, NONE
    if code == -1:
        return LINK_FAILED, ASSOC_FAILED
    if code == -2:
        return LINK_FAILED, AP_NOT_FOUND
    if code == -3:
        return LINK_FAILED, AUTH_FAILED
    if armed:
        return LINK_FAILED, CONNECT_FAILED
    return LINK_DOWN, NONE


def _urandom32():
    return int.from_bytes(os.urandom(4), "little")


def _ip_info(wlan, connected):
    """The address, RSSI and channel while connected (None where unknown or refused)."""
    info = {"ip": None, "rssi": None, "channel": None}
    if connected:
        info["ip"] = wlan.ifconfig()[0]
        try:
            info["rssi"] = wlan.status("rssi")
        except (OSError, RuntimeError, ValueError):
            pass
        try:
            info["channel"] = wlan.config("channel")
        except (OSError, RuntimeError, ValueError):
            pass
    return info


class Cyw43Link:
    """rp2 (Pico W, Pico 2 W): status() is cyw43_tcpip_link_status(), which checks the
    address itself. The chip's own rejoin after a drop shows as 1 or 2 (RECOVERING)."""

    def __init__(self, wlan):
        self._wlan = wlan
        self._armed = False  # a join of ours, until UP

    def join(self, ssid, password):
        try:
            self._wlan.connect(ssid, password)
        except OSError:
            self._armed = False
            return False
        self._armed = True
        return True

    def leave(self):
        self._armed = False
        self._wlan.disconnect()

    def read(self):
        if not self._wlan.active():
            return LINK_OFF, NONE, 0
        code = self._wlan.status()
        if code == _CYW43_UP:
            self._armed = False
        link, reason = map_cyw43(code, self._armed)
        return link, reason, code

    def radio_restart(self):
        # deinit() powers the chip off (cyw43_deinit()); active(True) powers it up and loads
        # its firmware. active(False) is not enough: for the station it only leaves.
        self._armed = False
        self._wlan.deinit()
        self._wlan.active(True)

    def info(self):
        return _ip_info(self._wlan, self._wlan.status() == _CYW43_UP)


class Esp32Link:
    """ESP32. Create it after wlan.active(True): it sets reconnects=0 (config() reads the
    driver's configuration first), which MicroPython stores as 1 and which stops its own
    reconnects; the default retries forever. The value survives active(False/True)."""

    def __init__(self, wlan):
        self._wlan = wlan
        self._stale = None  # a code still showing from before our latest connect()
        wlan.config(reconnects=0)

    def join(self, ssid, password):
        try:
            self._wlan.connect(ssid, password)
        except _ESP32_ERRORS:
            return False
        # MicroPython keeps the previous attempt's code until GOT_IP or a new disconnect
        # (connect() doesn't reset it, and a disconnect() of a station that isn't connected
        # posts no event): a code showing now is not this attempt's.
        status = self._wlan.status()
        self._stale = status if _is_esp_reason(status) else None
        return True

    def leave(self):
        # A driver that refuses (not started, or an internal error) is left as it is: the
        # manager backs off, and the next join() or radio restart starts from scratch
        try:
            self._wlan.disconnect()
        except _ESP32_ERRORS:
            pass

    def _associated(self):
        # status('rssi') asks esp_wifi_sta_get_ap_info(), which fails unless associated
        try:
            self._wlan.status("rssi")
            return True
        except _ESP32_ERRORS:
            return False

    def read(self):
        wlan = self._wlan
        if not wlan.active():
            return LINK_OFF, NONE, 0
        status = wlan.status()
        if status == _STAT_GOT_IP:
            # STAT_GOT_IP is set on GOT_IP and cleared only on a disconnect: after a lease
            # expires while associated it would stay. The address is read live.
            self._stale = None
            return (LINK_UP if _has_address(wlan) else LINK_NO_IP), NONE, status
        is_reason = _is_esp_reason(status)
        if is_reason and status != self._stale:
            link, reason = map_esp_reason(status)
            return link, reason, status
        if self._associated():
            return LINK_NO_IP, NONE, status
        if is_reason:
            # The previous attempt's code: no news yet, but it is the attempt's result if
            # the join times out
            return LINK_JOINING, map_esp_reason(status)[1], status
        return (LINK_JOINING if status == _STAT_CONNECTING else LINK_DOWN), NONE, status

    def radio_restart(self):
        # esp_wifi_stop() / esp_wifi_start(); active(True) waits for STA_START. A driver that
        # refuses stays off: STARTING then ends in DRIVER_ERROR at its timeout.
        try:
            self._wlan.active(False)
            self._wlan.active(True)
        except _ESP32_ERRORS:
            pass

    def info(self):
        return _ip_info(self._wlan, self._wlan.status() == _STAT_GOT_IP and
                        _has_address(self._wlan))


class HostLink:
    """A port without WiFi (unix): the host's network, always up."""

    def join(self, ssid, password):
        return True

    def leave(self):
        pass

    def read(self):
        return LINK_UP, NONE, 0

    def radio_restart(self):
        pass

    def info(self):
        return {"ip": None, "rssi": None, "channel": None}


def _is_esp_reason(status):
    return status not in (_STAT_IDLE, _STAT_CONNECTING, _STAT_GOT_IP)


def _has_address(wlan):
    return wlan.ifconfig()[0] != "0.0.0.0"


def link_for(wlan, platform=None):
    """The link for this board's WLAN, by its driver: cyw43 (Pico W, Pico 2 W) or the ESP32
    port's own. None (a port without WiFi) gives HostLink. Other drivers, such as NINA or
    ESP-Hosted on some rp2 boards, report other status codes and need a link of their own."""
    driver = type(wlan).__name__
    if wlan is None:
        return HostLink()
    if driver == "CYW43":
        return Cyw43Link(wlan)
    if driver == "WLAN" and (platform or sys.platform) == "esp32":
        return Esp32Link(wlan)
    raise ValueError("no WiFi link for the %s driver" % driver)


class WifiConnMgr:
    """The manager (README.md describes the transition table this class implements row by
    row). now_ms, ticks_diff and rand32 can be injected, for the
    tests: now_ms returns ticks that wrap at a port-defined period, and ticks_diff is the
    difference that goes with them.

    The timers run on ticks_diff(), so the period, the timeouts and backoff_max_ms are at
    most 2^28 ms (3.1 days; the C core allows up to 2^32). Time in state and the failure age
    come from a clock without limit, which poll() keeps up to date."""

    def __init__(self, link, ssid, password=None, poll_period_ms=50, start_timeout_ms=5000,
                 join_timeout_ms=20000, recovery_timeout_ms=20000, backoff_base_ms=1000,
                 backoff_max_ms=30000, jitter_pct=50, restart_after_failures=5,
                 now_ms=None, ticks_diff=None, rand32=None):
        if ssid is None:
            raise ValueError("no SSID")
        for name in _LINK_METHODS:
            if not hasattr(link, name):
                raise ValueError("the link has no " + name + "()")
        for value in (poll_period_ms, start_timeout_ms, join_timeout_ms, recovery_timeout_ms,
                      backoff_base_ms):
            if value <= 0:
                raise ValueError("a zero period, timeout or backoff base")
        if max(poll_period_ms, start_timeout_ms, join_timeout_ms, recovery_timeout_ms,
               backoff_max_ms) > _MAX_TIMER_MS:
            raise ValueError("a period, timeout or backoff above 2^28 ms")
        if backoff_base_ms > backoff_max_ms or not 0 <= jitter_pct <= 100 or \
                restart_after_failures < 0:
            raise ValueError("invalid backoff, jitter or restart setting")
        self.link = link
        self.ssid = ssid
        self._password = password
        self.poll_period_ms = poll_period_ms
        self.start_timeout_ms = start_timeout_ms
        self.join_timeout_ms = join_timeout_ms
        self.recovery_timeout_ms = recovery_timeout_ms
        self.backoff_base_ms = backoff_base_ms
        self.backoff_max_ms = backoff_max_ms
        self.jitter_pct = jitter_pct
        self.restart_after_failures = restart_after_failures
        self._now = now_ms or time.ticks_ms
        self._ticks_diff = ticks_diff or time.ticks_diff
        self._rand32 = rand32 or _urandom32
        self._event_cb = None
        self._run_requested = False
        self._tick = self._now()  # the ticks taken into _clock_ms so far
        self._clock_ms = 0        # the long clock: ms since the manager was created
        self._state = IDLE
        self._state_tick = self._tick  # ticks at the entry to the state (the timers)
        self._state_ms = 0             # the long clock at the entry to the state
        self._polled = False
        self._poll_tick = 0  # ticks at the latest poll that ran
        self._wait_ms = 0
        self._backoff_ms = 0
        self._backoff_n = 0
        self._restartable = 0
        self._has_failure = False
        self._last_reason = NONE
        self._last_raw = 0
        self._failure_ms = 0
        self.counters = {
            "join_attempts": 0, "join_successes": 0, "failures": 0, "disconnects": 0,
            "radio_restarts": 0, "failures_by_reason": [0] * len(REASON_NAMES),
            "last_connect_ms": None,
        }

    # ---- API ----

    def set_event_cb(self, cb):
        """cb(event): an Event, once per event, from inside poll(), after the transition's
        call to the link (so on EVENT_RADIO_RESTARTED the radio has already been
        restarted)."""
        self._event_cb = cb

    def start(self):
        """Request running: the last of start() / stop() wins, at the next due poll()."""
        self._run_requested = True

    def stop(self):
        self._run_requested = False

    def poll(self):
        """Run the state machine; return the ms until it next needs to run (at most
        poll_period_ms). A call before that only reads the clock."""
        tick = self._now()
        if self._polled:
            elapsed = self._ticks_diff(tick, self._poll_tick)
            if elapsed < self._wait_ms:
                return self._wait_ms - elapsed
        if self._ticks_diff(tick, self._tick) >= _FOLD_MS:
            self._clock_at(tick)
        self._step(tick)
        tick = self._now()  # a link call may have taken a while
        wait = self._next_wait(tick)
        self._polled = True
        self._poll_tick = tick
        self._wait_ms = wait
        return wait

    def is_connected(self):
        return self._state == CONNECTED

    def state(self):
        return self._state

    def status(self):
        """State, time in state, last failure (reason, raw code, age), counters, next retry."""
        now = self._clock_at(self._now())
        in_state = now - self._state_ms
        next_retry = 0
        if self._state == BACKOFF:
            next_retry = max(0, self._backoff_ms - in_state)
        counters = dict(self.counters)
        counters["failures_by_reason"] = list(self.counters["failures_by_reason"])
        return {
            "state": self._state, "time_in_state_ms": in_state,
            "has_failure": self._has_failure, "last_reason": self._last_reason,
            "last_raw": self._last_raw,
            "failure_age_ms": now - self._failure_ms if self._has_failure else 0,
            "next_retry_ms": next_retry, "counters": counters, "ssid": self.ssid,
        }

    def info(self):
        """The link's address, RSSI and channel (None where unknown)."""
        return self.link.info()

    # ---- The state machine ----

    def _clock_at(self, tick):
        """The long clock at tick, in ms since the manager was created. Ticks wrap at a
        port-defined period and ticks_diff() is right only within half of it, so the clock
        takes in the ticks since the previous call: a state can last any time. poll() calls it
        at least every _FOLD_MS; it grows past the small-int range (2^30 on rp2 and ESP32)
        after 12 days, so the 50 ms path doesn't touch it."""
        self._clock_ms += self._ticks_diff(tick, self._tick)
        self._tick = tick
        return self._clock_ms

    def _transition(self, event_id, reason=NONE, raw=0, retry_ms=0):
        """Raise the event and enter the state it stands for, with the event's bookkeeping
        (the C core's mgr_account_locked()); the caller has already made the transition's
        call to the link. Leaving CONNECTED raises EVENT_DISCONNECTED first, with the same
        reason and raw."""
        from_state = self._state
        tick = self._now()
        now = self._clock_at(tick)
        self._state = _EVENT_STATES[event_id]
        self._state_tick = tick
        self._state_ms = now
        counters = self.counters
        if from_state == CONNECTED:
            counters["disconnects"] += 1
        if event_id == EVENT_JOINING:
            counters["join_attempts"] += 1
        elif event_id == EVENT_CONNECTED:
            # Connected: the backoff and the escalation start over
            self._backoff_n = 0
            self._restartable = 0
            counters["last_connect_ms"] = now
            if from_state == JOINING:
                counters["join_successes"] += 1
        elif event_id == EVENT_FAILED:
            # A failure: back off, and count it towards escalation when a restart can help
            self._backoff_ms = retry_ms
            if self._backoff_n < _BACKOFF_N_MAX:
                self._backoff_n += 1
            if reason in _RESTARTABLE:
                self._restartable += 1
            self._has_failure = True
            self._last_reason = reason
            self._last_raw = raw
            self._failure_ms = now
            counters["failures"] += 1
            counters["failures_by_reason"][reason] += 1
        elif event_id == EVENT_RADIO_RESTARTED:
            counters["radio_restarts"] += 1
            self._restartable = 0
        elif event_id == EVENT_STOPPED:
            # Stopped: the next start() begins with a fresh backoff and escalation count
            self._backoff_n = 0
            self._restartable = 0
        if self._event_cb is not None:
            if from_state == CONNECTED:
                # The edge first, then what happened
                self._event_cb(Event(EVENT_DISCONNECTED, reason, raw))
            self._event_cb(Event(event_id, reason, raw, retry_ms))

    def _backoff_delay(self):
        """nominal = min(max, base << n), drawn from nominal +/- jitter."""
        nominal = self.backoff_base_ms
        i = 0
        while i < self._backoff_n and nominal < self.backoff_max_ms:
            nominal = self.backoff_max_ms if nominal > self.backoff_max_ms // 2 else nominal * 2
            i += 1
        span = nominal * self.jitter_pct // 100
        return nominal - span + self._rand32() % (2 * span + 1)

    def _fail(self, reason, raw):
        """A failure: back off (_transition() records it). The caller has called leave()
        where the transition table says so."""
        self._transition(EVENT_FAILED, reason, raw, self._backoff_delay())

    def _begin_join(self):
        started = self.link.join(self.ssid, self._password)
        self._transition(EVENT_JOINING)
        if not started:
            self.link.leave()
            self._fail(DRIVER_ERROR, 0)

    @staticmethod
    def _failed_reason(reading, joining):
        reason = reading[1]
        if reason == NONE or not 0 <= reason < len(REASON_NAMES):
            return CONNECT_FAILED if joining else LINK_LOST
        if joining and reason == LINK_LOST:
            return CONNECT_FAILED  # no link existed yet
        return reason

    def _join_timeout_reason(self, reading):
        if reading[0] == LINK_NO_IP:
            return DHCP_TIMEOUT
        if reading[1] != NONE:
            return self._failed_reason(reading, True)  # a failure still showing
        return JOIN_TIMEOUT

    def _elapsed(self, tick):
        """Ms in the current state at tick (the timers: a timed state ends long before
        ticks_diff() runs out of range)."""
        return self._ticks_diff(tick, self._state_tick)

    def _step(self, tick):
        run = self._run_requested
        if not run and self._state != IDLE:
            self.link.leave()
            self._transition(EVENT_STOPPED)
        elif run and self._state == IDLE:
            self._transition(EVENT_STARTED)
        elif self._state == STARTING:
            self._step_starting(tick)
        elif self._state == JOINING:
            self._step_joining(tick)
        elif self._state == CONNECTED:
            self._step_connected()
        elif self._state == RECOVERING:
            self._step_recovering(tick)
        elif self._state == BACKOFF:
            self._step_backoff(tick)

    def _step_starting(self, tick):
        reading = self.link.read()
        if reading[0] != LINK_OFF:
            self._begin_join()
        elif self._elapsed(tick) >= self.start_timeout_ms:
            self._fail(DRIVER_ERROR, reading[2])

    def _step_joining(self, tick):
        reading = self.link.read()
        link = reading[0]
        if link == LINK_UP:
            self._transition(EVENT_CONNECTED)
        elif link == LINK_FAILED:
            self.link.leave()
            self._fail(self._failed_reason(reading, True), reading[2])
        elif self._elapsed(tick) >= self.join_timeout_ms:
            self.link.leave()
            self._fail(self._join_timeout_reason(reading), reading[2])
        elif link == LINK_OFF:
            self._fail(DRIVER_ERROR, reading[2])

    def _step_connected(self):
        reading = self.link.read()
        link = reading[0]
        if link == LINK_JOINING:
            self._transition(EVENT_LINK_INTERRUPTED, LINK_LOST)  # the driver rejoins by itself
        elif link == LINK_NO_IP:
            self._transition(EVENT_LINK_INTERRUPTED, IP_LOST)  # DHCP renews by itself
        elif link == LINK_DOWN:
            self.link.leave()
            self._fail(LINK_LOST, reading[2])
        elif link == LINK_FAILED:
            self.link.leave()
            self._fail(self._failed_reason(reading, False), reading[2])
        elif link == LINK_OFF:
            self._fail(DRIVER_ERROR, reading[2])

    def _step_recovering(self, tick):
        reading = self.link.read()
        link = reading[0]
        if link == LINK_DOWN:
            self.link.leave()
            self._fail(LINK_LOST, reading[2])
        elif link == LINK_FAILED:
            self.link.leave()
            self._fail(self._failed_reason(reading, False), reading[2])
        elif link == LINK_OFF:
            self._fail(DRIVER_ERROR, reading[2])
        elif link == LINK_UP:
            self._transition(EVENT_CONNECTED)
        elif self._elapsed(tick) >= self.recovery_timeout_ms:
            self.link.leave()
            self._fail(RECOVERY_TIMEOUT, reading[2])

    def _step_backoff(self, tick):
        if self._elapsed(tick) < self._backoff_ms:
            return
        if self.restart_after_failures and self._restartable >= self.restart_after_failures:
            self.link.radio_restart()
            self._transition(EVENT_RADIO_RESTARTED)
        elif self.link.read()[0] == LINK_OFF:
            self._transition(EVENT_INTERFACE_OFF)
        else:
            self._begin_join()

    def _next_wait(self, tick):
        """The poll period, or less when the state's timer ends sooner."""
        state = self._state
        if state == STARTING:
            timeout = self.start_timeout_ms
        elif state == JOINING:
            timeout = self.join_timeout_ms
        elif state == RECOVERING:
            timeout = self.recovery_timeout_ms
        elif state == BACKOFF:
            timeout = self._backoff_ms
        else:
            return self.poll_period_ms
        return max(0, min(self.poll_period_ms, timeout - self._elapsed(tick)))


_HINTS = {
    AUTH_FAILED: "check the password (a weak signal can cause this too)",
    AP_NOT_FOUND: "check that the access point is on and in range",
    CONNECT_FAILED: "check the password and the access point",
    JOIN_TIMEOUT: "check the password, the access point and the signal",
}


def reason_hint(reason):
    """What to check after a failure that needs the user, or None (as the C
    wifi_conn_mgr_reason_hint())."""
    return _HINTS.get(reason)


def status_lines(wifi):
    """The status as text lines, the same as the C wifi_conn_mgr_status_lines(): for a
    console, a log or a CLI command. The password is never part of the text."""
    st = wifi.status()
    info = wifi.info()
    counters = st["counters"]
    lines = ["State       : %s for %d s" % (STATE_NAMES[st["state"]],
                                             st["time_in_state_ms"] // 1000),
             "SSID        : %s" % st["ssid"],
             "IP          : %s" % (info["ip"] or "none")]
    if info["rssi"] is not None:
        lines.append("RSSI        : %d dBm" % info["rssi"])
    if info["channel"] is not None:
        lines.append("Channel     : %d" % info["channel"])
    if st["has_failure"]:
        lines.append("Last failure: %s (code %d), %d s ago" % (
            REASON_NAMES[st["last_reason"]], st["last_raw"], st["failure_age_ms"] // 1000))
        hint = reason_hint(st["last_reason"])
        if hint is not None:
            lines.append("Hint        : " + hint)
    else:
        lines.append("Last failure: none")
    lines.append("Joins       : %d attempts, %d connected, %d failures" % (
        counters["join_attempts"], counters["join_successes"], counters["failures"]))
    lines.append("Disconnects : %d" % counters["disconnects"])
    lines.append("Restarts    : %d radio restarts" % counters["radio_restarts"])
    if st["state"] == BACKOFF:
        retry = st["next_retry_ms"]
        lines.append("Next retry  : in %d.%d s" % (retry // 1000, (retry % 1000) // 100))
    return lines
