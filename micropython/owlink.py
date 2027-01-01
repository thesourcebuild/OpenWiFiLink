"""
WiFi connection manager for MicroPython: the twin of the C library in this repository
(src/), for the cyw43 (Pico W, Pico 2 W) and ESP32 drivers.

One state machine owns the station's connection: it joins, backs off with jitter after a
failure, waits for the driver's own recovery, and restarts the radio after repeated failures
that a restart can help with. It never resets the board. The states, the transition table,
the reasons, the backoff, the escalation, the networks, the traffic check, the health and
internet probes, the counters and the status lines are the C library's; SCENARIOS.md lists the behaviour both
implement, and the tests name its rows.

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
polls. MicroPython 1.25 or later on the Pico W (see README.md).

A link adapts the board's WLAN: Cyw43Link (rp2: Pico W, Pico 2 W), Esp32Link (ESP32), and
HostLink for a port without WiFi (unix: the host's network, always up).
"""

import os
import sys
import time

try:
    import select as _select  # not "select": the manager's keyword of that name
    import socket as _socket
except ImportError:
    _select = None
    _socket = None

# States
IDLE, STARTING, JOINING, CONNECTED, RECOVERING, BACKOFF, SCANNING = range(7)
STATE_NAMES = ("IDLE", "STARTING", "JOINING", "CONNECTED", "RECOVERING", "BACKOFF",
               "SCANNING")

# Reasons, kept apart from the state
# (ROAMING: a move to a stronger access point, never a failure)
(NONE, AUTH_FAILED, AP_NOT_FOUND, ASSOC_FAILED, CONNECT_FAILED, DHCP_TIMEOUT, JOIN_TIMEOUT,
 LINK_LOST, IP_LOST, RECOVERY_TIMEOUT, DRIVER_ERROR, NO_TRAFFIC, ROAMING) = range(13)
REASON_NAMES = ("NONE", "AUTH_FAILED", "AP_NOT_FOUND", "ASSOC_FAILED", "CONNECT_FAILED",
                "DHCP_TIMEOUT", "JOIN_TIMEOUT", "LINK_LOST", "IP_LOST", "RECOVERY_TIMEOUT",
                "DRIVER_ERROR", "NO_TRAFFIC", "ROAMING")

# A link's reading: (link, reason, raw code)
# LINK_LEAVING: the link's leave() of an association hasn't finished (its disassociation not
# yet handled): the manager holds the next join, without blocking, up to leave_timeout_ms
LINK_OFF, LINK_DOWN, LINK_JOINING, LINK_NO_IP, LINK_UP, LINK_FAILED, LINK_LEAVING = range(7)

# Events: what happened, one per transition, each implying the state it enters (the internet
# probe's EVENT_INTERNET_UP and _DOWN, raised in CONNECTED, enter none); leaving CONNECTED
# also raises EVENT_DISCONNECTED first
(EVENT_STARTED, EVENT_JOINING, EVENT_CONNECTED, EVENT_LINK_INTERRUPTED, EVENT_FAILED,
 EVENT_RADIO_RESTARTED, EVENT_INTERFACE_OFF, EVENT_STOPPED, EVENT_DISCONNECTED,
 EVENT_NETWORK_CHANGED, EVENT_SCANNING, EVENT_INTERNET_UP, EVENT_INTERNET_DOWN) = range(13)
EVENT_NAMES = ("STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED", "FAILED",
               "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED",
               "NETWORK_CHANGED", "SCANNING", "INTERNET_UP", "INTERNET_DOWN")
# The state each event enters (EVENT_DISCONNECTED and the notices enter none: never indexed
# for them)
_EVENT_STATES = (STARTING, JOINING, CONNECTED, RECOVERING, BACKOFF, STARTING, STARTING, IDLE,
                 None, STARTING, SCANNING, None, None)

# How the next network is chosen (select=): list order (the default); a scan first, then the
# networks seen strongest first, or in list order; the unseen ones (hidden too) after them
SELECT_ORDER, SELECT_STRONGEST, SELECT_SEEN = range(3)

# Where roaming may move (roam_scope=): another access point of the network in use (the
# default), or also another network of the list that isn't cooling
ROAM_SAME_SSID, ROAM_LIST = range(2)

# A link's scan_poll(): running, done (its results count) or failed
SCAN_RUNNING, SCAN_DONE, SCAN_FAILED = range(3)

# A link's probe_read(): no answer yet (also an abandoned probe), answered, or failed
PROBE_RUNNING, PROBE_OK, PROBE_FAILED = range(3)

# The internet probe's kind (inet_kind=): a DNS query for inet_host's address (the default),
# or an HTTP GET of inet_path from inet_host passing on inet_status
INET_DNS, INET_HTTP = range(2)
# What the internet probe says (status()["inet_state"]): unknown (not CONNECTED, or in this
# connection no pass and not yet inet_failures in a row), OK (a probe passed, and not
# inet_failures failed in a row since), down (inet_failures failed in a row, no pass since)
INTERNET_UNKNOWN, INTERNET_OK, INTERNET_DOWN = range(3)
# The internet probe's own codes: no answer, no address, a malformed response
INET_NO_ANSWER, INET_NO_ADDRESS, INET_BAD_RESPONSE = -1, -2, -3
# dns_answer_parse()'s outcome: not the response to our query (ignored), the response, or
# ours but malformed
DNS_FOREIGN, DNS_ANSWER, DNS_MALFORMED = range(3)

# A poll's health result (the C OWLINK_HEALTH_*): nothing new, an answer, the failure limit
_HEALTH_NONE, _HEALTH_OK, _HEALTH_LIMIT = range(3)
# A poll's internet result (the C OWLINK_INET_READ_*): nothing (or a failure below the limit),
# a pass, the limit with inet_rejoin
_INET_READ_NONE, _INET_READ_PASS, _INET_READ_LIMIT = range(3)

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
      STARTING, on the new list), EVENT_SCANNING (a scan before choosing the network), or
      EVENT_INTERNET_UP (the internet probe passed, the internet not known OK) and
      EVENT_INTERNET_DOWN (inet_failures probes failed in a row), raised in CONNECTED: the
      two enter no state
    - reason: FAILED: the failure; LINK_INTERRUPTED: LINK_LOST (the driver rejoins) or
      IP_LOST (DHCP renews); JOINING: ROAMING for a roam's join; DISCONNECTED: the reason of
      the event that follows
    - raw: FAILED (and the DISCONNECTED before it): the platform's own code; INTERNET_UP and
      _DOWN: the probe's code (README.md, Checking the internet)
    - retry_ms: FAILED: time until the next attempt
    - connection: CONNECTED: the connection's number, for report_no_traffic() and
      report_traffic_ok(); every entry to CONNECTED gets a new one; INTERNET_UP and _DOWN:
      the current one
    - ssid: the network the event concerns: STARTED and NETWORK_CHANGED the list's first,
      JOINING the one joined; every other event the network the manager was on when the
      transition began (FAILED the one that failed, STOPPED and a DISCONNECTED the one it
      left)
    - bssid: JOINING: the access point the join targets (6 bytes), when it targets one
    - number: the event's running number, from 1 (counters["events"]; wraps at 2^32)
    """

    def __init__(self, event_id, reason=NONE, raw=0, retry_ms=0, connection=0, ssid=None,
                 bssid=None, number=0):
        self.id = event_id
        self.reason = reason
        self.raw = raw
        self.retry_ms = retry_ms
        self.connection = connection
        self.ssid = ssid
        self.bssid = bssid
        self.number = number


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
# The networks whose failures and cooldown are tracked at once (the C OWLINK_COOLDOWN_SLOTS);
# a slot is [network, failures, cooling, unproven, restartable, until_ms], network
# _SLOT_FREE when free
_COOLDOWN_SLOTS = 8
_SLOT_FREE = 0xFF
# The event history: its most entries (the C OWLINK_HISTORY_MAX), and the event numbers'
# wrap (the C uint32_t), applied to every number since Python integers don't wrap
_HISTORY_MAX = 65535
_NUMBER_MASK = 0xFFFFFFFF
# Roaming: the weak RSSI reads in a row that ask for a roam scan, and the roam scans that skip
# a failed roam's target
_ROAM_WEAK_READS = 2
_ROAM_AVOID_SCANS = 5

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

# The optional health probe (both or none): probe_start(target, timeout_ms) -> bool (False:
# skipped), probe_read() -> PROBE_*. The board links have it where socket.SOCK_RAW exists
_PROBE_METHODS = ("probe_start", "probe_read")

# The optional internet probe, each pair both or none: dns_start(server, host, timeout_ms)
# and http_start(server, host, path, port, timeout_ms) -> bool (False: skipped); dns_read() /
# http_read() -> (PROBE_*, code), from the task that polls (they may advance the probe). The
# longest wait while one is in flight, and the longest path (the C OWLINK_INET_POLL_MS and
# OWLINK_INET_PATH_MAX)
_DNS_METHODS = ("dns_start", "dns_read")
_HTTP_METHODS = ("http_start", "http_read")
_INET_POLL_MS = 20
_INET_PATH_MAX = 128

# The probe's echo, as the C owlink_map.c builds it: id "OW", payload "OWLprobe". A received
# packet is read up to 96 bytes (a 60-byte IPv4 header at most, then the echo), at most 4 per
# probe_read(); ENOMEM at the send (no buffer) is a skipped probe
_ICMP_ID = 0x4F57
_ICMP_PAYLOAD = b"OWLprobe"
_ICMP_COPY_MAX = 96
_PROBE_DRAIN_MAX = 4
_ENOMEM = 12
# The socket errors the internet probe tells apart: not yet, and a connect in progress
_EAGAIN = 11
_EINPROGRESS = 115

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


def _freeze_pin(pin):
    """A network's access point: None, or 6 bytes (all zero: None). A group address
    (broadcast, multicast) raises ValueError, as the C OWLINK_ERR_BSSID."""
    if pin is None:
        return None
    if not isinstance(pin, (bytes, bytearray)) or len(pin) != 6:
        raise ValueError("a BSSID is 6 bytes")
    pin = bytes(pin)
    if not any(pin):
        return None
    if pin[0] & 1:
        raise ValueError("a BSSID can't be a group (broadcast or multicast) address")
    return pin


def _freeze_networks(networks):
    """A list of 1 to 255 (ssid, password) pairs or (ssid, password, bssid) triples,
    validated, as a tuple of (ssid, password, bssid or None): later changes to the caller's
    list (or its entries) don't reach the manager."""
    try:
        entries = tuple(networks)
    except TypeError:
        raise ValueError("networks must be a list of (ssid, password) pairs")
    if not 0 < len(entries) <= _NETWORKS_MAX:
        raise ValueError("a list of 1 to 255 networks")
    frozen = []
    for entry in entries:
        if not isinstance(entry, (tuple, list)) or len(entry) not in (2, 3):
            raise ValueError("each network must be an (ssid, password[, bssid]) entry")
        _check_credentials(entry[0], entry[1])
        frozen.append((entry[0], entry[1], _freeze_pin(entry[2]) if len(entry) == 3 else None))
    return tuple(frozen)


def _bssid_usable(bssid):
    """A BSSID a join can target: 6 bytes, not all zero, not a group address."""
    return bssid is not None and len(bssid) == 6 and any(bssid) and not bssid[0] & 1


def _urandom32():
    return int.from_bytes(os.urandom(4), "little")


