"""
WiFi connection manager for MicroPython: the twin of the C library in this repository
(src/), for the cyw43 (Pico W, Pico 2 W) and ESP32 drivers.

One state machine owns the station's connection: it joins, backs off with jitter after a
failure, waits for the driver's own recovery, and restarts the radio after repeated failures
that a restart can help with. It never resets the board. The states, the transition table,
the reasons, the backoff, the escalation, the networks, the traffic check, the counters and
the status lines are the C library's; SCENARIOS.md lists the behaviour both implement, and
the tests name its rows.

    wlan = network.WLAN(network.STA_IF)
    wlan.active(True)                        # the boot bring-up, before link_for()
    wifi = OWLink(link_for(wlan), SSID, PASSWORD)  # or networks=[(ssid, password), ...]
    wifi.start()
    while True:
        wait_ms = wifi.poll()                # limits its own rate: call it on every pass
        ...                                  # wait at most wait_ms before the next call

With asyncio, asyncio.create_task(run(wifi)) polls instead. set_network() / set_networks()
change the network while it runs; report_no_traffic() / report_traffic_ok() pass on the
application's own traffic check. MicroPython has no lock: call them from the task that
polls. MicroPython 1.24 or later is recommended (see README.md).

A link adapts the board's WLAN: Cyw43Link (rp2: Pico W, Pico 2 W), Esp32Link (ESP32), and
HostLink for a port without WiFi (unix: the host's network, always up).
"""

import os
import sys
import time

# States
IDLE, STARTING, JOINING, CONNECTED, RECOVERING, BACKOFF, SCANNING = range(7)
STATE_NAMES = ("IDLE", "STARTING", "JOINING", "CONNECTED", "RECOVERING", "BACKOFF",
               "SCANNING")

# Reasons, kept apart from the state
(NONE, AUTH_FAILED, AP_NOT_FOUND, ASSOC_FAILED, CONNECT_FAILED, DHCP_TIMEOUT, JOIN_TIMEOUT,
 LINK_LOST, IP_LOST, RECOVERY_TIMEOUT, DRIVER_ERROR, NO_TRAFFIC) = range(12)
REASON_NAMES = ("NONE", "AUTH_FAILED", "AP_NOT_FOUND", "ASSOC_FAILED", "CONNECT_FAILED",
                "DHCP_TIMEOUT", "JOIN_TIMEOUT", "LINK_LOST", "IP_LOST", "RECOVERY_TIMEOUT",
                "DRIVER_ERROR", "NO_TRAFFIC")

# A link's reading: (link, reason, raw code)
# LINK_LEAVING: the link's leave() of an association hasn't finished (its disassociation not
# yet handled): the manager holds the next join, without blocking, up to leave_timeout_ms
LINK_OFF, LINK_DOWN, LINK_JOINING, LINK_NO_IP, LINK_UP, LINK_FAILED, LINK_LEAVING = range(7)

# Events: what happened, one per transition, each implying the state it enters; leaving
# CONNECTED also raises EVENT_DISCONNECTED first
(EVENT_STARTED, EVENT_JOINING, EVENT_CONNECTED, EVENT_LINK_INTERRUPTED, EVENT_FAILED,
 EVENT_RADIO_RESTARTED, EVENT_INTERFACE_OFF, EVENT_STOPPED, EVENT_DISCONNECTED,
 EVENT_NETWORK_CHANGED, EVENT_SCANNING) = range(11)
EVENT_NAMES = ("STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED", "FAILED",
               "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED",
               "NETWORK_CHANGED", "SCANNING")
# The state each event enters (EVENT_DISCONNECTED enters none)
_EVENT_STATES = (STARTING, JOINING, CONNECTED, RECOVERING, BACKOFF, STARTING, STARTING, IDLE,
                 None, STARTING, SCANNING)

# How the next network is chosen (select=): list order (the default); a scan first, then the
# networks seen strongest first, or in list order; the unseen ones (hidden too) after them
SELECT_ORDER, SELECT_STRONGEST, SELECT_SEEN = range(3)

# A link's scan_poll(): running, done (its results count) or failed
SCAN_RUNNING, SCAN_DONE, SCAN_FAILED = range(3)

# A round's scan: none yet, done (its results count) or of no use (list order)
_ROUND_SCAN_NONE, _ROUND_SCAN_DONE, _ROUND_SCAN_UNUSED = range(3)

# The most scan results read for one choice (a link's buffer holds far fewer)
_SELECT_ENTRIES_MAX = 64