def _utf8_ok(data):
    """True when the bytes are UTF-8 as RFC 3629 defines it (no overlong forms, no surrogates,
    nothing above U+10FFFF), as the C owlink_store_utf8(); MicroPython's decoder is laxer."""
    i = 0
    n = len(data)
    while i < n:
        c = data[i]
        lo, hi = 0x80, 0xBF
        if c < 0x80:
            more = 0
        elif 0xC2 <= c <= 0xDF:
            more = 1
        elif c == 0xE0:
            more, lo = 2, 0xA0
        elif c == 0xED:
            more, hi = 2, 0x9F
        elif 0xE1 <= c <= 0xEF:
            more = 2
        elif c == 0xF0:
            more, lo = 3, 0x90
        elif 0xF1 <= c <= 0xF3:
            more = 3
        elif c == 0xF4:
            more, hi = 3, 0x8F
        else:
            return False
        if more >= n - i:
            return False
        for k in range(1, more + 1):
            b = data[i + k]
            if not ((lo if k == 1 else 0x80) <= b <= (hi if k == 1 else 0xBF)):
                return False
        i += more + 1
    return True


def _ip_info(wlan, connected):
    """The address, RSSI and channel while connected (None where unknown or refused)."""
    info = {"ip": None, "rssi": None, "channel": None, "bssid": None}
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


def icmp_echo_build(ident, seq):
    """An ICMP echo request with its checksum, as the C owlink_icmp_echo_build()."""
    packet = bytearray(16)
    packet[0] = 8
    packet[4] = ident >> 8
    packet[5] = ident & 0xFF
    packet[6] = seq >> 8
    packet[7] = seq & 0xFF
    packet[8:16] = _ICMP_PAYLOAD
    total = 0
    for i in range(0, 16, 2):
        total += (packet[i] << 8) | packet[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    total = ~total & 0xFFFF
    packet[2] = total >> 8
    packet[3] = total & 0xFF
    return packet


def icmp_echo_match(packet, ident, seq):
    """Whether packet (from the IPv4 header on) is the echo reply to ident and seq: the type,
    id and sequence, not the checksum (the C owlink_icmp_echo_match())."""
    n = len(packet)
    if n < 20 or packet[0] >> 4 != 4 or packet[9] != 1:
        return False
    ihl = (packet[0] & 0x0F) * 4
    if ihl < 20 or n < ihl + 8:
        return False
    return (packet[ihl] == 0 and packet[ihl + 4] == ident >> 8 and
            packet[ihl + 5] == ident & 0xFF and packet[ihl + 6] == seq >> 8 and
            packet[ihl + 7] == seq & 0xFF)


# ---- The internet probe's bytes and checks (the C owlink_map.c) ----

def _ascii_lower(b):
    return b + 32 if 65 <= b <= 90 else b


def _inet_name_valid(name):
    """A host name: 1 to 253 bytes, labels of 1 to 63 letters, digits and '-' (not first or
    last), joined by '.'."""
    if not isinstance(name, str) or not 0 < len(name) <= 253:
        return False
    for label in name.split("."):
        if not 0 < len(label) <= 63 or label[0] == "-" or label[-1] == "-":
            return False
        for c in label:
            if not ("a" <= c <= "z" or "A" <= c <= "Z" or "0" <= c <= "9" or c == "-"):
                return False
    return True


def inet_ipv4_parse(text):
    """A strict dotted IPv4 address (four parts of 0 to 255, no sign, no leading zero,
    nothing else) as a 4-tuple, else None (the C owlink_inet_ipv4_parse())."""
    if not isinstance(text, str):
        return None
    parts = text.split(".")
    if len(parts) != 4:
        return None
    out = []
    for part in parts:
        if not 1 <= len(part) <= 3 or not all("0" <= c <= "9" for c in part):
            return None
        if len(part) > 1 and part[0] == "0":
            return None
        value = int(part)
        if value > 255:
            return None
        out.append(value)
    return tuple(out)


def inet_host_valid(host, kind):
    """Whether host suits kind: a name, or for INET_HTTP also a strict IPv4 address."""
    if inet_ipv4_parse(host) is not None:
        return kind == INET_HTTP  # a DNS probe resolves a name
    return _inet_name_valid(host)


def inet_path_valid(path):
    """Whether path is valid: from "/", visible ASCII but #, 128 bytes at most."""
    if not isinstance(path, str) or not 0 < len(path) <= _INET_PATH_MAX or path[0] != "/":
        return False
    return all("!" <= c <= "~" and c != "#" for c in path)


def dns_query_build(ident, name):
    """A query for name's A record (recursion desired) with ident, as the C
    owlink_dns_query_build(); None for an invalid name."""
    if not _inet_name_valid(name):
        return None
    query = bytearray(12)
    query[0] = (ident >> 8) & 0xFF
    query[1] = ident & 0xFF
    query[2] = 1  # RD
    query[5] = 1  # one question
    for label in name.split("."):
        query.append(len(label))
        query.extend(label.encode())
    query.extend(b"\x00\x00\x01\x00\x01")  # the root, type A, class IN
    return bytes(query)


def _dns_skip_name(packet, pos):
    """The position after the name at pos (labels ended by a zero byte or a pointer, not
    followed), or -1 when it runs past the packet or uses a reserved label type."""
    n = len(packet)
    while True:
        if pos >= n:
            return -1
        b = packet[pos]
        if b == 0:
            return pos + 1
        if b & 0xC0 == 0xC0:
            return pos + 2 if pos + 2 <= n else -1
        if b & 0xC0:
            return -1
        pos += 1 + b


def _dns_question_is(packet, pos, name):
    """The position after the question at pos when it is name's (bytes) A record in class
    IN, case ignored; else -1."""
    n = len(packet)
    i = 0
    while True:
        label = packet[pos] if pos < n else 64
        if label == 0:
            pos += 1
            if i != len(name):
                return -1
            break
        if label > 63 or pos + 1 + label > n:
            return -1
        if i != 0:
            if i >= len(name) or name[i] != 46:  # '.'
                return -1
            i += 1
        for k in range(label):
            if i >= len(name) or _ascii_lower(name[i]) != _ascii_lower(packet[pos + 1 + k]):
                return -1
            i += 1
        pos += 1 + label
    if pos + 4 > n or packet[pos:pos + 4] != b"\x00\x01\x00\x01":
        return -1
    return pos + 4


def dns_answer_parse(packet, ident, name):
    """packet as the response to query ident for name, as the C owlink_dns_answer_parse():
    (DNS_FOREIGN, 0, None), (DNS_ANSWER, rcode, the first A record's 4-tuple or None) or
    (DNS_MALFORMED, 0, None)."""
    n = len(packet)
    if (n < 12 or packet[0] != (ident >> 8) & 0xFF or packet[1] != ident & 0xFF or
            not packet[2] & 0x80 or packet[4] != 0 or packet[5] != 1):
        return DNS_FOREIGN, 0, None
    pos = _dns_question_is(packet, 12, name.encode())
    if pos < 0:
        return DNS_FOREIGN, 0, None
    rcode = packet[3] & 0x0F
    if rcode:
        return DNS_ANSWER, rcode, None
    count = (packet[6] << 8) | packet[7]
    while count > 0:
        pos = _dns_skip_name(packet, pos)
        if pos < 0 or pos + 10 > n:
            return DNS_MALFORMED, 0, None
        rtype = (packet[pos] << 8) | packet[pos + 1]
        rclass = (packet[pos + 2] << 8) | packet[pos + 3]
        rdlength = (packet[pos + 8] << 8) | packet[pos + 9]
        pos += 10
        if pos + rdlength > n:
            return DNS_MALFORMED, 0, None
        if rtype == 1 and rclass == 1 and rdlength == 4:
            return DNS_ANSWER, 0, tuple(packet[pos:pos + 4])
        pos += rdlength
        count -= 1
    return DNS_ANSWER, 0, None


def http_request_build(host, port, path):
    """The GET of path from host (":port" unless 80), as the C owlink_http_request_build()."""
    hostport = host if port == 80 else "%s:%d" % (host, port)
    return ("GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\nUser-Agent: OpenWiFiLink"
            "\r\n\r\n" % (path, hostport)).encode()


def _http_status_byte(i, b):
    if i < 7:
        return b == b"HTTP/1."[i]
    if i == 8:
        return b == 32
    if i == 12:
        return b in (32, 13)
    return 48 <= b <= 57  # the minor version, the code


def http_status_parse(data):
    """The status line in a response's first bytes, as the C owlink_http_status_parse(): the
    code (100 to 599), INET_BAD_RESPONSE for a malformed line, or None before it is decided."""
    for i in range(min(len(data), 13)):
        if not _http_status_byte(i, data[i]):
            return INET_BAD_RESPONSE
    if len(data) < 13:
        return None
    code = (data[9] - 48) * 100 + (data[10] - 48) * 10 + (data[11] - 48)
    return code if 100 <= code <= 599 else INET_BAD_RESPONSE


class _IcmpProbe:
    """A board link's health probe: one ICMP echo at a time over a non-blocking raw socket,
    read with ipoll(0), POLLIN only (rp2 reports POLLHUP on every raw socket). The socket is
    closed at the reply, at the probe's deadline (also checked by the link's read()), on
    LINK_OFF and on leave(). No exception leaves it: each close is wrapped.

    On rp2 the open socket takes every incoming ICMP packet, so the board answers no ping
    for that time (at most the timeout per period), and a foreign packet that comes first
    takes the socket's only slot: the reply is then lost (a failed probe). ESP32 copies."""

    def __init__(self, wlan, socket_mod, select_mod, now_ms, ticks_diff):
        self._wlan = wlan
        self._socket = socket_mod
        self._poller = select_mod.poll()
        self._pollin = select_mod.POLLIN
        self._now = now_ms
        self._ticks_diff = ticks_diff
        self._sock = None
        self._seq = 0
        self._result = PROBE_RUNNING
        self._start = 0
        self._timeout_ms = 0

    def start(self, target, timeout_ms):
        """Send an echo to target ((0, 0, 0, 0): the gateway). False when none could be
        sent (skipped); a send error is True, then PROBE_FAILED."""
        self.abandon()
        try:
            if target == (0, 0, 0, 0):
                host = self._wlan.ifconfig()[2]
            else:
                host = "%d.%d.%d.%d" % target
            if not host or host == "0.0.0.0":
                return False
            self._seq = (self._seq + 1) & 0xFFFF
            packet = icmp_echo_build(_ICMP_ID, self._seq)
            sock = self._socket.socket(self._socket.AF_INET, self._socket.SOCK_RAW, 1)
        except (MemoryError, OSError):
            return False
        self._sock = sock
        try:
            sock.setblocking(False)
            self._poller.register(sock, self._pollin)
        except (MemoryError, OSError):
            self.close()
            return False
        try:
            sock.sendto(packet, (host, 0))
        except MemoryError:
            self.close()
            return False
        except OSError as e:
            self.close()
            if e.args and e.args[0] == _ENOMEM:
                return False  # no buffer: skipped
            self._result = PROBE_FAILED
            return True
        self._timeout_ms = timeout_ms
        self._start = self._now()
        return True

    def read(self):
        """PROBE_RUNNING (also once abandoned), PROBE_OK or PROBE_FAILED: the queued packets
        read (foreign ones skipped), then the deadline. Any exception: FAILED."""
        if self._sock is not None:
            try:
                self._drain()
            except Exception:
                self._result = PROBE_FAILED
                self.close()
            self.check_deadline()
        return self._result

    def _drain(self):
        n = 0
        while n < _PROBE_DRAIN_MAX and self._sock is not None:
            readable = False
            for entry in self._poller.ipoll(0):
                if entry[1] & self._pollin:
                    readable = True
            if not readable:
                return
            data = self._sock.recv(_ICMP_COPY_MAX)
            n += 1
            if icmp_echo_match(data, _ICMP_ID, self._seq):
                self._result = PROBE_OK
                self.close()

    def check_deadline(self):
        """A probe past its timeout: FAILED, the socket closed."""
        if (self._sock is not None and
                self._ticks_diff(self._now(), self._start) >= self._timeout_ms):
            self._result = PROBE_FAILED
            self.close()

    def abandon(self):
        """The probe no longer counts: RUNNING, the socket closed."""
        self._result = PROBE_RUNNING
        self.close()

    def close(self):
        sock = self._sock
        if sock is not None:
            self._sock = None
            try:
                self._poller.unregister(sock)
            except (OSError, KeyError, ValueError):
                pass
            try:
                sock.close()
            except OSError:
                pass


def _make_probe(wlan, socket_mod, select_mod, now_ms, ticks_diff):
    """A board link's probe, or None without socket.SOCK_RAW, select.poll() or ticks."""
    socket_mod = socket_mod or _socket
    select_mod = select_mod or _select
    now_ms = now_ms or getattr(time, "ticks_ms", None)
    ticks_diff = ticks_diff or getattr(time, "ticks_diff", None)
    if (socket_mod is None or not hasattr(socket_mod, "SOCK_RAW") or select_mod is None or
            not hasattr(select_mod, "poll") or now_ms is None or ticks_diff is None):
        return None
    return _IcmpProbe(wlan, socket_mod, select_mod, now_ms, ticks_diff)


class _InetProbe:
    """A board link's internet probe (the C socket modules' twin): a DNS query of our own over
    a non-blocking UDP socket, or an HTTP GET over a non-blocking TCP socket after resolving
    its host that way (getaddrinfo() blocks). Each read advances every stage that is ready,
    as select.poll().ipoll(0) tells: resolving, connecting (connect() gave EINPROGRESS; done
    at POLLOUT, refused at POLLHUP or POLLERR), sending (from an offset: a partial send goes
    on, EAGAIN is not yet), receiving (until the status line decides). The sockets are opened
    at the start (a shortage is a skip) and closed exactly once: at the result, the deadline
    (also checked by the link's read()), LINK_OFF, leave() and the next start."""

    def __init__(self, wlan, socket_mod, select_mod, now_ms, ticks_diff):
        self._wlan = wlan
        self._socket = socket_mod
        self._sel = select_mod
        self._poller = select_mod.poll()
        self._now = now_ms
        self._ticks_diff = ticks_diff
        self._udp = None
        self._tcp = None
        self._stage = None  # "dns", "resolve", "connect", "send", "recv"; None: idle or ended
        self._result = (PROBE_RUNNING, 0)
        self._id = 0
        self._host = None
        self._port = 80
        self._request = b""
        self._sent = 0
        self._head = b""
        self._start = 0
        self._timeout_ms = 0

    def _server(self, server):
        """The DNS server as text: server, or (0, 0, 0, 0) the station's; None without one."""
        if tuple(server) == (0, 0, 0, 0):
            text = self._wlan.ifconfig()[3]
        else:
            text = "%d.%d.%d.%d" % tuple(server)
        return None if not text or text == "0.0.0.0" else text

    def start(self, server, host, path, port, timeout_ms):
        """A DNS query for host (path None), or a GET of path from host:port. False when it
        couldn't start (no DNS server, no socket): skipped."""
        self.abandon()
        http = path is not None
        ip = inet_ipv4_parse(host) if http else None
        try:
            dns = None if ip is not None else self._server(server)
            if ip is None and dns is None:
                return False
            if http:
                self._tcp = self._socket.socket(self._socket.AF_INET, self._socket.SOCK_STREAM)
                self._tcp.setblocking(False)
            if ip is None:
                self._udp = self._socket.socket(self._socket.AF_INET, self._socket.SOCK_DGRAM)
                self._udp.setblocking(False)
        except (MemoryError, OSError):
            self.close()
            return False
        self._host = host
        self._port = port
        self._request = http_request_build(host, port, path) if http else b""
        self._sent = 0
        self._head = b""
        self._timeout_ms = timeout_ms
        self._start = self._now()
        self._result = (PROBE_RUNNING, 0)
        if ip is not None:
            self._connect("%d.%d.%d.%d" % ip)
            return True
        self._id = (self._id + 0x9E37 + (self._start & 0xFFFF)) & 0xFFFF
        self._stage = "resolve" if http else "dns"
        try:
            self._poller.register(self._udp, self._sel.POLLIN)
            self._udp.sendto(dns_query_build(self._id, host), (dns, 53))
        except (MemoryError, OSError):
            self._end(PROBE_FAILED, INET_NO_ADDRESS if http else INET_NO_ANSWER)
        return True

    def _connect(self, ip):
        """The TCP connect to ip: done at once, in progress, or failed (-1)."""
        try:
            self._poller.register(self._tcp, self._sel.POLLOUT)
            self._tcp.connect((ip, self._port))
            self._stage = "send"
        except OSError as e:
            if e.args and e.args[0] == _EINPROGRESS:
                self._stage = "connect"
            else:
                self._end(PROBE_FAILED, INET_NO_ANSWER)
        except MemoryError:
            self._end(PROBE_FAILED, INET_NO_ANSWER)

    def read(self):
        """(PROBE_*, code): every ready stage advanced, then the deadline; RUNNING also once
        abandoned. Any exception ends it: -2 while resolving, else -1."""
        if self._stage is not None:
            try:
                self._advance()
            except Exception:
                self._end(PROBE_FAILED,
                          INET_NO_ADDRESS if self._stage == "resolve" else INET_NO_ANSWER)
            self.check_deadline()
        return self._result

    def _events(self):
        udp_ev = 0
        tcp_ev = 0
        for entry in self._poller.ipoll(0):
            if entry[0] is self._udp:
                udp_ev |= entry[1]
            elif entry[0] is self._tcp:
                tcp_ev |= entry[1]
        return udp_ev, tcp_ev

    def _advance(self):
        udp_ev, tcp_ev = self._events()
        sel = self._sel
        if self._stage in ("dns", "resolve") and udp_ev & sel.POLLIN:
            self._take_answers()
            udp_ev, tcp_ev = self._events()
        if self._stage == "connect" and tcp_ev:
            if tcp_ev & (sel.POLLHUP | sel.POLLERR):
                self._end(PROBE_FAILED, INET_NO_ANSWER)  # refused, unreachable
            elif tcp_ev & sel.POLLOUT:
                self._stage = "send"
        if self._stage == "send" and tcp_ev & sel.POLLOUT:
            self._send()
            udp_ev, tcp_ev = self._events()
        if self._stage == "recv" and tcp_ev & (sel.POLLIN | sel.POLLHUP | sel.POLLERR):
            self._receive()

    def _take_answers(self):
        n = 0
        while self._stage in ("dns", "resolve") and n < _PROBE_DRAIN_MAX:
            n += 1
            try:
                data = self._udp.recv(512)
            except OSError as e:
                if e.args and e.args[0] == _EAGAIN:
                    return
                raise
            outcome, rcode, addr = dns_answer_parse(data, self._id, self._host)
            if outcome == DNS_FOREIGN:
                continue
            if self._stage == "resolve":
                if outcome == DNS_ANSWER and rcode == 0 and addr is not None:
                    self._close_udp()
                    self._connect("%d.%d.%d.%d" % addr)
                else:
                    self._end(PROBE_FAILED, INET_NO_ADDRESS)
            elif outcome == DNS_MALFORMED:
                self._end(PROBE_FAILED, INET_BAD_RESPONSE)
            elif rcode == 0 and addr is None:
                self._end(PROBE_FAILED, INET_NO_ADDRESS)  # NODATA
            else:
                self._end(PROBE_OK, rcode)  # the server answered

    def _send(self):
        try:
            n = self._tcp.send(self._request[self._sent:])
        except OSError as e:
            if e.args and e.args[0] == _EAGAIN:
                return  # not yet
            raise
        self._sent += n or 0
        if self._sent >= len(self._request):
            self._stage = "recv"
            self._poller.modify(self._tcp, self._sel.POLLIN)

    def _receive(self):
        try:
            data = self._tcp.recv(16 - len(self._head))
        except OSError as e:
            if e.args and e.args[0] == _EAGAIN:
                return
            raise
        if not data:
            self._end(PROBE_FAILED, INET_BAD_RESPONSE if self._head else INET_NO_ANSWER)
            return
        self._head += data
        status = http_status_parse(self._head)
        if status is not None:
            self._end(PROBE_OK if status > 0 else PROBE_FAILED, status)

    def check_deadline(self):
        """A probe past its timeout: -2 while resolving, else -1; its sockets closed."""
        if (self._stage is not None and
                not 0 <= self._ticks_diff(self._now(), self._start) < self._timeout_ms):
            self._end(PROBE_FAILED,
                      INET_NO_ADDRESS if self._stage == "resolve" else INET_NO_ANSWER)

    def _end(self, probe, code):
        self._result = (probe, code)
        self._stage = None
        self.close()

    def abandon(self):
        """The probe no longer counts: RUNNING, its sockets closed."""
        self._result = (PROBE_RUNNING, 0)
        self._stage = None
        self.close()

    def _close_udp(self):
        sock = self._udp
        if sock is not None:
            self._udp = None
            self._release(sock)

    def close(self):
        self._close_udp()
        sock = self._tcp
        if sock is not None:
            self._tcp = None
            self._release(sock)

    def _release(self, sock):
        try:
            self._poller.unregister(sock)
        except (OSError, KeyError, ValueError):
            pass
        try:
            sock.close()
        except OSError:
            pass


def _make_inet(wlan, socket_mod, select_mod, now_ms, ticks_diff):
    """A board link's internet probe, or None without UDP and TCP sockets, select.poll() or
    ticks."""
    socket_mod = socket_mod or _socket
    select_mod = select_mod or _select
    now_ms = now_ms or getattr(time, "ticks_ms", None)
    ticks_diff = ticks_diff or getattr(time, "ticks_diff", None)
    if (socket_mod is None or not hasattr(socket_mod, "SOCK_DGRAM") or
            not hasattr(socket_mod, "SOCK_STREAM") or select_mod is None or
            not hasattr(select_mod, "poll") or now_ms is None or ticks_diff is None):
        return None
    return _InetProbe(wlan, socket_mod, select_mod, now_ms, ticks_diff)


def _probe_after_read(probe, reading):
    """A board link's read() ends its probe (the health or the internet one) on time: closed
    at the deadline, and abandoned when the interface is off (no leave() follows that)."""
    if probe is not None:
        if reading[0] == LINK_OFF:
            probe.abandon()
        else:
            probe.check_deadline()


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
    at once). Until then it reads NO_IP.

    The health probe (_IcmpProbe) is offered where socket.SOCK_RAW exists; else probe_start
    and probe_read are None. The internet probe (_InetProbe) is offered with UDP and TCP
    sockets and select.poll(); else dns_start, dns_read, http_start and http_read are None.
    The modules and the clock can be injected, for the tests."""

    def __init__(self, wlan, socket_mod=None, select_mod=None, now_ms=None, ticks_diff=None):
        self._wlan = wlan
        self._armed = False          # a join of ours, until UP
        self._await_new_link = False  # previous association still visible at our join
        self._leave_pending = False  # leave() of an association: its disassociation to come
        self._probe = _make_probe(wlan, socket_mod, select_mod, now_ms, ticks_diff)
        if self._probe is None:
            self.probe_start = None
            self.probe_read = None
        self._inet = _make_inet(wlan, socket_mod, select_mod, now_ms, ticks_diff)
        if self._inet is None:
            self.dns_start = self.dns_read = self.http_start = self.http_read = None

    def join(self, ssid, password):
        return self._join(ssid, password, None)

    def join_bssid(self, ssid, password, bssid, channel):
        """As join(), to the access point bssid. The channel hint isn't passed: with one,
        the CYW43439 finds no network at once (seen on a Pico W with the Pico SDK 2.3.0)."""
        return self._join(ssid, password, bssid)

    def _join(self, ssid, password, bssid):
        self._leave_pending = False  # the join supersedes a leave still pending
        old_link_up = self._wlan.status() in _CYW43_ASSOCIATED
        try:
            if bssid is None:
                self._wlan.connect(ssid, password)
            else:
                self._wlan.connect(ssid, password, bssid=bssid)
        except (OSError, ValueError):
            self._armed = False
            return False
        self._armed = True
        self._await_new_link = old_link_up and self._wlan.status() in _CYW43_ASSOCIATED
        return True

    def leave(self):
        self._armed = False
        if self._probe is not None:
            self._probe.abandon()
        if self._inet is not None:
            self._inet.abandon()
        # Leaving an association (the link up: 2 or 3): its disassociation event will come
        self._leave_pending = self._leave_pending or self._wlan.status() in _CYW43_ASSOCIATED
        self._wlan.disconnect()

    def probe_start(self, target, timeout_ms):
        return self._probe.start(target, timeout_ms)

    def probe_read(self):
        return self._probe.read()

    def dns_start(self, server, host, timeout_ms):
        return self._inet.start(server, host, None, 0, timeout_ms)

    def dns_read(self):
        return self._inet.read()

    def http_start(self, server, host, path, port, timeout_ms):
        return self._inet.start(server, host, path, port, timeout_ms)

    def http_read(self):
        return self._inet.read()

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
        reading = self._read()
        _probe_after_read(self._probe, reading)
        _probe_after_read(self._inet, reading)
        return reading

    def _read(self):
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
    failure again can't be told from it, and ends so too.

    The health and internet probes as Cyw43Link's."""

    def __init__(self, wlan, socket_mod=None, select_mod=None, now_ms=None, ticks_diff=None):
        self._wlan = wlan
        self._stale = None  # the previous attempt's code, still showing after connect()
        # After leave(): STAT_GOT_IP is still the previous association's until the status
        # shows anything else (it clears only on the disconnect event)
        self._await_down = False
        self._leaving = False  # leave() done, no join since: GOT_IP is LINK_LEAVING
        wlan.config(reconnects=0)
        self._probe = _make_probe(wlan, socket_mod, select_mod, now_ms, ticks_diff)
        if self._probe is None:
            self.probe_start = None
            self.probe_read = None
        self._inet = _make_inet(wlan, socket_mod, select_mod, now_ms, ticks_diff)
        if self._inet is None:
            self.dns_start = self.dns_read = self.http_start = self.http_read = None

    def join(self, ssid, password):
        return self._join(ssid, password, None)

    def join_bssid(self, ssid, password, bssid, channel):
        """As join(), to the access point bssid (MicroPython's ESP32 connect() takes no
        channel)."""
        return self._join(ssid, password, bssid)

    def _join(self, ssid, password, bssid):
        self._leaving = False  # the join supersedes a leave still pending
        before = self._wlan.status()
        try:
            if bssid is None:
                self._wlan.connect(ssid, password)
            else:
                self._wlan.connect(ssid, password, bssid=bssid)
        except _ESP32_ERRORS + (ValueError,):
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
        if self._probe is not None:
            self._probe.abandon()
        if self._inet is not None:
            self._inet.abandon()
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

    def probe_start(self, target, timeout_ms):
        return self._probe.start(target, timeout_ms)

    def probe_read(self):
        return self._probe.read()

    def dns_start(self, server, host, timeout_ms):
        return self._inet.start(server, host, None, 0, timeout_ms)

    def dns_read(self):
        return self._inet.read()

    def http_start(self, server, host, path, port, timeout_ms):
        return self._inet.start(server, host, path, port, timeout_ms)

    def http_read(self):
        return self._inet.read()

    def read(self):
        reading = self._read()
        _probe_after_read(self._probe, reading)
        _probe_after_read(self._inet, reading)
        return reading

    def _read(self):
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
        return {"ip": None, "rssi": None, "channel": None, "bssid": None}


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