class Event:
    """An event, as the callback gets it. The fields that don't apply to its id are NONE / 0.

    - id: EVENT_STARTED (start() carried out: STARTING, waiting for the interface),
      EVENT_JOINING (a join attempt started), EVENT_CONNECTED (joined with an address),
      EVENT_LINK_INTERRUPTED (the link or the address went; the driver recovers by itself),
      EVENT_FAILED (a failure: BACKOFF until retry_ms has passed), EVENT_RADIO_RESTARTED
      (repeated failures restarted the radio), EVENT_INTERFACE_OFF (the backoff ended with the
      interface off), EVENT_STOPPED (stop() carried out), EVENT_DISCONNECTED (left
      CONNECTED: raised just before the event of the transition that left it),
      EVENT_NETWORK_CHANGED (set_network() / set_networks() carried out while running:
      STARTING, on the new list) or EVENT_SCANNING (a scan before choosing the network)
    - reason: FAILED: the failure; LINK_INTERRUPTED: LINK_LOST (the driver rejoins) or
      IP_LOST (DHCP renews); DISCONNECTED: the reason of the event that follows
    - raw: FAILED (and the DISCONNECTED before it): the platform's own code
    - retry_ms: FAILED: time until the next attempt
    - connection: CONNECTED: the connection's number, for report_no_traffic() and
      report_traffic_ok(); every entry to CONNECTED gets a new one
    - ssid: the network the event concerns: STARTED and NETWORK_CHANGED the list's first,
      JOINING the one joined; every other event the network the manager was on when the
      transition began (FAILED the one that failed, STOPPED and a DISCONNECTED the one it
      left)
    """

    def __init__(self, event_id, reason=NONE, raw=0, retry_ms=0, connection=0, ssid=None):
        self.id = event_id
        self.reason = reason
        self.raw = raw
        self.retry_ms = retry_ms
        self.connection = connection
        self.ssid = ssid


# Failures a radio restart can help with; the others never escalate
_RESTARTABLE = (JOIN_TIMEOUT, ASSOC_FAILED, DHCP_TIMEOUT, RECOVERY_TIMEOUT, DRIVER_ERROR,
                NO_TRAFFIC)

# The application's traffic reports (report_no_traffic(), report_traffic_ok())
_TRAFFIC_NO_TRAFFIC = 1
_TRAFFIC_OK = 2

# The connection numbers wrap here, as the C core's uint32_t, skipping 0 (none)
_CONNECTION_MAX = 0xFFFFFFFF

# The backoff exponent stops growing here (the delay reaches the maximum long before)
_BACKOFF_N_MAX = 31

# The longest period, timeout and backoff maximum. The clocks add up ticks_diff() readings
# taken at least once per poll period, each right only within half a ticks period (2^29 ms
# on rp2 and ESP32), with room left for a late poll. And the ms in a timed state (at most a
# backoff with +100 % jitter plus the leave wait, 3 * 2^28) stay a small int (below 2^30),
# so a poll allocates nothing.
_MAX_TIMER_MS = 1 << 28

# The longest SSID and password, in UTF-8 bytes (as the C OWLINK_SSID_MAX_LEN and
# OWLINK_PASSWORD_MAX_LEN): a driver copies them into fixed fields
_SSID_MAX_LEN = 32
_PASSWORD_MAX_LEN = 64

# The most networks a list can hold (the C core counts them in a uint8_t)
_NETWORKS_MAX = 255

# The clocks (the long clock, the ms in the state) take in the ticks at least this often, so
# a ticks_diff() over the ticks since is always in range
_FOLD_MS = 3600000

# What the ESP32 driver raises when it refuses a call: OSError for the codes MicroPython
# names, RuntimeError for the rest, ESP_FAIL among them (network_common.c)
_ESP32_ERRORS = (OSError, RuntimeError)

# The methods a link provides, and the optional scan (all three or none): scan_start() ->
# bool, scan_poll() -> SCAN_*, scan_entry(i) -> a dict (ssid, bssid, rssi_dbm, channel, open)
# or None past the last. None of the board links has it: wlan.scan() blocks
_LINK_METHODS = ("join", "leave", "read", "radio_restart", "info")
_SCAN_METHODS = ("scan_start", "scan_poll", "scan_entry")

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
_CYW43_NO_IP = 2
_CYW43_UP = 3
_CYW43_ASSOCIATED = (_CYW43_NO_IP, _CYW43_UP)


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
    if code == _CYW43_NO_IP:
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


def _check_credentials(ssid, password):
    """Raise ValueError unless the SSID is a str of 1 to 32 bytes (UTF-8) and the password is
    None (an open network, the spelling every port understands) or a str of at most 64 bytes,
    as the C owlink_init() checks. Neither may hold a NUL, which a C string can't."""
    if (not isinstance(ssid, str) or not 0 < len(ssid.encode()) <= _SSID_MAX_LEN or
            "\x00" in ssid):
        raise ValueError("the SSID must be a str of 1 to 32 bytes, without NUL")
    if password is not None and (not isinstance(password, str) or
                                 len(password.encode()) > _PASSWORD_MAX_LEN or
                                 "\x00" in password):
        raise ValueError("the password must be None or a str of at most 64 bytes, without NUL")