# The 35 configuration keywords with OWLink's defaults (the C owlink_config_t's fields).
_CONFIG_DEFAULTS = {
    "poll_period_ms": 50, "start_timeout_ms": 5000, "join_timeout_ms": 20000,
    "recovery_timeout_ms": 20000, "backoff_base_ms": 1000, "backoff_max_ms": 30000,
    "jitter_pct": 50, "restart_after_failures": 5, "leave_timeout_ms": 300,
    "select": SELECT_ORDER, "prefer_last": False, "scan_timeout_ms": 10000,
    "health_period_ms": 0, "health_timeout_ms": 5000, "health_failures": 2,
    "health_target": (0, 0, 0, 0), "scan_bssid": False, "cooldown_ms": 0,
    "cooldown_failures": 3, "roam_rssi_dbm": 0, "roam_check_ms": 5000, "roam_scan_ms": 0,
    "roam_scan_min_ms": 60000, "roam_margin_db": 8, "roam_scope": ROAM_SAME_SSID,
    "inet_period_ms": 0, "inet_kind": INET_DNS, "inet_host": None, "inet_path": None,
    "inet_port": 80, "inet_status": 204, "inet_dns_server": (0, 0, 0, 0),
    "inet_timeout_ms": 5000, "inet_failures": 2, "inet_rejoin": False,
}


class _CheckLink:
    """A link with every method, never called: check_config() builds an OWLink on it."""

    def _none(self, *args):
        return None

    join = leave = read = radio_restart = info = _none
    scan_start = scan_poll = scan_entry = probe_start = probe_read = join_bssid = _none
    dns_start = dns_read = http_start = http_read = _none


def _check_zero(*args):
    return 0


def check_config(**config):
    """Raise as OWLink would for these configuration keywords, without a link (the C
    owlink_config_check()): TypeError for a keyword that isn't one of the 35, ValueError for a
    bad value."""
    for key in config:
        if key not in _CONFIG_DEFAULTS:
            raise TypeError("not a configuration keyword: " + str(key))
    OWLink(_CheckLink(), networks=(("check", None),), now_ms=_check_zero,
           ticks_diff=lambda a, b: a - b, rand32=_check_zero, **config)


def check_networks(networks):
    """The checks of a list that need no link (the C owlink_networks_check()): ValueError, else
    the entries as (ssid, password, bssid or None)."""
    return _freeze_networks(networks)


class OWLink:
    """The manager (README.md describes the transition table this class implements row by
    row). now_ms, ticks_diff and rand32 can be injected, for the
    tests: now_ms returns ticks that wrap at a port-defined period, and ticks_diff is the
    difference that goes with them.

    The period, timeouts and backoff_max_ms are at most 2^28 ms (3.1 days). The timers and
    the time in state count the ms in the current state, the failure age the long clock;
    poll() keeps both up to date, so a state can last any time.

    health_period_ms (0: off) pings health_target ((0, 0, 0, 0): the gateway) through the
    link's probe while connected; health_failures failed in a row rejoin with NO_TRAFFIC.
    A link without a probe raises ValueError then.

    cooldown_ms (0: off; at most 2^28 ms) skips a network for that long after
    cooldown_failures failed joins in a row, while another network is available.
    scan_bssid needs a link that scans: on Cyw43Link and Esp32Link it does nothing.

    Roaming (roam_rssi_dbm below 0, or roam_scan_ms) moves to an access point that reads
    roam_margin_db stronger, found by a scan while connected; it needs a link that scans and
    joins a BSSID, so Cyw43Link and Esp32Link raise ValueError then.

    inet_period_ms (0: off) runs the internet probe while connected: a DNS query for
    inet_host (INET_DNS) or an HTTP GET of inet_path from inet_host passing on inet_status
    (INET_HTTP). inet_failures failed in a row raise EVENT_INTERNET_DOWN (inet_rejoin: rejoin
    with NO_TRAFFIC instead), the next pass EVENT_INTERNET_UP. A link without the kind's
    methods raises ValueError then."""

    def __init__(self, link, ssid=None, password=None, poll_period_ms=50, start_timeout_ms=5000,
                 join_timeout_ms=20000, recovery_timeout_ms=20000, backoff_base_ms=1000,
                 backoff_max_ms=30000, jitter_pct=50, restart_after_failures=5,
                 now_ms=None, ticks_diff=None, rand32=None, networks=None,
                 leave_timeout_ms=300, select=SELECT_ORDER, prefer_last=False,
                 scan_timeout_ms=10000, health_period_ms=0, health_timeout_ms=5000,
                 health_failures=2, health_target=(0, 0, 0, 0), scan_bssid=False,
                 cooldown_ms=0, cooldown_failures=3, roam_rssi_dbm=0, roam_check_ms=5000,
                 roam_scan_ms=0, roam_scan_min_ms=60000, roam_margin_db=8,
                 roam_scope=ROAM_SAME_SSID, inet_period_ms=0, inet_kind=INET_DNS,
                 inet_host=None, inet_path=None, inet_port=80, inet_status=204,
                 inet_dns_server=(0, 0, 0, 0), inet_timeout_ms=5000, inet_failures=2,
                 inet_rejoin=False):
        if networks is None:
            _check_credentials(ssid, password)
            networks = ((ssid, password, None),)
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
        roam_on = roam_rssi_dbm != 0 or roam_scan_ms != 0
        if (select != SELECT_ORDER or roam_on) and not 0 < scan_timeout_ms <= _MAX_TIMER_MS:
            raise ValueError("scan_timeout_ms from 1 to 2^28 ms with a policy that scans, or "
                             "roaming")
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
        probe_methods = sum(1 for name in _PROBE_METHODS
                            if getattr(link, name, None) is not None)
        if probe_methods not in (0, len(_PROBE_METHODS)):
            raise ValueError("the link has part of probe_start() / probe_read()")
        try:
            health_target = tuple(health_target)
        except TypeError:
            health_target = ()
        if len(health_target) != 4 or not all(type(b) is int and 0 <= b <= 255
                                              for b in health_target):
            raise ValueError("health_target is 4 ints from 0 to 255")
        if not 0 <= health_period_ms <= _MAX_TIMER_MS:
            raise ValueError("health_period_ms from 0 (off) to 2^28 ms")
        if health_period_ms and (not 0 < health_timeout_ms < health_period_ms or
                                 not 1 <= health_failures <= 255):
            raise ValueError("with health on: health_timeout_ms from 1 to below the period, "
                             "health_failures from 1 to 255")
        if health_period_ms and not probe_methods:
            raise ValueError("health_period_ms with a link that can't probe")
        if not 0 <= cooldown_ms <= _MAX_TIMER_MS or not 0 <= cooldown_failures <= 255:
            raise ValueError("cooldown_ms from 0 (off) to 2^28 ms, cooldown_failures to 255")
        if cooldown_ms and cooldown_failures < 1:
            raise ValueError("with cooldown on: cooldown_failures from 1 to 255")
        self._can_join_bssid = getattr(link, "join_bssid", None) is not None
        if scan_bssid and not self._can_join_bssid:
            raise ValueError("scan_bssid with a link that can't join a BSSID")
        if type(roam_rssi_dbm) is not int or not -32768 <= roam_rssi_dbm <= 0:
            raise ValueError("roam_rssi_dbm from -32768 to 0 (off)")
        for value in (roam_check_ms, roam_scan_ms, roam_scan_min_ms):
            if not 0 <= value <= _MAX_TIMER_MS:
                raise ValueError("roam_check_ms, roam_scan_ms, roam_scan_min_ms from 0 to 2^28 ms")
        if roam_rssi_dbm and not roam_check_ms:
            raise ValueError("with roam_rssi_dbm on: roam_check_ms from 1 to 2^28 ms")
        if not 0 <= roam_margin_db <= 255:
            raise ValueError("roam_margin_db from 0 to 255")
        if roam_scope not in (ROAM_SAME_SSID, ROAM_LIST):
            raise ValueError("roam_scope is ROAM_SAME_SSID or ROAM_LIST")
        if roam_on and (not scan_methods or not self._can_join_bssid):
            raise ValueError("roaming with a link that can't scan or join a BSSID")
        inet_dns_server = self._check_inet(link, inet_period_ms, inet_kind, inet_host,
                                           inet_path, inet_port, inet_status, inet_dns_server,
                                           inet_timeout_ms, inet_failures)
        self._check_pins(networks)
        self.link = link
        self._networks = networks       # (ssid, password, bssid or None), validated, frozen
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
        self.scan_bssid = scan_bssid
        self._join_bssid = None  # the latest join's access point (a pin, or the scan's)
        self._join_channel = 0
        self.health_period_ms = health_period_ms
        self.health_timeout_ms = health_timeout_ms
        self.health_failures = health_failures
        self.health_target = health_target
        # The health probes in CONNECTED (the C owlink_health.c), timed on the ticks of the
        # probe's start and of the latest end, each within a period: small ints
        self._probing = False   # a probe in flight
        self._probe_tick = 0    # its start
        self._health_tick = 0   # the next probe is due health_period_ms after this
        self._probe_fails = 0   # failed probes in a row
        # The choice of network with a policy or prefer_last (the C owlink_select.c): rounds
        # that try each network at most once
        self._tried = bytearray((_NETWORKS_MAX + 7) // 8)  # the networks tried in this round
        self._round_scan = _ROUND_SCAN_NONE
        self._plain_retry = False   # the next join retries _network_index
        self._order_next = 0        # list order's next network
        self._last_connected = None  # the network that last connected (forgotten on a change)
        self._join_index = 0        # the network the latest join started on
        self.cooldown_ms = cooldown_ms
        self.cooldown_failures = cooldown_failures
        # Each tracked network's failed joins in a row and cooldown, until on the long clock
        self._slots = [[_SLOT_FREE, 0, False, False, False, 0] for _ in range(_COOLDOWN_SLOTS)]
        self.roam_rssi_dbm = roam_rssi_dbm
        self.roam_check_ms = roam_check_ms
        self.roam_scan_ms = roam_scan_ms
        self.roam_scan_min_ms = roam_scan_min_ms
        self.roam_margin_db = roam_margin_db
        self.roam_scope = roam_scope
        # Roaming in CONNECTED (the C owlink_roam.c): each timer on the ticks of its base and
        # within 2^28 ms of it (small ints); the latest roam scan on the long clock
        self._roam_scanning = False   # a roam scan runs
        self._roam_asked = False      # a roam scan asked for, not yet started
        self._roam_weak = 0           # weak RSSI reads in a row
        self._roam_scan_tick = 0      # the roam scan's start
        self._roam_check_tick = 0     # the RSSI is read roam_check_ms after this
        self._roam_period_tick = 0    # the periodic scan is due roam_scan_ms after this
        self._roam_retry_on = False   # a refused start, retried _roam_retry_ms after
        self._roam_retry_tick = 0
        self._roam_retry_ms = 0
        self._roam_min_on = False     # a request held _roam_min_left ms after _roam_min_tick
        self._roam_min_tick = 0
        self._roam_min_left = 0
        self._roam_last_scan_ms = None  # the long clock at the latest roam scan's start
        self._roam_avoid = None       # a failed roam's target, skipped by the next roam scans
        self._roam_avoid_scans = 0
        self._roam_join = False       # the JOINING in progress is a roam's
        self._roam_join_owed = False  # its join_bssid() waits for the old association to go
        self._roam_from = 0           # the network the roam left
        self._roam_join_tick = 0      # its join_bssid() call
        self.inet_period_ms = inet_period_ms
        self.inet_kind = inet_kind
        self.inet_host = inet_host
        self.inet_path = inet_path
        self.inet_port = inet_port
        self.inet_status = inet_status
        self.inet_dns_server = inet_dns_server
        self.inet_timeout_ms = inet_timeout_ms
        self.inet_failures = inet_failures
        self.inet_rejoin = inet_rejoin
        # The internet probe in CONNECTED (the C owlink_inet.c), timed on the ticks of the
        # probe's start and of the latest end (or the entry), each within a period
        self._inet_probing = False  # a probe in flight
        self._inet_probe_tick = 0   # its start
        self._inet_tick = 0         # the next probe is due _inet_wait ms after this
        self._inet_wait = 0
        self._inet_fails = 0        # failed probes in a row
        self._inet_wanted = INTERNET_UNKNOWN  # the state the results call for (a notice)
        self._inet_state = INTERNET_UNKNOWN   # what status() shows
        self._inet_code = 0         # the latest result's code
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
            "last_connect_ms": None, "probes": 0, "probe_failures": 0, "probes_skipped": 0,
            "cooldowns": 0, "events": 0, "roams": 0, "roam_scans": 0, "inet_probes": 0,
            "inet_failures": 0, "inet_skipped": 0,
        }
        self._connection = 0          # the latest entry to CONNECTED's number (0: none yet)
        self._traffic_report = None   # the application's latest traffic report
        self._traffic_report_on = 0   # the connection that report is about
        self._traffic_unproven = False  # since a NO_TRAFFIC failure, until traffic is OK
        # The event history (set_history()): a ring of dicts, the next slot to write
        self._history = []
        self._history_capacity = 0
        self._history_count = 0
        self._history_next = 0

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

    def set_history(self, count):
        """Keep the latest count events (0: off; at most 65535) for get_history() and
        history_lines(), as the C owlink_set_history(): emptied now, the numbering going on."""
        if type(count) is not int or not 0 <= count <= _HISTORY_MAX:
            raise ValueError("count from 0 (off) to 65535")
        self._history = [None] * count
        self._history_capacity = count
        self._history_count = 0
        self._history_next = 0

    def get_history(self, after):
        """The oldest kept event numbered after `after`, as the C owlink_get_history(): a dict
        (number, at_ms on the long clock, age_ms, id, reason, raw, retry_ms, connection, ssid,
        bssid), or None. Start a reader from status()["counters"]["events"] -
        status()["history_count"] (masked with 0xFFFFFFFF), then pass the latest number read."""
        newest = self.counters["events"]
        count = self._history_count
        d = (newest - after) & _NUMBER_MASK
        if count == 0 or d == 0:
            return None
        number = ((newest - count + 1) if d > count else (after + 1)) & _NUMBER_MASK
        back = (newest - number) & _NUMBER_MASK
        capacity = self._history_capacity
        entry = dict(self._history[(self._history_next + capacity - 1 - back) % capacity])
        entry["age_ms"] = self._clock_at(self._now()) - entry["at_ms"]
        return entry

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
        self._pending_networks = ((ssid, password, None),)
        return True

    def set_networks(self, networks):
        """Change the list of networks: (ssid, password[, bssid]) entries, as the
        constructor's networks; otherwise as set_network(). The list is copied: later changes
        to it don't count. A pin on a link that can't join a BSSID raises ValueError."""
        networks = _freeze_networks(networks)
        self._check_pins(networks)
        self._pending_networks = networks
        return True

    @staticmethod
    def _check_inet(link, period, kind, host, path, port, status, server, timeout, failures):
        """The internet probe's settings, as the C checks them (ValueError); the DNS server as
        a 4-tuple."""
        for methods in (_DNS_METHODS, _HTTP_METHODS):
            if sum(1 for name in methods if getattr(link, name, None) is not None) not in (0, 2):
                raise ValueError("the link has part of " + " / ".join(methods))
        if kind not in (INET_DNS, INET_HTTP):
            raise ValueError("inet_kind is INET_DNS or INET_HTTP")
        if not 0 <= period <= _MAX_TIMER_MS:
            raise ValueError("inet_period_ms from 0 (off) to 2^28 ms")
        try:
            server = tuple(server)
        except TypeError:
            server = ()
        if len(server) != 4 or not all(type(b) is int and 0 <= b <= 255 for b in server):
            raise ValueError("inet_dns_server is 4 ints from 0 to 255")
        if not period:
            return server
        if not inet_host_valid(host, kind):
            raise ValueError("inet_host: a host name, or for INET_HTTP a dotted IPv4 address")
        if not 0 < timeout < period or not 1 <= failures <= 255:
            raise ValueError("with the internet probe on: inet_timeout_ms from 1 to below the "
                             "period, inet_failures from 1 to 255")
        if kind == INET_HTTP and (not inet_path_valid(path) or not 1 <= port <= 65535 or
                                  not 100 <= status <= 599):
            raise ValueError("INET_HTTP: inet_path from \"/\", inet_port 1 to 65535, "
                             "inet_status 100 to 599")
        methods = _HTTP_METHODS if kind == INET_HTTP else _DNS_METHODS
        if getattr(link, methods[0], None) is None:
            raise ValueError("the internet probe with a link that can't run it")
        return server

    def _check_pins(self, networks):
        if not self._can_join_bssid and any(entry[2] is not None for entry in networks):
            raise ValueError("a BSSID pin on a link that can't join a BSSID")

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

    def get_network_state(self, index):
        """Network index's failed joins in a row and cooldown: a dict with failures, cooling
        and cooldown_left_ms; None unless 0 <= index < the number of networks."""
        if not 0 <= index < len(self._networks):
            return None
        now = self._clock_at(self._now())
        slot = self._slot_of(index)
        cooling = slot is not None and slot[2] and slot[5] > now
        return {"failures": slot[1] if slot is not None else 0, "cooling": cooling,
                "cooldown_left_ms": slot[5] - now if cooling else 0}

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
            "health_on": self.health_period_ms != 0,
            "cooldown_on": self.cooldown_ms != 0,
            "networks_cooling": sum(1 for slot in self._slots
                                    if slot[0] != _SLOT_FREE and slot[2] and slot[5] > now),
            "history_capacity": self._history_capacity, "history_count": self._history_count,
            "roam_on": self._roam_on(),
            "inet_on": self.inet_period_ms != 0, "inet_state": self._inet_state,
            "inet_code": self._inet_code,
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
        # A roam's JOINING sets these; every other transition clears them
        roam_failed = self._roam_join and event_id == EVENT_FAILED
        self._roam_join = False
        self._roam_join_owed = False
        if from_state == CONNECTED:
            # The internet state is unknown outside CONNECTED: no event (DISCONNECTED says it)
            counters["disconnects"] += 1
            self._health_leave()
            self._roam_leave()
            self._inet_leave()
            self._inet_state = INTERNET_UNKNOWN
        if event_id == EVENT_JOINING:
            # The network the join started on (the same one in list order), tried in this
            # round; a plain retry is used up. A roam's (reason ROAMING) remembers the network
            # it left, and owes its join_bssid() until the old association has gone.
            counters["join_attempts"] += 1
            if reason == ROAMING:
                counters["roams"] += 1
                self._roam_join = True
                self._roam_join_owed = True
                self._roam_from = self._network_index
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
            self._health_enter(tick)  # the first probe a period from now
            self._roam_enter(tick)    # roaming's first checks
            self._inet_enter(tick)    # the internet probe at the first poll that reads UP
            self._new_round()  # a new round, this network tried in it
            self._mark(self._network_index)
            self._slot_reset(self._network_index, True)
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
            if not roam_failed and self._count_failure(from_state, reason, now):
                counters["cooldowns"] += 1
            moves = from_state == JOINING or reason == NO_TRAFFIC
            if roam_failed:
                # A failed roam, never counted towards a cooldown: its target is skipped by
                # the next roam scans, and the next join is a plain retry of the network it
                # left, by SSID (or its pin), as after a drop
                self._roam_avoid = self._join_bssid
                self._roam_avoid_scans = _ROAM_AVOID_SCANS
                self._network_index = self._roam_from
                if self._rounds():
                    self._order_next = self._roam_from
                    self._plain_retry = True
            elif self._rounds():
                # In rounds the next join chooses: list order would go on from _order_next,
                # and a failure after a connection (not NO_TRAFFIC) retries this network.
                # STARTING's and SCANNING's leave _order_next.
                index = self._network_index
                if moves:
                    self._order_next = (index + 1) % len(self._networks)
                elif from_state in (CONNECTED, RECOVERING):
                    self._order_next = index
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
            self._slots_restart_clear()  # a hung driver's timeouts say little of the networks
        elif event_id == EVENT_INTERFACE_OFF:
            self._new_round()
        elif event_id == EVENT_STOPPED:
            # Stopped: the next start() begins with a fresh backoff and escalation count
            self._backoff_n = 0
            self._restartable = 0
            self._traffic_unproven = False
            self._network_index = 0  # the next start() begins with the first network
            self._order_next = 0
            self._slots_clear()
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
        # The events, built, numbered and kept in the history before any callback, as the C
        # core does under its lock: the edge first, then what happened
        edge = None
        if from_state == CONNECTED:
            edge = Event(EVENT_DISCONNECTED, reason, raw, ssid=ssid_before)
            self._record(edge, now)
        event = Event(event_id, reason, raw, retry_ms,
                      self._connection if event_id == EVENT_CONNECTED else 0,
                      self.ssid if event_id in (EVENT_STARTED, EVENT_NETWORK_CHANGED,
                                                EVENT_JOINING)
                      else ssid_before,
                      self._join_bssid if event_id == EVENT_JOINING else None)
        self._record(event, now)
        # Read once, as the C core does: a callback that unsets itself during DISCONNECTED
        # still gets the rest of this transition's events, and none after
        cb = self._event_cb
        if cb is not None:
            if edge is not None:
                cb(edge)
            cb(event)

    def _notice(self, event_id, raw):
        """Raise EVENT_INTERNET_UP or _DOWN with the probe's code raw: no state entered, the
        internet state set, the event numbered and kept in the history, then the callback."""
        now = self._clock_at(self._now())
        self._inet_state = INTERNET_OK if event_id == EVENT_INTERNET_UP else INTERNET_DOWN
        event = Event(event_id, NONE, raw, 0, self._connection, self.ssid)
        self._record(event, now)
        cb = self._event_cb
        if cb is not None:
            cb(event)

    def _record(self, event, now):
        """Number event (counters["events"]) and, with a history, keep a copy of it at the
        long clock's now in the next slot, the oldest overwritten when it is full."""
        number = (self.counters["events"] + 1) & _NUMBER_MASK
        self.counters["events"] = number
        event.number = number
        if self._history_capacity:
            self._history[self._history_next] = {
                "number": number, "at_ms": now, "id": event.id, "reason": event.reason,
                "raw": event.raw, "retry_ms": event.retry_ms, "connection": event.connection,
                "ssid": event.ssid, "bssid": event.bssid,
            }
            self._history_next = (self._history_next + 1) % self._history_capacity
            if self._history_count < self._history_capacity:
                self._history_count += 1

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
            self._slots_clear()  # the indices change
            self._pending_networks = None

    # ---- The choice of network (the C owlink_select.c) ----

    def _rounds(self):
        """Joins go in rounds: a policy other than SELECT_ORDER, prefer_last, or cooldowns."""
        return self.select != SELECT_ORDER or self.prefer_last or self.cooldown_ms != 0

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

    def _cooling_now(self, now):
        """The networks in a cooldown at now (none with cooldowns off)."""
        if not self.cooldown_ms:
            return ()
        count = len(self._networks)
        return {slot[0] for slot in self._slots if slot[0] < count and slot[2] and slot[5] > now}

    def _is_available(self, cooling, index):
        return not self._is_tried(index) and index not in cooling

    def _available_count(self, cooling):
        return sum(1 for i in range(len(self._networks)) if self._is_available(cooling, i))

    def _last_applies(self, cooling):
        last = self._last_connected
        return (self.prefer_last and last is not None and last < len(self._networks) and
                self._is_available(cooling, last))

    def _scan_policy(self):
        return self.select in (SELECT_STRONGEST, SELECT_SEEN)

    def _first_available(self, cooling, start):
        """The first available network at or after start, wrapping."""
        count = len(self._networks)
        index = start % count
        n = 0
        while n < count and not self._is_available(cooling, index):
            index = (index + 1) % count
            n += 1
        return index

    def _soonest_cooling(self):
        """Every untried network cooling: the one whose cooldown ends soonest (ties: the
        earlier in the list); none untried: _order_next."""
        best = None
        for slot in self._slots:
            if slot[0] < len(self._networks) and slot[2] and not self._is_tried(slot[0]):
                if best is None or (slot[5], slot[0]) < (best[5], best[0]):
                    best = slot
        return self._order_next % len(self._networks) if best is None else best[0]

    def _pinned_entry(self, entry, index, pin):
        """Scan entry is pinned network index's access point: its pin, the SSID the
        network's or hidden."""
        return bytes(entry["bssid"]) == pin and entry["ssid"] in (self._networks[index][0], "")

    def _bssid_entry(self, entry, index):
        """Scan entry is an access point of network index a join can target by BSSID: the
        network's SSID, a usable BSSID, open or secured as the network is ("" either).
        scan_bssid's rule, and roaming's."""
        ssid, password, _ = self._networks[index]
        if password is None:
            open_ok = entry["open"]
        elif password == "":
            open_ok = True
        else:
            open_ok = not entry["open"]
        return entry["ssid"] == ssid and _bssid_usable(entry["bssid"]) and open_ok

    def _entry_is(self, entry, index):
        """Whether scan entry is an eligible access point of network index: its pinned BSSID
        (the SSID the network's, or hidden); with scan_bssid one a join can target, open or
        secured as the network is ("" either); else the same SSID."""
        pin = self._networks[index][2]
        if pin is not None:
            return self._pinned_entry(entry, index, pin)
        if self.scan_bssid:
            return self._bssid_entry(entry, index)
        return entry["ssid"] == self._networks[index][0]

    def _roam_entry(self, cooling, entry, index, current):
        """Scan entry of network index is a roam candidate: of the network in use unless it is
        pinned; with ROAM_LIST also of another network not cooling (a pinned one only through
        its pin); never the current access point, nor a failed roam's target while its scans
        last."""
        pin = self._networks[index][2]
        if index == self._network_index:
            eligible = pin is None and self._bssid_entry(entry, index)
        elif self.roam_scope == ROAM_LIST and index not in cooling:
            eligible = (self._pinned_entry(entry, index, pin) if pin is not None
                        else self._bssid_entry(entry, index))
        else:
            eligible = False
        bssid = bytes(entry["bssid"])
        return (eligible and bssid != current and
                not (self._roam_avoid_scans and bssid == self._roam_avoid))

    def _select_roam(self, rssi, current, now):
        """After a roam scan: the strongest candidate reading at least roam_margin_db above
        rssi (ties: the earlier network, then the earlier entry), set as the join's target;
        False when none."""
        cooling = self._cooling_now(now)
        floor = rssi + self.roam_margin_db
        best = None
        best_index = 0
        i = 0
        while i < _SELECT_ENTRIES_MAX:
            entry = self.link.scan_entry(i)
            if entry is None:
                break
            for n in range(len(self._networks)):
                if (self._roam_entry(cooling, entry, n, current) and entry["rssi_dbm"] >= floor
                        and (best is None or entry["rssi_dbm"] > best["rssi_dbm"] or
                             (entry["rssi_dbm"] == best["rssi_dbm"] and n < best_index))):
                    best = entry
                    best_index = n
            i += 1
        if best is None:
            return False
        self._join_index = best_index
        self._join_bssid = bytes(best["bssid"])
        self._join_channel = best["channel"]
        return True

    def _target(self, index, use_scan):
        """The join's target for network index: its pin, or with scan_bssid its strongest
        eligible entry; the channel from that entry when use_scan and it was seen."""
        pin = self._networks[index][2]
        best = None
        if use_scan and (pin is not None or self.scan_bssid):
            i = 0
            while i < _SELECT_ENTRIES_MAX:
                entry = self.link.scan_entry(i)
                if entry is None:
                    break
                if self._entry_is(entry, index) and (best is None or
                                                     entry["rssi_dbm"] > best["rssi_dbm"]):
                    best = entry
                i += 1
        self._join_channel = best["channel"] if best is not None else 0
        if pin is not None:
            self._join_bssid = pin
        elif best is not None:
            self._join_bssid = bytes(best["bssid"])
        else:
            self._join_bssid = None

    def _from_scan(self, cooling, by_signal):
        """Over the scan's results, each read once: among the available networks seen
        (through their eligible entries), the strongest (ties: the earlier) or the earliest;
        none seen: the first available."""
        best = None
        best_rssi = 0
        i = 0
        while i < _SELECT_ENTRIES_MAX:
            entry = self.link.scan_entry(i)
            if entry is None:
                break
            for n in range(len(self._networks)):
                if not self._is_available(cooling, n) or not self._entry_is(entry, n):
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
        return self._first_available(cooling, 0) if best is None else best

    def _prepare_choice(self, now):
        """Before a choice: a new round when none is available, unless every network is
        cooling and some is still untried (the soonest-ending of those goes next)."""
        if self._rounds() and not self._plain_retry:
            cooling = self._cooling_now(now)
            if self._available_count(cooling) == 0:
                all_cooling = len(cooling) == len(self._networks)
                if not all_cooling or self._untried_count() == 0:
                    self._new_round()

    def _wants_scan(self, now):
        # With scan_bssid even one candidate is worth a scan (its strongest access point), and
        # a prefer_last pick still takes its target from it. Without, two available networks.
        cooling = self._cooling_now(now)
        if self.scan_bssid:
            worth = self._untried_count() >= 1
        else:
            worth = not self._last_applies(cooling) and self._available_count(cooling) >= 2
        return (self._rounds() and not self._plain_retry and self._scan_policy() and
                self._can_scan and self._round_scan == _ROUND_SCAN_NONE and worth)

    def _next_network(self, now):
        """The network to join next, and its target in _join_bssid / _join_channel."""
        chooses = self._rounds() and not self._plain_retry
        cooling = self._cooling_now(now)
        if not chooses:
            index = self._network_index  # a plain retry ignores cooldowns: it just connected
        elif self._available_count(cooling) == 0:
            index = self._soonest_cooling()
        elif self._last_applies(cooling):
            index = self._last_connected
        elif self._scan_policy() and self._round_scan == _ROUND_SCAN_DONE:
            index = self._from_scan(cooling, self.select == SELECT_STRONGEST)
        else:
            index = self._first_available(cooling, self._order_next)
        self._target(index, chooses and self._round_scan == _ROUND_SCAN_DONE)
        return index

    # ---- The cooldown slots (the C owlink_select.c), written only with cooldowns on ----

    def _slot_of(self, index):
        for slot in self._slots:
            if slot[0] == index:
                return slot
        return None

    @staticmethod
    def _slot_free(slot):
        slot[0] = _SLOT_FREE
        slot[1] = 0
        slot[2] = False
        slot[3] = False
        slot[4] = False
        slot[5] = 0

    def _slot_take(self, index, now):
        """Network index's slot: its own, or a free one, else the slot not cooling at now with
        the fewest failures, else the one whose cooldown ends soonest (ties: the lower)."""
        slot = self._slot_of(index)
        if slot is None:
            slot = self._slot_of(_SLOT_FREE)
            if slot is None:
                idle = [s for s in self._slots if not s[2] or s[5] <= now]
                if idle:
                    slot = min(idle, key=lambda s: s[1])
                else:
                    slot = min(self._slots, key=lambda s: s[5])
            self._slot_free(slot)
            slot[0] = index
        return slot

    def _count_failure(self, from_state, reason, now):
        """A FAILED counted against _network_index when it counts (a join that didn't
        connect, not the driver's error, or NO_TRAFFIC); True when it started a cooldown."""
        no_traffic = from_state == CONNECTED and reason == NO_TRAFFIC
        if not self.cooldown_ms or not ((from_state == JOINING and reason != DRIVER_ERROR) or
                                        no_traffic):
            return False
        slot = self._slot_take(self._network_index, now)
        slot[4] = reason in _RESTARTABLE
        if no_traffic:
            slot[3] = True
        slot[1] += 1
        if slot[1] < self.cooldown_failures:
            return False
        slot[1] = 0
        slot[2] = True
        slot[5] = now + self.cooldown_ms
        return True

    def _slot_reset(self, index, connected):
        """Network index connected (connected; not after NO_TRAFFIC) or proved traffic."""
        if self.cooldown_ms:
            slot = self._slot_of(index)
            if slot is not None and not (connected and slot[3]):
                self._slot_free(slot)

    def _slots_restart_clear(self):
        if self.cooldown_ms:
            for slot in self._slots:
                if slot[0] != _SLOT_FREE and slot[4]:
                    self._slot_free(slot)

    def _slots_clear(self):
        if self.cooldown_ms:
            for slot in self._slots:
                self._slot_free(slot)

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

    def _join_or_scan(self, tick):
        """A join is due: a scan first when the policy wants one and the link starts it
        (SCANNING), else the join of the network chosen now. A scan that couldn't start leaves
        the round in list order."""
        now = self._clock_at(tick)
        self._prepare_choice(now)
        if not self._wants_scan(now):
            self._begin_join(now)
        elif self.link.scan_start():
            self._transition(EVENT_SCANNING)
        else:
            self._round_scan = _ROUND_SCAN_UNUSED
            self._begin_join(now)

    def _begin_join(self, now):
        self._join_index = self._next_network(now)
        ssid, password, _ = self._networks[self._join_index]
        if self._join_bssid is not None:
            started = self.link.join_bssid(ssid, password, self._join_bssid, self._join_channel)
        else:
            started = self.link.join(ssid, password)
        self._transition(EVENT_JOINING)
        if not started:
            self.link.leave()
            self._fail(DRIVER_ERROR, 0)

    @staticmethod
    def _failed_reason(reading, joining):
        reason = reading[1]
        if reason in (NONE, ROAMING) or not 0 <= reason < len(REASON_NAMES):
            return CONNECT_FAILED if joining else LINK_LOST
        if joining and reason == LINK_LOST:
            return CONNECT_FAILED  # no link existed yet
        return reason

    def _join_timeout_reason(self, reading):
        if reading[0] == LINK_NO_IP:
            return DHCP_TIMEOUT
        if reading[1] not in (NONE, ROAMING):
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
            self._step_connected(tick)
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
            self._join_or_scan(tick)
        elif self._elapsed(tick) >= self.start_timeout_ms:
            self._fail(DRIVER_ERROR, reading[2])
        return False

    def _join_elapsed(self, tick):
        """Ms a join has run at tick: since JOINING was entered, or for a roam's join since
        its join_bssid() call."""
        if self._roam_join:
            return max(0, self._ticks_diff(tick, self._roam_join_tick))
        return self._elapsed(tick)

    def _roam_join_now(self):
        """A roam's owed join: join_bssid() to the target _select_roam() chose, its timeout
        timed from the call's return; one that can't start is a driver error, as any join's."""
        self._roam_join_owed = False
        ssid, password, _ = self._networks[self._join_index]
        started = self.link.join_bssid(ssid, password, self._join_bssid, self._join_channel)
        self._roam_join_tick = self._now()
        if not started:
            self.link.leave()
            self._fail(DRIVER_ERROR, 0)

    def _step_joining(self, tick):
        reading = self.link.read()
        if self._roam_join_owed:
            # A roam's join waits while the link reads LINK_LEAVING, at most leave_timeout_ms
            # after the commit; no other row applies before its call
            if not self._join_waits(reading, self._elapsed(tick)):
                self._roam_join_now()
            return
        reading = self._leaving_is_down(reading)
        link = reading[0]
        if link == LINK_UP:
            self._transition(EVENT_CONNECTED)
        elif link == LINK_FAILED:
            self.link.leave()
            self._fail(self._failed_reason(reading, True), reading[2])
        elif self._join_elapsed(tick) >= self.join_timeout_ms:
            self.link.leave()
            self._fail(self._join_timeout_reason(reading), reading[2])
        elif link == LINK_OFF:
            self._fail(DRIVER_ERROR, reading[2])

    def _traffic_proven(self):
        """Traffic proven on this connection (the application's OK, or a probe's pass): after
        a NO_TRAFFIC failure the escalation starts over, the failed health probes count from 0
        (the internet probe's count is its own), and the network's count and cooldown are
        cleared."""
        if self._traffic_unproven:
            self._traffic_unproven = False
            self._restartable = 0
        self._probe_fails = 0
        self._slot_reset(self._network_index, False)

    def _step_connected(self, tick):
        reading = self._leaving_is_down(self.link.read())
        link = reading[0]
        # Right after the read, before the driver's rows, in this order: the application's
        # OK (a report made during the read counts), the internet probe's result, then the
        # health probe's. An OK or a pass proves this connection whatever the reading; a
        # NO_TRAFFIC or a limit counts only when the link reads UP.
        if self._take_traffic_report(_TRAFFIC_OK):
            self._traffic_proven()
        inet = self._inet_read(tick)
        if inet == _INET_READ_PASS:
            self._traffic_proven()
        health = self._health_read(tick)
        if health == _HEALTH_OK:
            self._traffic_proven()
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
        elif (self._take_traffic_report(_TRAFFIC_NO_TRAFFIC) or health == _HEALTH_LIMIT or
              inet == _INET_READ_LIMIT):
            # UP, but the application's check or a probe's limit saw no traffic: rejoin
            self.link.leave()
            self._fail(NO_TRAFFIC, 0)
        else:
            # UP, staying: a notice when the internet state changed, then roaming's check,
            # then the probes due, health then internet (never while a roam scan runs)
            if self._inet_wanted != INTERNET_UNKNOWN and self._inet_wanted != self._inet_state:
                self._notice(EVENT_INTERNET_UP if self._inet_wanted == INTERNET_OK
                             else EVENT_INTERNET_DOWN, self._inet_code)
            if self._roam_step(tick):
                # Roaming chose a stronger access point (the join's target is set): leave,
                # then JOINING with ROAMING, its join_bssid() owed until the old association
                # went
                self.link.leave()
                self._transition(EVENT_JOINING, ROAMING)
            elif not self._roam_scanning:
                self._health_start(tick)
                self._inet_start(tick)

    # ---- Roaming (the C owlink_roam.c) ----

    def _roam_on(self):
        return self.roam_rssi_dbm != 0 or self.roam_scan_ms != 0

    def _roam_enter(self, tick):
        """CONNECTED entered: each trigger's first due a period from tick."""
        self._roam_leave()
        self._roam_check_tick = tick
        self._roam_period_tick = tick

    def _roam_leave(self):
        """CONNECTED left: a roam scan forgotten (the link abandons it on leave() or join())."""
        self._roam_scanning = False
        self._roam_asked = False
        self._roam_weak = 0
        self._roam_retry_on = False
        self._roam_min_on = False

    def _roam_ask(self, tick):
        """A roam scan asked for: the rest of roam_scan_min_ms since the latest roam scan,
        read once from the long clock, then timed on the ticks."""
        if self._roam_asked:
            return
        self._roam_asked = True
        if self._roam_last_scan_ms is not None:
            left = self.roam_scan_min_ms - (self._clock_at(tick) - self._roam_last_scan_ms)
            if left > 0:
                self._roam_min_on = True
                self._roam_min_tick = tick
                self._roam_min_left = left

    def _roam_held(self, tick):
        """A hold on the scan asked for still runs: roam_scan_min_ms, a refused start's retry,
        or a health or internet probe in flight (a scan can delay its reply). Holds that
        passed are dropped."""
        if self._roam_min_on and not (0 <= self._ticks_diff(tick, self._roam_min_tick) <
                                      self._roam_min_left):
            self._roam_min_on = False
        if self._roam_retry_on and not (0 <= self._ticks_diff(tick, self._roam_retry_tick) <
                                        self._roam_retry_ms):
            self._roam_retry_on = False
        return self._roam_min_on or self._roam_retry_on or self._probing or self._inet_probing

    def _roam_start(self, tick):
        """Start the roam scan (stamped after scan_start() returns), the next periodic one a
        period after it; a refused start is retried a check later (the poll period with only
        the periodic trigger on), still asked for."""
        if self.link.scan_start():
            start = self._now()
            self._roam_scanning = True
            self._roam_asked = False
            self._roam_weak = 0
            self._roam_retry_on = False
            self._roam_min_on = False
            self._roam_scan_tick = start
            self._roam_period_tick = start
            self._roam_last_scan_ms = self._clock_at(start)
            self.counters["roam_scans"] += 1
        else:
            self._roam_retry_on = True
            self._roam_retry_tick = tick
            self._roam_retry_ms = self.roam_check_ms if self.roam_rssi_dbm else self.poll_period_ms

    def _roam_decide(self, tick):
        """After a scan that reported SCAN_DONE: the current RSSI and BSSID (without either no
        move), then _select_roam()'s candidate. Each decision counts down the avoided BSSID."""
        info = self.link.info()
        rssi = info.get("rssi")
        bssid = info.get("bssid")
        move = False
        if rssi is not None and bssid:
            move = self._select_roam(rssi, bytes(bssid), self._clock_at(tick))
        if self._roam_avoid_scans > 0:
            self._roam_avoid_scans -= 1
        return move

    def _roam_step(self, tick):
        """Roaming's check on a poll that reads UP and makes no other transition: True when a
        move is chosen. A scan in progress first; else the weak-signal read when due (an RSSI
        below roam_rssi_dbm twice in a row asks for a scan), the periodic trigger, and a scan
        asked for once no hold remains."""
        if not self._roam_on():
            return False
        if self._roam_scanning:
            scan = self.link.scan_poll()
            if scan == SCAN_DONE:
                self._roam_scanning = False
                return self._roam_decide(tick)
            if scan == SCAN_FAILED or not (0 <= self._ticks_diff(tick, self._roam_scan_tick) <
                                           self.scan_timeout_ms):
                self._roam_scanning = False  # failed, or timed out: no move
            return False
        if self.roam_rssi_dbm and not (0 <= self._ticks_diff(tick, self._roam_check_tick) <
                                       self.roam_check_ms):
            rssi = self.link.info().get("rssi")
            if rssi is not None and rssi < self.roam_rssi_dbm:
                if self._roam_weak < 255:
                    self._roam_weak += 1
            else:
                self._roam_weak = 0
            if self._roam_weak >= _ROAM_WEAK_READS:
                self._roam_ask(tick)
            self._roam_check_tick = tick
        if self.roam_scan_ms and not (0 <= self._ticks_diff(tick, self._roam_period_tick) <
                                      self.roam_scan_ms):
            self._roam_ask(tick)
            self._roam_period_tick = tick
        if self._roam_asked and not self._roam_held(tick):
            self._roam_start(tick)
        return False

    def _connected_left(self, tick):
        """Ms to the earliest of roaming's next deadline and the probes' (held while a roam
        scan runs); poll_period_ms when none has one sooner, at most _INET_POLL_MS while an
        internet probe runs."""
        diff = self._ticks_diff
        left = self.poll_period_ms
        if self._roam_on():
            if self._roam_scanning:
                left = min(left, self.scan_timeout_ms - diff(tick, self._roam_scan_tick))
            else:
                if self.roam_rssi_dbm:
                    left = min(left, self.roam_check_ms - diff(tick, self._roam_check_tick))
                if self.roam_scan_ms:
                    left = min(left, self.roam_scan_ms - diff(tick, self._roam_period_tick))
                if self._roam_asked:
                    # The scan asked for starts at the latest of its holds
                    hold = None
                    if self._roam_min_on:
                        hold = self._roam_min_left - diff(tick, self._roam_min_tick)
                    if self._roam_retry_on:
                        h = self._roam_retry_ms - diff(tick, self._roam_retry_tick)
                        hold = h if hold is None else max(hold, h)
                    if self._probing:
                        h = self.health_timeout_ms - diff(tick, self._probe_tick)
                        hold = h if hold is None else max(hold, h)
                    if self._inet_probing:
                        h = self.inet_timeout_ms - diff(tick, self._inet_probe_tick)
                        hold = h if hold is None else max(hold, h)
                    if hold is not None:
                        left = min(left, hold)
        if self.health_period_ms and not self._roam_scanning:
            if self._probing:
                left = min(left, self.health_timeout_ms - diff(tick, self._probe_tick))
            else:
                left = min(left, self.health_period_ms - diff(tick, self._health_tick))
        if self.inet_period_ms and not self._roam_scanning:
            if self._inet_probing:
                left = min(left, self.inet_timeout_ms - diff(tick, self._inet_probe_tick),
                           _INET_POLL_MS)
            else:
                left = min(left, self._inet_wait - diff(tick, self._inet_tick))
        return left

    # ---- The health probes (the C owlink_health.c) ----

    def _health_enter(self, tick):
        self._probing = False
        self._health_tick = tick
        self._probe_fails = 0

    def _health_leave(self):
        self._probing = False
        self._probe_fails = 0

    def _health_read(self, tick):
        """The probe in flight, read before its timeout applies (a probe that finished keeps
        its result): _HEALTH_OK, _HEALTH_LIMIT at health_failures in a row, or _HEALTH_NONE."""
        if not self._probing:
            return _HEALTH_NONE
        probe = self.link.probe_read()
        if probe == PROBE_OK:
            self._probing = False
            self._health_tick = tick
            self._probe_fails = 0
            return _HEALTH_OK
        waited = self._ticks_diff(tick, self._probe_tick)
        if probe == PROBE_FAILED or not 0 <= waited < self.health_timeout_ms:
            self._probing = False
            self._health_tick = tick
            self.counters["probe_failures"] += 1
            if self._probe_fails < 255:
                self._probe_fails += 1
            if self._probe_fails >= self.health_failures:
                return _HEALTH_LIMIT
        return _HEALTH_NONE

    def _health_start(self, tick):
        """A probe when due; one that can't be sent is skipped, tried again a period later.
        Its start is stamped after probe_start() returns."""
        if not self.health_period_ms or self._probing:
            return
        if 0 <= self._ticks_diff(tick, self._health_tick) < self.health_period_ms:
            return
        if self.link.probe_start(self.health_target, self.health_timeout_ms):
            self._probing = True
            self._probe_tick = self._now()
            self.counters["probes"] += 1
        else:
            self._health_tick = tick
            self.counters["probes_skipped"] += 1

    # ---- The internet probe (the C owlink_inet.c) ----

    def _inet_enter(self, tick):
        """CONNECTED entered: the first probe due at once, no result, the count at 0."""
        self._inet_leave()
        self._inet_tick = tick
        self._inet_wait = 0

    def _inet_leave(self):
        """CONNECTED left: the probe forgotten (the link abandons it), no result, the count
        reset."""
        self._inet_probing = False
        self._inet_fails = 0
        self._inet_wanted = INTERNET_UNKNOWN

    def _inet_read(self, tick):
        """The probe in flight, read before its timeout applies (a probe that ended keeps its
        result): _INET_READ_PASS, _INET_READ_LIMIT (inet_failures in a row with inet_rejoin),
        else _INET_READ_NONE (inet_failures in a row without it: the state DOWN)."""
        if not self._inet_probing:
            return _INET_READ_NONE
        http = self.inet_kind == INET_HTTP
        probe, code = self.link.http_read() if http else self.link.dns_read()
        timed_out = probe == PROBE_RUNNING and not (
            0 <= self._ticks_diff(tick, self._inet_probe_tick) < self.inet_timeout_ms)
        if probe == PROBE_RUNNING and not timed_out:
            return _INET_READ_NONE
        self._inet_probing = False
        self._inet_tick = tick
        self._inet_wait = self.inet_period_ms
        self._inet_code = INET_NO_ANSWER if timed_out else code
        if probe == PROBE_OK and code == (self.inet_status if http else 0):
            self._inet_fails = 0
            self._inet_wanted = INTERNET_OK
            return _INET_READ_PASS
        self.counters["inet_failures"] += 1
        if self._inet_fails < 255:
            self._inet_fails += 1
        if self._inet_fails >= self.inet_failures:
            if self.inet_rejoin:
                return _INET_READ_LIMIT
            self._inet_wanted = INTERNET_DOWN  # the probes go on
        return _INET_READ_NONE

    def _inet_start(self, tick):
        """A probe when due; one that can't start is skipped, tried again a period later. Its
        start is stamped after the link's call returns."""
        if not self.inet_period_ms or self._inet_probing:
            return
        if 0 <= self._ticks_diff(tick, self._inet_tick) < self._inet_wait:
            return
        if self.inet_kind == INET_HTTP:
            started = self.link.http_start(self.inet_dns_server, self.inet_host, self.inet_path,
                                           self.inet_port, self.inet_timeout_ms)
        else:
            started = self.link.dns_start(self.inet_dns_server, self.inet_host,
                                          self.inet_timeout_ms)
        if started:
            self._inet_probing = True
            self._inet_probe_tick = self._now()
            self.counters["inet_probes"] += 1
        else:
            self._inet_tick = tick
            self._inet_wait = self.inet_period_ms
            self.counters["inet_skipped"] += 1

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
            self._join_or_scan(tick)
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
            self._begin_join(self._clock_at(tick))
        elif scan == SCAN_FAILED or self._elapsed(tick) >= self.scan_timeout_ms:
            self._round_scan = _ROUND_SCAN_UNUSED
            self._begin_join(self._clock_at(tick))

    def _next_wait(self, tick, join_deferred):
        """The poll period or next deadline, using the leave timeout if a join was deferred."""
        state = self._state
        if state == STARTING:
            timeout = self.leave_timeout_ms if join_deferred else self.start_timeout_ms
        elif state == JOINING and self._roam_join_owed:
            timeout = self.leave_timeout_ms  # the owed join's leave deadline
        elif state == JOINING and self._roam_join:
            return max(0, min(self.poll_period_ms, self.join_timeout_ms - self._join_elapsed(tick)))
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
        elif state == CONNECTED and (self.health_period_ms or self._roam_on() or
                                     self.inet_period_ms):
            # Roaming's next deadline, or the probes' (their timeouts, or the next probes)
            return max(0, self._connected_left(tick))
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
    bssid = info.get("bssid")
    if bssid:
        lines.append("BSSID       : " + ":".join("%02x" % b for b in bssid))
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
    if st["health_on"]:
        lines.append("Health      : %d probes, %d failed, %d skipped" % (
            counters["probes"], counters["probe_failures"], counters["probes_skipped"]))
    if st["cooldown_on"]:
        lines.append("Cooldown    : %d cooling, %d cooldowns" % (
            st["networks_cooling"], counters["cooldowns"]))
    if st["roam_on"]:
        lines.append("Roaming     : %d roams, %d scans" % (counters["roams"],
                                                         counters["roam_scans"]))
    if st["inet_on"]:
        lines.append("Internet    : %s, %d probes, %d failed, %d skipped" % (
            _inet_state_text(wifi, st), counters["inet_probes"], counters["inet_failures"],
            counters["inet_skipped"]))
    if st["state"] == BACKOFF:
        retry = st["next_retry_ms"]
        lines.append("Next retry  : in %d.%d s" % (retry // 1000, (retry % 1000) // 100))
    return lines


_INET_CODE_TEXT = {INET_NO_ANSWER: "no answer", INET_NO_ADDRESS: "no address",
                   INET_BAD_RESPONSE: "bad response"}


def _inet_state_text(wifi, st):
    """The Internet line's state: unknown, or OK / down with the latest result's kind and
    code (-1 to -3 by name)."""
    if st["inet_state"] == INTERNET_UNKNOWN:
        return "unknown"
    code = st["inet_code"]
    return "%s (%s %s)" % ("OK" if st["inet_state"] == INTERNET_OK else "down",
                           "HTTP" if wifi.inet_kind == INET_HTTP else "DNS",
                           _INET_CODE_TEXT.get(code, str(code)))


def _history_line(e):
    """An entry's line: its number and age, the event and its network, then what applies."""
    age = e["age_ms"]
    line = "#%d %d.%d s ago: %s %s" % (e["number"], age // 1000, (age % 1000) // 100,
                                       EVENT_NAMES[e["id"]], e["ssid"])
    if e["bssid"] is not None:
        line += " (" + ":".join("%02x" % b for b in e["bssid"]) + ")"
    if e["reason"] != NONE:
        if e["id"] in (EVENT_FAILED, EVENT_DISCONNECTED):
            line += ", %s (code %d)" % (REASON_NAMES[e["reason"]], e["raw"])
        else:
            line += ", " + REASON_NAMES[e["reason"]]
    if e["id"] == EVENT_CONNECTED:
        line += ", connection %d" % e["connection"]
    if e["id"] in (EVENT_INTERNET_UP, EVENT_INTERNET_DOWN):
        line += ", code %d" % e["raw"]
    if e["id"] == EVENT_FAILED:
        retry = e["retry_ms"]
        line += ", retry in %d.%d s" % (retry // 1000, (retry % 1000) // 100)
    return line


def history_lines(wifi):
    """The event history as text lines, the same as the C owlink_history_lines(): a header,
    then one line per event kept, oldest first (no lock lines: MicroPython has no lock)."""
    st = wifi.status()
    if not st["history_capacity"]:
        return ["History     : off"]
    events = st["counters"]["events"]
    count = st["history_count"]
    lines = ["History     : %d of %d events" % (count, events)]
    first = (events - count) & _NUMBER_MASK
    after = first
    while True:
        entry = wifi.get_history(after)
        if entry is None or ((entry["number"] - first - 1) & _NUMBER_MASK) >= count:
            break
        lines.append(_history_line(entry))
        after = entry["number"]
    return lines