def _freeze_networks(networks):
    """A list of 1 to 255 (ssid, password) pairs, validated, as a tuple of tuples: later
    changes to the caller's list (or its entries) don't reach the manager."""
    try:
        entries = tuple(networks)
    except TypeError:
        raise ValueError("networks must be a list of (ssid, password) pairs")
    if not 0 < len(entries) <= _NETWORKS_MAX:
        raise ValueError("a list of 1 to 255 networks")
    frozen = []
    for entry in entries:
        if not isinstance(entry, (tuple, list)) or len(entry) != 2:
            raise ValueError("each network must be an (ssid, password) pair")
        _check_credentials(entry[0], entry[1])
        frozen.append((entry[0], entry[1]))
    return tuple(frozen)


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
    address itself. The chip's own rejoin after a drop shows as 1 or 2 (RECOVERING).

    A leave() of an association owes a disassociation event, which resets the driver's join
    state: had it come after the next connect(), it would end that join. So until status()
    shows the old link gone, read() returns LINK_LEAVING and the manager holds the next join
    (no waiting here: the manager polls, on its own clock).

    An explicit join only counts an association once the old link has been seen down,
    including when the SSID stays the same. Before that, it reads JOINING.
    lwIP keeps the address across a link-down and asks DHCP for it again at each link-up.
    So 3 counts as UP only if DHCP is off or has bound the address, after every join and
    rejoin; ipconfig() shows the DHCP state (MicroPython 1.24 or later; before it, 3 counts
    at once). Until then it reads NO_IP."""

    def __init__(self, wlan):
        self._wlan = wlan
        self._armed = False          # a join of ours, until UP
        self._await_new_link = False  # previous association still visible at our join
        self._leave_pending = False  # leave() of an association: its disassociation to come

    def join(self, ssid, password):
        self._leave_pending = False  # the join supersedes a leave still pending
        old_link_up = self._wlan.status() in _CYW43_ASSOCIATED
        try:
            self._wlan.connect(ssid, password)
        except OSError:
            self._armed = False
            return False
        self._armed = True
        self._await_new_link = old_link_up and self._wlan.status() in _CYW43_ASSOCIATED
        return True

    def leave(self):
        self._armed = False
        # Leaving an association (the link up: 2 or 3): its disassociation event will come
        self._leave_pending = self._leave_pending or self._wlan.status() in _CYW43_ASSOCIATED
        self._wlan.disconnect()

    def _dhcp_off_or_bound(self):
        """True unless ipconfig() shows DHCP running without a bound address (and True when
        there is no ipconfig(): MicroPython before 1.24)."""
        ipconfig = getattr(self._wlan, "ipconfig", None)
        if ipconfig is None:
            return True
        try:
            return not ipconfig("dhcp4") or bool(ipconfig("has_dhcp4"))
        except (OSError, ValueError, TypeError):
            return True

    def _counts_up(self):
        """Whether 3 counts as UP (changes nothing, for info())."""
        return not self._await_new_link and self._dhcp_off_or_bound()

    def read(self):
        if not self._wlan.active():
            return LINK_OFF, NONE, 0
        code = self._wlan.status()
        if self._leave_pending:
            if code == 1 or code in _CYW43_ASSOCIATED:
                # The left association's state: its disassociation isn't handled yet
                return LINK_LEAVING, NONE, code
            self._leave_pending = False
        if self._await_new_link:
            if code in _CYW43_ASSOCIATED:
                return LINK_JOINING, NONE, code  # the old link is still visible
            self._await_new_link = False
        if code == _CYW43_UP:
            if not self._counts_up():
                # The address held from before, until DHCP confirms it: NO_IP, still armed
                return LINK_NO_IP, NONE, code
            # The address counts: DHCP has bound it (or DHCP is off)
            self._armed = False
        link, reason = map_cyw43(code, self._armed)
        return link, reason, code

    def radio_restart(self):
        # deinit() powers the chip off (cyw43_deinit()); active(True) powers it up and loads
        # its firmware. active(False) is not enough: for the station it only leaves.
        self._armed = False
        self._leave_pending = False  # the driver is reset: no event of the old association
        self._await_new_link = False
        self._wlan.deinit()
        self._wlan.active(True)

    def info(self):
        return _ip_info(self._wlan, self._wlan.status() == _CYW43_UP and
                        not self._leave_pending and self._counts_up())


class Esp32Link:
    """ESP32. Create it after wlan.active(True): it sets reconnects=0 (config() reads the
    driver's configuration first), which MicroPython stores as 1 and which stops its own
    reconnects; the default retries forever. The value survives active(False/True).

    After leave(), STAT_GOT_IP is the previous association's until the status shows anything
    else (it clears only on the disconnect event): until then read() returns LINK_LEAVING, and
    the manager holds the next join (no waiting here). After a join that came first (the
    manager's leave_timeout_ms ran out), GOT_IP reads JOINING until something else is seen.

    MicroPython clears the latest disconnect reason only on GOT_IP. From 1.22 on, status()
    shows 201, 202 and (from 1.23) 210-212 even after connect(), and 8 as STAT_IDLE (1.20 and
    1.21 show STAT_CONNECTING): a code that showed before connect() and still shows after it
    is the previous attempt's. It reads as no news, never as this attempt's result, until the
    status changes; a join with no answer then ends in JOIN_TIMEOUT, which escalates. The same
    failure again can't be told from it, and ends so too."""

    def __init__(self, wlan):
        self._wlan = wlan
        self._stale = None  # the previous attempt's code, still showing after connect()
        # After leave(): STAT_GOT_IP is still the previous association's until the status
        # shows anything else (it clears only on the disconnect event)
        self._await_down = False
        self._leaving = False  # leave() done, no join since: GOT_IP is LINK_LEAVING
        wlan.config(reconnects=0)

    def join(self, ssid, password):
        self._leaving = False  # the join supersedes a leave still pending
        before = self._wlan.status()
        try:
            self._wlan.connect(ssid, password)
        except _ESP32_ERRORS:
            return False
        status = self._wlan.status()
        # A code that changed during connect() is a new disconnect: this attempt's
        self._stale = status if _is_esp_reason(status) and status == before else None
        if status != _STAT_GOT_IP:
            self._await_down = False  # the previous association is already gone
        return True

    def leave(self):
        self._await_down = True
        self._leaving = True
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
        if status != self._stale:
            self._stale = None  # the status moved on: what shows from here is this attempt's
        if status == _STAT_GOT_IP:
            if self._await_down:
                # Still the previous association's (our leave()'s event hasn't come)
                return (LINK_LEAVING if self._leaving else LINK_JOINING), NONE, status
            # STAT_GOT_IP is set on GOT_IP and cleared only on a disconnect: after a lease
            # expires while associated it would stay. The address is read live.
            return (LINK_UP if _has_address(wlan) else LINK_NO_IP), NONE, status
        self._await_down = False
        self._leaving = False
        if status == self._stale:
            # The previous attempt's code: no news, and never this attempt's result
            return (LINK_NO_IP if self._associated() else LINK_JOINING), NONE, status
        if _is_esp_reason(status):
            link, reason = map_esp_reason(status)
            return link, reason, status
        if self._associated():
            return LINK_NO_IP, NONE, status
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
                        not self._await_down and _has_address(self._wlan))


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


class OWLink:
    """The manager (README.md describes the transition table this class implements row by
    row). now_ms, ticks_diff and rand32 can be injected, for the
    tests: now_ms returns ticks that wrap at a port-defined period, and ticks_diff is the
    difference that goes with them.

    The period, timeouts and backoff_max_ms are at most 2^28 ms (3.1 days). The timers and
    the time in state count the ms in the current state, the failure age the long clock;
    poll() keeps both up to date, so a state can last any time."""

    def __init__(self, link, ssid=None, password=None, poll_period_ms=50, start_timeout_ms=5000,
                 join_timeout_ms=20000, recovery_timeout_ms=20000, backoff_base_ms=1000,
                 backoff_max_ms=30000, jitter_pct=50, restart_after_failures=5,
                 now_ms=None, ticks_diff=None, rand32=None, networks=None,
                 leave_timeout_ms=300, select=SELECT_ORDER, prefer_last=False,
                 scan_timeout_ms=10000):
        if networks is None:
            _check_credentials(ssid, password)
            networks = ((ssid, password),)
        elif ssid is not None or password is not None:
            raise ValueError("give either ssid (and password) or networks")
        else:
            networks = _freeze_networks(networks)
        for name in _LINK_METHODS:
            if not hasattr(link, name):
                raise ValueError("the link has no " + name + "()")
        scan_methods = sum(1 for name in _SCAN_METHODS if getattr(link, name, None) is not None)
        if scan_methods not in (0, len(_SCAN_METHODS)):
            raise ValueError("the link has part of scan_start() / scan_poll() / scan_entry()")
        if select not in (SELECT_ORDER, SELECT_STRONGEST, SELECT_SEEN):
            raise ValueError("select is SELECT_ORDER, SELECT_STRONGEST or SELECT_SEEN")
        if select != SELECT_ORDER and not 0 < scan_timeout_ms <= _MAX_TIMER_MS:
            raise ValueError("scan_timeout_ms from 1 to 2^28 ms with a policy that scans")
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
        if not 0 <= leave_timeout_ms <= _MAX_TIMER_MS:
            raise ValueError("leave_timeout_ms from 0 (no wait) to 2^28 ms")
        self.link = link
        self._networks = networks       # (ssid, password) pairs, validated and frozen
        self._network_index = 0         # the network in use or tried next
        self._failure_network = None    # the latest failure's network, in this list
        self._pending_networks = None   # a change of networks not yet carried out
        self.poll_period_ms = poll_period_ms
        self.start_timeout_ms = start_timeout_ms
        self.join_timeout_ms = join_timeout_ms
        self.recovery_timeout_ms = recovery_timeout_ms
        self.backoff_base_ms = backoff_base_ms
        self.backoff_max_ms = backoff_max_ms
        self.jitter_pct = jitter_pct
        self.restart_after_failures = restart_after_failures
        self.leave_timeout_ms = leave_timeout_ms
        self.select = select
        self.prefer_last = prefer_last
        self.scan_timeout_ms = scan_timeout_ms
        self._can_scan = scan_methods != 0
        # The choice of network with a policy or prefer_last (the C owlink_select.c): rounds
        # that try each network at most once
        self._tried = bytearray((_NETWORKS_MAX + 7) // 8)  # the networks tried in this round
        self._round_scan = _ROUND_SCAN_NONE
        self._plain_retry = False   # the next join retries _network_index
        self._order_next = 0        # list order's next network
        self._last_connected = None  # the network that last connected (forgotten on a change)
        self._join_index = 0        # the network the latest join started on
        self._now = now_ms or time.ticks_ms
        self._ticks_diff = ticks_diff or time.ticks_diff
        self._rand32 = rand32 or _urandom32
        self._event_cb = None
        self._run_requested = False
        self._tick = self._now()  # the ticks taken into _clock_ms so far
        self._clock_ms = 0        # the long clock: ms since the manager was created
        self._state = IDLE
        self._in_state_ms = 0     # ms in the current state, up to the ticks in _tick
        self._polled = False
        self._wake = False   # wake(): the next poll runs at once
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
        self._connection = 0          # the latest entry to CONNECTED's number (0: none yet)
        self._traffic_report = None   # the application's latest traffic report
        self._traffic_report_on = 0   # the connection that report is about
        self._traffic_unproven = False  # since a NO_TRAFFIC failure, until traffic is OK

    # ---- API ----

    @property
    def ssid(self):
        """The network in use, or tried next (with a choosing policy, the latest tried until
        the next join chooses). Read-only."""
        return self._networks[self._network_index][0]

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

    def set_network(self, ssid, password=None):
        """Change the network: recorded, and carried out by the next due poll(), in the
        transition it makes (a request made after that, also from that transition's
        callbacks, waits for the next due poll). The last request wins. Running: leave(),
        DISCONNECTED when it was connected, then NETWORK_CHANGED and STARTING, joining the new
        network; the backoff and the escalation start over and the counters stay. A pending
        stop() is carried out first (STOPPED), a pending start() from IDLE second (STARTED, on
        the new network); in IDLE without a start the change is made with no event. Raises
        ValueError for an invalid network (an earlier pending request then stays); returns
        True. Call it from the task that polls (MicroPython has no lock)."""
        _check_credentials(ssid, password)
        self._pending_networks = ((ssid, password),)
        return True

    def set_networks(self, networks):
        """Change the list of networks: (ssid, password) pairs, as the constructor's networks;
        otherwise as set_network(). The list is copied: later changes to it don't count."""
        self._pending_networks = _freeze_networks(networks)
        return True

    def wake(self):
        """Something changed: the next poll() runs the state machine at once instead of
        returning the remaining wait (as the C owlink_wake())."""
        self._wake = True

    def poll(self):
        """Run the state machine; return the ms until it next needs to run (at most
        poll_period_ms). A call before that only reads the clock, unless wake() came first.
        Never waits."""
        woken = self._wake
        self._wake = False
        tick = self._now()
        if self._polled and not woken:
            elapsed = self._ticks_diff(tick, self._poll_tick)
            if elapsed < self._wait_ms:
                return self._wait_ms - elapsed
        if self._ticks_diff(tick, self._tick) >= _FOLD_MS:
            self._clock_at(tick)
        join_deferred = self._step(tick)
        tick = self._now()  # a link call may have taken a while
        wait = self._next_wait(tick, join_deferred)
        self._polled = True
        self._poll_tick = tick
        self._wait_ms = wait
        return wait

    def get_scan_entry(self, index):
        """Result index of the link's latest (or current) scan: a dict with ssid, bssid,
        rssi_dbm, channel and open; None past the last, or when the link can't scan."""
        if not self._can_scan:
            return None
        return self.link.scan_entry(index)

    def is_connected(self):
        return self._state == CONNECTED

    def report_no_traffic(self, connection):
        """The application's own check (a probe of the gateway or a LAN host) saw no traffic
        on this connection: the CONNECTED event's number, or status()["connection"] taken when
        the probe started (0 outside CONNECTED). Recorded only while CONNECTED with that
        connection current; True means recorded (queued for the next due poll), not carried out
        yet. A probe that spanned a reconnect changes nothing (False): probe again with the new
        number. The numbers keep counting across stop() and changes of networks. The next
        due poll() leaves, raises DISCONNECTED and FAILED with NO_TRAFFIC, then backs off and
        rejoins; NO_TRAFFIC counts towards a radio restart, and a connection made after it
        doesn't reset that count until report_traffic_ok(). The last report wins. Call it from the task that polls (MicroPython has no lock)."""
        return self._report_traffic(connection, _TRAFFIC_NO_TRAFFIC)

    def report_traffic_ok(self, connection):
        """The application's check passed on this connection: after a NO_TRAFFIC failure the
        escalation count starts over. Report it whenever a probe passes after a failed one;
        the same rules as report_no_traffic()."""
        return self._report_traffic(connection, _TRAFFIC_OK)

    def _report_traffic(self, connection, kind):
        if self._state != CONNECTED or connection != self._connection:
            return False
        self._traffic_report = kind
        self._traffic_report_on = connection
        return True

    def _take_traffic_report(self, kind):
        """True when the report is of kind and about the current connection (then taken)."""
        if self._traffic_report == kind and self._traffic_report_on == self._connection:
            self._traffic_report = None
            return True
        return False

    def state(self):
        return self._state

    def status(self):
        """State, time in state, last failure (reason, raw code, age), counters, next retry."""
        now = self._clock_at(self._now())
        in_state = self._in_state_ms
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
            "network": self._network_index, "network_count": len(self._networks),
            "failure_ssid": ("" if self._failure_network is None
                             else self._networks[self._failure_network][0]),
            "network_change_pending": self._pending_networks is not None,
            "connection": self._connection if self._state == CONNECTED else 0,
        }

    def info(self):
        """The link's address, RSSI and channel (None where unknown)."""
        return self.link.info()

    # ---- The state machine ----

    def _clock_at(self, tick):
        """The long clock at tick, in ms since the manager was created; the ms in the state
        advance with it. Ticks wrap at a port-defined period and ticks_diff() is right only
        within half of it, so both take in the ticks since the previous call: a state can
        last any time. poll() calls it at least every _FOLD_MS, and each transition once."""
        step = self._ticks_diff(tick, self._tick)
        self._clock_ms += step
        self._in_state_ms += step
        self._tick = tick
        return self._clock_ms

    def _transition(self, event_id, reason=NONE, raw=0, retry_ms=0):
        """Raise the event and enter the state it stands for, with the event's bookkeeping
        (the C core's owlink_account_locked()); the caller has already made the transition's
        call to the link. Leaving CONNECTED raises EVENT_DISCONNECTED first, with the same
        reason and raw."""
        from_state = self._state
        tick = self._now()
        now = self._clock_at(tick)
        ssid_before = self.ssid  # the network the manager was on (the events name it)
        self._state = _EVENT_STATES[event_id]
        self._in_state_ms = 0
        counters = self.counters
        if from_state == CONNECTED:
            counters["disconnects"] += 1
        if event_id == EVENT_JOINING:
            # The network the join started on (the same one in list order), tried in this
            # round; a plain retry is used up
            counters["join_attempts"] += 1
            self._network_index = self._join_index
            self._mark(self._join_index)
            self._plain_retry = False
        elif event_id == EVENT_CONNECTED:
            # Connected: the backoff starts over, and so does the escalation, unless this
            # connection follows a NO_TRAFFIC failure (a hung driver "connects" on every
            # rejoin: only report_traffic_ok() proves it). A new number for the reports.
            self._backoff_n = 0
            if not self._traffic_unproven:
                self._restartable = 0
            self._connection = 1 if self._connection >= _CONNECTION_MAX else self._connection + 1
            self._new_round()  # a new round, this network tried in it
            self._mark(self._network_index)
            self._last_connected = self._network_index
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
            if reason == NO_TRAFFIC:
                self._traffic_unproven = True
            self._has_failure = True
            self._last_reason = reason
            self._last_raw = raw
            self._failure_ms = now
            counters["failures"] += 1
            counters["failures_by_reason"][reason] += 1
            self._failure_network = self._network_index
            moves = from_state == JOINING or reason == NO_TRAFFIC
            if self._rounds():
                # In rounds the next join chooses: list order would go on from _order_next,
                # and a failure after a connection (not NO_TRAFFIC) retries this network
                index = self._network_index
                self._order_next = (index + 1) % len(self._networks) if moves else index
                self._plain_retry = (from_state in (CONNECTED, RECOVERING) and
                                     reason != NO_TRAFFIC)
            elif moves:
                # A join that didn't connect, or a network that carries no traffic: the next
                # one. A failure after a connection otherwise retries the same network first.
                self._network_index = (self._network_index + 1) % len(self._networks)
        elif event_id == EVENT_RADIO_RESTARTED:
            counters["radio_restarts"] += 1
            self._restartable = 0
            self._new_round()
        elif event_id == EVENT_INTERFACE_OFF:
            self._new_round()
        elif event_id == EVENT_STOPPED:
            # Stopped: the next start() begins with a fresh backoff and escalation count
            self._backoff_n = 0
            self._restartable = 0
            self._traffic_unproven = False
            self._network_index = 0  # the next start() begins with the first network
            self._order_next = 0
            self._swap_networks()    # of a pending change of networks, carried out now
        elif event_id == EVENT_STARTED:
            self._new_round()
            self._swap_networks()  # a pending change: it starts on the new list
        elif event_id == EVENT_NETWORK_CHANGED:
            # A new list: the backoff and the escalation start over; the counters stay
            self._backoff_n = 0
            self._restartable = 0
            self._traffic_unproven = False
            self._new_round()
            self._swap_networks()
        # Read once, as the C core does: a callback that unsets itself during DISCONNECTED
        # still gets the rest of this transition's events, and none after
        cb = self._event_cb
        if cb is not None:
            if from_state == CONNECTED:
                # The edge first, then what happened
                cb(Event(EVENT_DISCONNECTED, reason, raw, ssid=ssid_before))
            cb(Event(event_id, reason, raw, retry_ms,
                     self._connection if event_id == EVENT_CONNECTED else 0,
                     self.ssid if event_id in (EVENT_STARTED, EVENT_NETWORK_CHANGED,
                                               EVENT_JOINING)
                     else ssid_before))

    def _swap_networks(self):
        """Carry out a pending change of networks: the latest request becomes the list, from
        its first network, and the failure's network is unknown in it."""
        if self._pending_networks is not None:
            self._networks = self._pending_networks
            self._network_index = 0
            self._order_next = 0
            self._failure_network = None
            self._last_connected = None
            self._new_round()
            self._pending_networks = None

    # ---- The choice of network (the C owlink_select.c) ----

    def _rounds(self):
        """Joins go in rounds: a policy other than SELECT_ORDER, or prefer_last."""
        return self.select != SELECT_ORDER or self.prefer_last

    def _new_round(self):
        for i in range(len(self._tried)):
            self._tried[i] = 0
        self._round_scan = _ROUND_SCAN_NONE
        self._plain_retry = False

    def _mark(self, index):
        self._tried[index >> 3] |= 1 << (index & 7)

    def _is_tried(self, index):
        return (self._tried[index >> 3] >> (index & 7)) & 1 == 1

    def _untried_count(self):
        return sum(1 for i in range(len(self._networks)) if not self._is_tried(i))

    def _last_applies(self):
        last = self._last_connected
        return (self.prefer_last and last is not None and last < len(self._networks) and
                not self._is_tried(last))

    def _scan_policy(self):
        return self.select in (SELECT_STRONGEST, SELECT_SEEN)

    def _first_untried(self, start):
        """The first untried network at or after start, wrapping."""
        count = len(self._networks)
        index = start % count
        n = 0
        while n < count and self._is_tried(index):
            index = (index + 1) % count
            n += 1
        return index

    def _from_scan(self, by_signal):
        """Over the scan's results, each read once: among the untried networks seen, the
        strongest (ties: the earlier) or the earliest; none seen: the first untried."""
        best = None
        best_rssi = 0
        i = 0
        while i < _SELECT_ENTRIES_MAX:
            entry = self.link.scan_entry(i)
            if entry is None:
                break
            for n in range(len(self._networks)):
                if self._is_tried(n) or entry["ssid"] != self._networks[n][0]:
                    continue
                if best is None:
                    better = True
                elif by_signal:
                    better = (entry["rssi_dbm"] > best_rssi or
                              (entry["rssi_dbm"] == best_rssi and n < best))
                else:
                    better = n < best
                if better:
                    best = n
                    best_rssi = entry["rssi_dbm"]
            i += 1
        return self._first_untried(0) if best is None else best

    def _prepare_choice(self):
        """Before a choice: a new round when every network has been tried."""
        if self._rounds() and not self._plain_retry and self._untried_count() == 0:
            self._new_round()

    def _wants_scan(self):
        return (self._rounds() and not self._plain_retry and self._scan_policy() and
                self._can_scan and self._round_scan == _ROUND_SCAN_NONE and
                not self._last_applies() and self._untried_count() >= 2)

    def _next_network(self):
        if not self._rounds() or self._plain_retry:
            return self._network_index
        if self._last_applies():
            return self._last_connected
        if self._scan_policy() and self._round_scan == _ROUND_SCAN_DONE:
            return self._from_scan(self.select == SELECT_STRONGEST)
        return self._first_untried(self._order_next)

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

    def _join_or_scan(self):
        """A join is due: a scan first when the policy wants one and the link starts it
        (SCANNING), else the join of the network chosen now. A scan that couldn't start leaves
        the round in list order."""
        self._prepare_choice()
        if not self._wants_scan():
            self._begin_join()
        elif self.link.scan_start():
            self._transition(EVENT_SCANNING)
        else:
            self._round_scan = _ROUND_SCAN_UNUSED
            self._begin_join()

    def _begin_join(self):
        self._join_index = self._next_network()
        ssid, password = self._networks[self._join_index]
        started = self.link.join(ssid, password)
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
            return self._failed_reason(reading, True)  # met while the platform retries
        return JOIN_TIMEOUT

    def _elapsed(self, tick):
        """Ms in the current state at tick: those counted up to _tick, plus the ticks since.
        Right however long the state lasts (a backoff with +100 % jitter and a leave wait
        can pass half a ticks period), and in a timed state a small int: no allocation."""
        return self._in_state_ms + self._ticks_diff(tick, self._tick)

    def _step(self, tick):
        # The requests first, in this order: stop, start, a change of networks (carried out
        # in the transition's bookkeeping, or here in IDLE without a start, with no event)
        run = self._run_requested
        if not run and self._state == IDLE:
            self._swap_networks()
        if not run and self._state != IDLE:
            self.link.leave()
            self._transition(EVENT_STOPPED)
        elif run and self._state == IDLE:
            self._transition(EVENT_STARTED)
        elif self._pending_networks is not None and self._state != IDLE:
            self.link.leave()
            self._transition(EVENT_NETWORK_CHANGED)
        elif self._state == STARTING:
            return self._step_starting(tick)
        elif self._state == JOINING:
            self._step_joining(tick)
        elif self._state == CONNECTED:
            self._step_connected()
        elif self._state == RECOVERING:
            self._step_recovering(tick)
        elif self._state == BACKOFF:
            return self._step_backoff(tick)
        elif self._state == SCANNING:
            self._step_scanning(tick)
        return False

    def _join_waits(self, reading, since):
        """The link still leaves an association (LINK_LEAVING) and the join may wait for it:
        at most leave_timeout_ms since since (ms in the state when the join became due).
        Never a delay: the next due poll reads the link again."""
        return reading[0] == LINK_LEAVING and since < self.leave_timeout_ms

    @staticmethod
    def _leaving_is_down(reading):
        """LINK_LEAVING where no join is due (JOINING, CONNECTED, RECOVERING): DOWN."""
        if reading[0] == LINK_LEAVING:
            return (LINK_DOWN,) + tuple(reading[1:])
        return reading

    def _step_starting(self, tick):
        reading = self.link.read()
        if self._join_waits(reading, self._elapsed(tick)):
            return True  # the previous association is still leaving: join at a later poll
        elif reading[0] != LINK_OFF:
            self._join_or_scan()
        elif self._elapsed(tick) >= self.start_timeout_ms:
            self._fail(DRIVER_ERROR, reading[2])
        return False

    def _step_joining(self, tick):
        reading = self._leaving_is_down(self.link.read())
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
        reading = self._leaving_is_down(self.link.read())
        link = reading[0]
        # Traffic reported OK, right after the read (a report made during it counts) and
        # before the driver's rows: it proves this connection whatever the reading. After a
        # NO_TRAFFIC failure the escalation starts over.
        if self._take_traffic_report(_TRAFFIC_OK) and self._traffic_unproven:
            self._traffic_unproven = False
            self._restartable = 0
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
        elif self._take_traffic_report(_TRAFFIC_NO_TRAFFIC):
            # UP, but the application's check saw no traffic: rejoin
            self.link.leave()
            self._fail(NO_TRAFFIC, 0)

    def _step_recovering(self, tick):
        reading = self._leaving_is_down(self.link.read())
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
        elapsed = self._elapsed(tick)
        if elapsed < self._backoff_ms:
            return False
        if self.restart_after_failures and self._restartable >= self.restart_after_failures:
            self.link.radio_restart()
            self._transition(EVENT_RADIO_RESTARTED)
            return False
        reading = self.link.read()
        if reading[0] == LINK_OFF:
            self._transition(EVENT_INTERFACE_OFF)
        elif self._join_waits(reading, elapsed - self._backoff_ms):
            return True  # the previous association is still leaving: join at a later poll
        else:
            self._join_or_scan()
        return False

    def _step_scanning(self, tick):
        """A scan before the choice: the interface going off is a failure (no leave(): it is
        off), and the round stays unscanned so the next choice scans again. A scan that
        ended, failed or timed out leads to the join; only one that reported SCAN_DONE counts
        for this round's choices."""
        reading = self.link.read()
        if reading[0] == LINK_OFF:
            self._fail(DRIVER_ERROR, reading[2])
            return
        scan = self.link.scan_poll()
        if scan == SCAN_DONE:
            self._round_scan = _ROUND_SCAN_DONE
            self._begin_join()
        elif scan == SCAN_FAILED or self._elapsed(tick) >= self.scan_timeout_ms:
            self._round_scan = _ROUND_SCAN_UNUSED
            self._begin_join()

    def _next_wait(self, tick, join_deferred):
        """The poll period or next deadline, using the leave timeout if a join was deferred."""
        state = self._state
        if state == STARTING:
            timeout = self.leave_timeout_ms if join_deferred else self.start_timeout_ms
        elif state == JOINING:
            timeout = self.join_timeout_ms
        elif state == RECOVERING:
            timeout = self.recovery_timeout_ms
        elif state == SCANNING:
            timeout = self.scan_timeout_ms
        elif state == BACKOFF:
            timeout = self._backoff_ms
            if join_deferred:
                timeout += self.leave_timeout_ms
        else:
            return self.poll_period_ms
        return max(0, min(self.poll_period_ms, timeout - self._elapsed(tick)))


def _default_sleep(mod):
    """The sleep run() awaits, in milliseconds: mod.sleep_ms (MicroPython's asyncio), else
    mod.sleep in seconds (CPython's)."""
    sleep_ms = getattr(mod, "sleep_ms", None)
    if sleep_ms is not None:
        return sleep_ms

    def sleep_seconds(ms):
        return mod.sleep(ms / 1000)

    return sleep_seconds


async def run(wifi, sleep_ms=None):
    """Poll wifi for ever in an asyncio task, awaiting the time each poll() returns:

        wifi.start()
        asyncio.create_task(owlink.run(wifi))

    It is then the only poller of wifi. It doesn't call start() or stop(), and it can't
    interrupt a link call that blocks (a radio restart while the firmware loads). Cancelling
    the task stops the polling and leaves the link as it is. sleep_ms, an async function of
    milliseconds, is for the tests; by default asyncio's (or uasyncio's) own."""
    if sleep_ms is None:
        try:
            import asyncio
        except ImportError:
            import uasyncio as asyncio
        sleep_ms = _default_sleep(asyncio)
    while True:
        await sleep_ms(wifi.poll())


_HINTS = {
    AUTH_FAILED: "check the password (a weak signal can cause this too)",
    AP_NOT_FOUND: "check that the access point is on and in range",
    CONNECT_FAILED: "check the password and the access point",
    JOIN_TIMEOUT: "check the password, the access point and the signal",
    NO_TRAFFIC: "check the router, or the address the application checks",
}


def reason_hint(reason):
    """What to check after a failure that needs the user, or None (as the C
    owlink_reason_hint())."""
    return _HINTS.get(reason)


def status_lines(wifi):
    """The status as text lines, the same as the C owlink_status_lines(): for a
    console, a log or a CLI command. The password is never part of the text."""
    st = wifi.status()
    info = wifi.info()
    counters = st["counters"]
    several = st["network_count"] > 1
    lines = ["State       : %s for %d s" % (STATE_NAMES[st["state"]],
                                             st["time_in_state_ms"] // 1000)]
    if several:
        # The network in use or tried next, and its place in the list (from 1)
        lines.append("SSID        : %s (%d of %d)" % (st["ssid"], st["network"] + 1,
                                                       st["network_count"]))
    else:
        lines.append("SSID        : %s" % st["ssid"])
    lines.append("IP          : %s" % (info["ip"] or "none"))
    if info["rssi"] is not None:
        lines.append("RSSI        : %d dBm" % info["rssi"])
    if info["channel"] is not None:
        lines.append("Channel     : %d" % info["channel"])
    if st["has_failure"]:
        if several and st["failure_ssid"]:
            # With several networks, the one that failed: not always the one tried next
            lines.append("Last failure: %s (code %d) on %s, %d s ago" % (
                REASON_NAMES[st["last_reason"]], st["last_raw"], st["failure_ssid"],
                st["failure_age_ms"] // 1000))
        else:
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
