"""Tests for the MicroPython WiFi connection manager (../micropython/owlink.py).

Every row of ../SCENARIOS.md that MicroPython has is a test here named by its ID, the same
as in test_owlink.c: a scenario that changes goes into both. The manager runs on a
fake clock that wraps at 2^30 ms (the ticks period of rp2 and ESP32) and a fake link; the
link classes run against fake WLANs.

Run with any MicroPython (the unix or windows port), from this folder:

    micropython test_owlink.py
"""

import sys

_HERE = __file__.rsplit("/", 1)[0] if "/" in __file__ else "."
sys.path.append(_HERE + "/../micropython")
import owlink as w  # noqa: E402

PERIOD = 1 << 30  # the fake ticks period
_HALF = PERIOD // 2
DAY_MS = 86400000


def fake_ticks_diff(a, b):
    return ((a - b + _HALF) % PERIOD) - _HALF


class Clock:
    def __init__(self, start):
        self.t = start % PERIOD
        self.calls = 0

    def now(self):
        self.calls += 1
        return self.t

    def add(self, ms):
        self.t = (self.t + ms) % PERIOD


class FakeLink:
    """A scripted link: read() returns `reading`; the calls go into the shared log."""

    def __init__(self, log):
        self.log = log
        self.reading = (w.LINK_DOWN, w.NONE, 0)
        self.join_ok = True
        self.joins = 0
        self.leaves = 0
        self.restarts = 0
        self.reads = 0
        self.on_read = None  # called after each read, as a port call the test can hook
        self.on_leave = None  # called in each leave()
        self.on_join = None   # called in each join()
        self.joined = []     # the (ssid, password) of each join, in order

    def join(self, ssid, password):
        self.joins += 1
        self.joined.append((ssid, password))
        self.log.append("join")
        if self.on_join is not None:
            self.on_join()
        return self.join_ok

    def leave(self):
        self.leaves += 1
        self.log.append("leave")
        if self.on_leave is not None:
            self.on_leave()

    def read(self):
        self.reads += 1
        if self.on_read is not None:
            self.on_read()
        return self.reading

    def radio_restart(self):
        self.restarts += 1
        self.log.append("restart")

    def info(self):
        return {"ip": "192.168.1.23", "rssi": -54, "channel": None}


class FakeScanLink(FakeLink):
    """FakeLink with the optional scan: its results, what scan_poll() answers, and whether
    scan_start() starts one."""

    def __init__(self, log):
        super().__init__(log)
        self.scan_results = []
        self.scan_start_ok = True
        self.scan_answer = w.SCAN_DONE
        self.scan_starts = 0

    def add(self, ssid, rssi):
        self.scan_results.append({"ssid": ssid, "bssid": bytes([0, 0, 0, 0, 0,
                                                                len(self.scan_results)]),
                                  "rssi_dbm": rssi, "channel": 6, "open": False})

    def scan_start(self):
        self.scan_starts += 1
        self.log.append("scan")
        return self.scan_start_ok

    def scan_poll(self):
        return self.scan_answer

    def scan_entry(self, index):
        if index < len(self.scan_results):
            return dict(self.scan_results[index])
        return None


class Rig:
    """A manager on the fake clock and link, recording its transitions."""

    def __init__(self, start=1000, link=None, networks=None, scan=False, probe=False,
                 clock=None, **config):
        self.log = []
        self.clock = Clock(start) if clock is None else clock  # a link's own clock, shared
        if link is None and probe:
            link = FakeProbeLink(self.log, self.clock)
        elif link is None:
            link = FakeScanLink(self.log) if scan else FakeLink(self.log)
        self.link = link
        self.rand = 0
        self.events = []  # the Events, each with .tick: the fake clock when it came
        self.stop_in_cb = False
        self.unset_cb_in_disconnected = False
        self.set_network_in_leave = None          # leave() requests this network
        self.set_network_in_disconnected = None   # the DISCONNECTED callback does
        self.report_in_link = False       # link.read() reports no traffic (the next number)
        self.report_ok_in_link = False    # link.read() reports traffic OK (once)
        self.set_network_in_join = None   # link.join() requests this network
        self.report_in_connected = False  # the CONNECTED callback reports no traffic
        self.reports_recorded = 0         # how many of those injected reports were recorded
        if networks is None:
            self.mgr = w.OWLink(self.link, "TestNet", "secret-pass", now_ms=self.clock.now,
                                ticks_diff=fake_ticks_diff, rand32=self._rand32, **config)
        else:
            self.mgr = w.OWLink(self.link, now_ms=self.clock.now, ticks_diff=fake_ticks_diff,
                                rand32=self._rand32, networks=networks, **config)
        self.mgr.set_event_cb(self._on_event)
        if isinstance(self.link, FakeLink):
            self.link.on_read = self._on_read
            self.link.on_leave = self._on_leave
            self.link.on_join = self._on_join

    def _on_leave(self):
        if self.set_network_in_leave is not None:
            assert self.mgr.set_network(self.set_network_in_leave)
            self.set_network_in_leave = None

    def _on_read(self):
        if self.report_in_link and self.mgr.report_no_traffic(self.mgr._connection + 1):
            self.reports_recorded += 1
        if self.report_ok_in_link:
            self.report_ok_in_link = False
            if self.mgr.report_traffic_ok(self.mgr._connection):
                self.reports_recorded += 1

    def _on_join(self):
        if self.set_network_in_join is not None:
            assert self.mgr.set_network(self.set_network_in_join)
            self.set_network_in_join = None

    def _rand32(self):
        return self.rand

    def _on_event(self, event):
        event.tick = self.clock.t
        event.probe_failures = self.mgr.counters["probe_failures"]
        self.events.append(event)
        self.log.append("cb:" + w.EVENT_NAMES[event.id])
        if self.stop_in_cb and event.id == w.EVENT_CONNECTED:
            self.mgr.stop()
        if self.unset_cb_in_disconnected and event.id == w.EVENT_DISCONNECTED:
            self.mgr.set_event_cb(None)
        if (self.report_in_connected and event.id == w.EVENT_CONNECTED and
                self.mgr.report_no_traffic(event.connection)):
            self.reports_recorded += 1
        if self.set_network_in_disconnected is not None and event.id == w.EVENT_DISCONNECTED:
            assert self.mgr.set_network(self.set_network_in_disconnected)
            self.set_network_in_disconnected = None

    def set_link(self, link, reason=w.NONE, raw=0):
        self.link.reading = (link, reason, raw)

    def advance(self, ms):
        """Run the manager for ms of fake time, polling whenever it is due."""
        left = ms
        while left > 0:
            wait = self.mgr.poll()
            assert wait <= self.mgr.poll_period_ms
            step = min(wait or 1, left)
            self.clock.add(step)
            left -= step
        self.mgr.poll()

    def status(self):
        return self.mgr.status()

    def state(self):
        return self.mgr.status()["state"]

    def counter(self, name):
        return self.mgr.status()["counters"][name]

    def last_event(self):
        return self.events[-1]

    def first_event(self, event_id):
        for event in self.events:
            if event.id == event_id:
                return event
        return None

    def ms_between(self, id_a, id_b):
        """Fake ms from the first event id_a to the first event id_b."""
        return fake_ticks_diff(self.first_event(id_b).tick, self.first_event(id_a).tick)

    def logged(self, *entries):
        """True when the log holds these entries in a row."""
        n = len(entries)
        return any(tuple(self.log[i:i + n]) == entries for i in range(len(self.log) - n + 1))

    def run_failures(self, n):
        target = self.counter("failures") + n
        guard = 0
        while self.counter("failures") < target and guard < 100000:
            self.advance(50)
            guard += 1

    def run_restarts(self, restarts):
        guard = 0
        while self.link.restarts < restarts and guard < 100000:
            self.advance(50)
            guard += 1

    def join_now(self):
        """start(), the interface up: JOINING."""
        self.mgr.start()
        self.set_link(w.LINK_DOWN)
        self.advance(100)

    def connect_now(self):
        """start(), the interface up, then the link UP: CONNECTED."""
        self.join_now()
        self.set_link(w.LINK_UP)
        self.advance(100)

    def run_days(self, days):
        """Polled once a day."""
        for _ in range(days):
            self.clock.add(DAY_MS)
            self.mgr.poll()


# ---- Core scenarios ----

def test_S01_start_and_connect():
    r = Rig()
    assert r.state() == w.IDLE
    r.join_now()
    assert r.state() == w.JOINING
    assert r.link.joins == 1
    r.set_link(w.LINK_UP)
    r.advance(100)
    assert r.state() == w.CONNECTED and r.mgr.is_connected()
    assert [e.id for e in r.events] == [w.EVENT_STARTED, w.EVENT_JOINING, w.EVENT_CONNECTED]
    assert r.counter("join_attempts") == 1
    assert r.counter("join_successes") == 1
    assert r.counter("failures") == 0


def test_S02_interface_off_at_start():
    r = Rig()
    r.mgr.start()
    r.set_link(w.LINK_OFF)
    r.advance(4900)
    assert r.state() == w.STARTING
    r.advance(200)
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == w.DRIVER_ERROR
    assert r.ms_between(w.EVENT_STARTED, w.EVENT_FAILED) == 5000
    assert r.link.joins == 0 and r.link.leaves == 0


def test_S03_join_cannot_start():
    r = Rig()
    r.link.join_ok = False
    r.join_now()
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == w.DRIVER_ERROR
    assert r.logged("join", "cb:JOINING", "leave", "cb:FAILED")
    assert r.link.leaves == 1


def test_S04_join_failure_with_reason():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == w.AUTH_FAILED
    assert r.status()["last_raw"] == 202
    ev = r.last_event()
    assert (ev.id, ev.reason, ev.raw) == (w.EVENT_FAILED, w.AUTH_FAILED, 202)
    assert r.link.leaves == 1


def test_S05_drop_before_join_finished():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.LINK_LOST, 2)
    r.advance(60)
    assert r.status()["last_reason"] == w.CONNECT_FAILED
    assert r.last_event().reason == w.CONNECT_FAILED


def check_join_timeout(link, shown, expected):
    r = Rig()
    r.join_now()
    r.set_link(link, shown)
    r.advance(25000)
    assert r.first_event(w.EVENT_FAILED).reason == expected
    assert r.ms_between(w.EVENT_JOINING, w.EVENT_FAILED) == 20000
    assert r.link.leaves == 1


def test_S06_join_timeouts():
    check_join_timeout(w.LINK_NO_IP, w.NONE, w.DHCP_TIMEOUT)
    check_join_timeout(w.LINK_JOINING, w.NONE, w.JOIN_TIMEOUT)
    check_join_timeout(w.LINK_DOWN, w.NONE, w.JOIN_TIMEOUT)
    check_join_timeout(w.LINK_JOINING, w.AP_NOT_FOUND, w.AP_NOT_FOUND)


def test_S07_interface_off_while_joining():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_OFF)
    r.advance(60)
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == w.DRIVER_ERROR
    assert r.link.leaves == 0


def test_S08_driver_rejoin():
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    assert r.state() == w.RECOVERING
    assert (r.last_event().id, r.last_event().reason) == (w.EVENT_LINK_INTERRUPTED, w.LINK_LOST)
    r.set_link(w.LINK_UP, w.NONE, 3)
    r.advance(60)
    assert r.state() == w.CONNECTED
    assert r.counter("disconnects") == 1
    assert r.counter("failures") == 0
    assert r.counter("join_successes") == 1


def test_S09_address_lost():
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    assert r.state() == w.RECOVERING
    assert (r.last_event().id, r.last_event().reason) == (w.EVENT_LINK_INTERRUPTED, w.IP_LOST)


def test_S10_recovery_timeout():
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(25000)
    assert r.first_event(w.EVENT_FAILED).reason == w.RECOVERY_TIMEOUT
    assert r.ms_between(w.EVENT_LINK_INTERRUPTED, w.EVENT_FAILED) == 20000
    assert r.link.leaves == 1


def check_drop(link, reason, expected, leaves):
    r = Rig()
    r.connect_now()
    r.set_link(link, reason, 7)
    r.advance(60)
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == expected
    assert r.link.leaves == leaves
    assert r.counter("disconnects") == 1


def test_S11_drops_while_connected():
    check_drop(w.LINK_DOWN, w.NONE, w.LINK_LOST, 1)
    check_drop(w.LINK_FAILED, w.AUTH_FAILED, w.AUTH_FAILED, 1)
    check_drop(w.LINK_OFF, w.NONE, w.DRIVER_ERROR, 0)

    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == w.LINK_LOST
    assert r.link.leaves == 1


def test_S12_backoff_progression():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.run_failures(7)
    delays = [e.retry_ms for e in r.events if e.id == w.EVENT_FAILED][:7]
    assert delays == [500, 1000, 2000, 4000, 8000, 15000, 15000], delays

    # Connected: the backoff starts over
    r.set_link(w.LINK_UP)
    r.advance(40000)
    assert r.state() == w.CONNECTED
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.last_event().retry_ms == 500


def check_jitter(rand, expected):
    r = Rig()
    r.rand = rand
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    assert r.last_event().retry_ms == expected


def test_S13_jitter_bounds():
    check_jitter(0, 500)
    check_jitter(1000, 1500)
    check_jitter(1001, 500)


def test_S14_escalation():
    r = Rig(join_timeout_ms=1000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)

    r.run_failures(4)
    r.run_restarts(1)
    assert r.link.restarts == 1
    assert r.counter("failures") == 5
    assert r.counter("radio_restarts") == 1
    assert r.logged("restart", "cb:RADIO_RESTARTED")
    assert r.state() == w.STARTING
    r.advance(60)
    assert r.state() == w.JOINING

    r.run_restarts(2)
    assert r.counter("failures") == 10

    # Connected: the count starts over, so the next restart comes after 5 more failures
    r.set_link(w.LINK_UP, w.NONE, 3)
    r.advance(40000)
    assert r.state() == w.CONNECTED
    failures = r.counter("failures")
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)  # RECOVERING, then RECOVERY_TIMEOUT and JOIN_TIMEOUTs
    r.run_failures(4)
    assert r.link.restarts == 2
    r.run_restarts(3)
    assert r.link.restarts == 3
    assert r.counter("failures") - failures == 5


def test_S14_connect_resets_count():
    # Restartable failures before a connection don't count after it: 3, connected, then the
    # restart only after the 5th since (part of S14)
    r = Rig(join_timeout_ms=1000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(3)
    r.set_link(w.LINK_UP, w.NONE, 3)
    r.advance(40000)
    assert r.state() == w.CONNECTED
    r.set_link(w.LINK_DOWN)  # LINK_LOST: not counted
    r.advance(60)
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(5)
    assert r.link.restarts == 0
    r.run_restarts(1)
    assert r.link.restarts == 1
    assert r.counter("failures") == 9


def test_S15_no_escalation():
    r = Rig(join_timeout_ms=1000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(3)
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.run_failures(4)
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    r.run_failures(3)
    r.set_link(w.LINK_FAILED, w.CONNECT_FAILED, 4)
    r.run_failures(3)
    assert r.link.restarts == 0
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(2)
    assert r.link.restarts == 0
    r.run_restarts(1)
    assert r.link.restarts == 1
    assert r.counter("failures") == 15

    # restart_after_failures 0: never, however many restartable failures
    r = Rig(join_timeout_ms=1000, restart_after_failures=0)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(12)
    assert r.counter("failures") == 12
    assert r.link.restarts == 0


def test_S16_backoff_ends_with_interface_off():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    r.set_link(w.LINK_OFF)
    r.advance(600)
    assert r.state() == w.STARTING
    assert r.logged("cb:FAILED", "cb:INTERFACE_OFF")
    assert r.link.joins == 1
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.state() == w.JOINING
    assert r.link.joins == 2


def test_S17_requests():
    # Connected: stop()
    r = Rig()
    r.connect_now()
    r.mgr.stop()
    r.advance(60)
    assert r.state() == w.IDLE
    assert r.link.leaves == 1

    # Running: start() changes nothing
    r = Rig()
    r.connect_now()
    events = len(r.events)
    r.mgr.start()
    r.advance(200)
    assert r.state() == w.CONNECTED
    assert len(r.events) == events

    # Idle: start(); stop() before a poll stays idle
    r = Rig()
    r.mgr.start()
    r.mgr.stop()
    r.advance(200)
    assert r.state() == w.IDLE
    assert not r.events

    # Connected: stop(); start() before a poll stays connected
    r = Rig()
    r.connect_now()
    r.mgr.stop()
    r.mgr.start()
    r.advance(200)
    assert r.state() == w.CONNECTED
    assert r.link.leaves == 0

    # stop() from the callback: carried out at the next due poll
    r = Rig()
    r.stop_in_cb = True
    r.connect_now()
    assert r.state() == w.IDLE
    assert r.logged("cb:CONNECTED", "leave", "cb:DISCONNECTED", "cb:STOPPED")


def test_S18_poll_rate():
    r = Rig()
    r.connect_now()
    assert r.mgr.poll() == 50  # the last poll ran at this clock: not due
    reads, now_calls = r.link.reads, r.clock.calls
    r.clock.add(10)
    wait = r.mgr.poll()
    assert r.link.reads == reads
    assert r.clock.calls == now_calls + 1
    assert wait == 40  # the remaining time

    # wake(): the next poll runs at once (the link read), and only that one
    r.clock.add(5)
    r.mgr.wake()
    r.set_link(w.LINK_DOWN)
    assert r.mgr.poll() == 50
    assert r.link.reads == reads + 1
    assert r.state() == w.BACKOFF
    reads = r.link.reads
    r.clock.add(1)
    r.mgr.poll()
    assert r.link.reads == reads  # the wake was taken
    r = Rig()
    r.connect_now()

    # In BACKOFF with 30 ms left, the wait is 30
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.state() == w.BACKOFF
    assert r.last_event().retry_ms == 500
    r.clock.t = (r.last_event().tick + 470) % PERIOD
    assert r.mgr.poll() == 30


def test_S19_clock_wrap():
    r = Rig(start=PERIOD - 5000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(25000)
    assert r.first_event(w.EVENT_FAILED).reason == w.JOIN_TIMEOUT
    assert r.ms_between(w.EVENT_JOINING, w.EVENT_FAILED) == 20000
    assert r.first_event(w.EVENT_FAILED).tick < 30000  # after the wrap

    # At the largest valid backoff, +100% jitter reaches half a ticks period.
    # The deadline still expires there, or later if the port is still leaving.
    quarter = PERIOD // 4
    for link_status in (w.LINK_DOWN, w.LINK_LEAVING):
        r = Rig(start=PERIOD - 100, poll_period_ms=quarter, backoff_base_ms=quarter,
                backoff_max_ms=quarter, jitter_pct=100, leave_timeout_ms=quarter)
        r.rand = _HALF
        r.link.join_ok = False
        r.mgr.start()
        r.clock.add(r.mgr.poll())
        assert r.mgr.poll() == quarter
        assert r.last_event().retry_ms == _HALF
        r.link.join_ok = True
        r.set_link(link_status)
        r.clock.add(quarter)
        assert r.mgr.poll() == quarter
        assert r.link.joins == 1
        r.clock.add(quarter)
        wait = r.mgr.poll()
        if link_status == w.LINK_LEAVING:
            assert wait == quarter
            assert r.link.joins == 1
            r.clock.add(quarter)
            r.mgr.poll()
        assert r.link.joins == 2
        assert r.state() == w.JOINING


def make(ssid="TestNet", password=None, **config):
    """A manager on the fake clock (CPython has no time.ticks_ms())."""
    return w.OWLink(FakeLink([]), ssid, password, now_ms=Clock(1000).now,
                    ticks_diff=fake_ticks_diff, **config)


def rejects(ssid="TestNet", password=None, **config):
    try:
        make(ssid, password, **config)
    except ValueError:
        return True
    return False


def test_S20_init_and_config():
    m = make()
    assert (m.poll_period_ms, m.start_timeout_ms, m.join_timeout_ms, m.recovery_timeout_ms,
            m.backoff_base_ms, m.backoff_max_ms, m.jitter_pct,
            m.restart_after_failures, m.leave_timeout_ms, m.select, m.prefer_last,
            m.scan_timeout_ms, m.health_period_ms, m.health_timeout_ms, m.health_failures,
            m.health_target, m.scan_bssid) == \
        (50, 5000, 20000, 20000, 1000, 30000, 50, 5, 300, w.SELECT_ORDER, False, 10000, 0,
         5000, 2, (0, 0, 0, 0), False)
    assert (m.cooldown_ms, m.cooldown_failures) == (0, 3)
    assert (m.inet_period_ms, m.inet_kind, m.inet_host, m.inet_path, m.inet_port,
            m.inet_status, m.inet_dns_server, m.inet_timeout_ms, m.inet_failures,
            m.inet_rejoin) == (0, w.INET_DNS, None, None, 80, 204, (0, 0, 0, 0), 5000, 2, False)
    st = m.status()
    assert (st["history_capacity"], st["history_count"], st["counters"]["events"]) == (0, 0, 0)
    assert (st["inet_on"], st["inet_state"], st["inet_code"]) == (False, w.INTERNET_UNKNOWN, 0)
    assert st["counters"]["inet_probes"] == 0
    assert not rejects(leave_timeout_ms=0)        # no wait
    assert rejects(leave_timeout_ms=-1)
    assert rejects(leave_timeout_ms=(1 << 28) + 1)
    for name in ("poll_period_ms", "start_timeout_ms", "join_timeout_ms",
                 "recovery_timeout_ms", "backoff_base_ms"):
        assert rejects(**{name: 0}), name
    assert rejects(backoff_base_ms=40000)
    assert rejects(jitter_pct=101)
    assert not rejects(restart_after_failures=0)
    # MicroPython: the timers run on ticks_diff(), so at most 2^28 ms
    assert not rejects(join_timeout_ms=1 << 28, backoff_max_ms=1 << 28)
    for name in ("poll_period_ms", "start_timeout_ms", "join_timeout_ms",
                 "recovery_timeout_ms", "backoff_max_ms"):
        assert rejects(**{name: (1 << 28) + 1}), name

    class NoRead:
        def join(self, ssid, password):
            return True

        def leave(self):
            pass

        def radio_restart(self):
            pass

        def info(self):
            return {}

    for link, ssid in ((FakeLink([]), None), (None, "TestNet"), (NoRead(), "TestNet")):
        try:
            w.OWLink(link, ssid)
            assert False, "accepted: %r, %r" % (link, ssid)
        except ValueError:
            pass

    # Credentials: a str SSID of 1 to 32 UTF-8 bytes, a str password of at most 64 (or None)
    assert rejects("")
    assert not rejects("S")
    assert not rejects("a" * 32)
    assert rejects("a" * 33)
    assert not rejects("é" * 16)        # 32 bytes in UTF-8
    assert rejects("é" * 16 + "a")      # 33 bytes
    assert not rejects(password="p" * 64)
    assert rejects(password="p" * 65)
    assert not rejects(password="")
    assert rejects(b"TestNet")
    assert rejects(5)
    assert rejects(password=b"secret-pass")
    assert rejects("Test\x00Net")                # a NUL: C strings can't hold it
    assert rejects(password="secret\x00pass")

    # networks: a list of 1 to 255 valid (ssid, password) pairs, instead of ssid and password
    def rejects_networks(networks, ssid=None, password=None):
        try:
            w.OWLink(FakeLink([]), ssid, password, now_ms=Clock(1000).now,
                     ticks_diff=fake_ticks_diff, networks=networks)
        except ValueError:
            return True
        return False

    assert not rejects_networks([("NetA", "pass-a"), ("NetB", None)])
    assert not rejects_networks((("NetA", None),))
    assert not rejects_networks([("N%d" % i, None) for i in range(255)])
    assert rejects_networks([("N%d" % i, None) for i in range(256)])
    assert rejects_networks([])
    assert rejects_networks(5)
    assert rejects_networks(["ab"])                 # a string is not a pair
    assert rejects_networks([("NetA",)])
    assert rejects_networks([("NetA", None, "x")])
    assert rejects_networks([("NetA", None, None, None)])     # 4 items
    assert rejects_networks([("NetA", None, bytes([2, 0, 0, 0, 0, 1]))])  # no join_bssid
    assert rejects_networks([(None, None)])
    assert rejects_networks([("a" * 33, None)])
    assert rejects_networks([("NetA", "p" * 65)])
    assert rejects_networks([("NetA", None)], ssid="TestNet")
    assert rejects_networks([("NetA", None)], password="secret-pass")
    # Frozen: changing the caller's list or its entries later changes nothing
    nets = [["NetA", "pass-a"], ["NetB", "pass-b"]]
    m = w.OWLink(FakeLink([]), now_ms=Clock(1000).now, ticks_diff=fake_ticks_diff,
                 networks=nets)
    nets[0][0] = "Changed"
    nets.append(["NetC", None])
    assert m.ssid == "NetA"
    assert m.status()["network_count"] == 2


def test_S21_lock_and_callback_order():
    # MicroPython has no lock; the order checks here and in S03, S14 and S17
    r = Rig()
    r.join_now()
    assert r.logged("join", "cb:JOINING")


def test_S22_own_leave_not_a_failure():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    r.set_link(w.LINK_DOWN)
    r.advance(400)
    assert r.state() == w.BACKOFF
    assert r.counter("failures") == 1
    r.advance(200)
    assert r.state() == w.JOINING
    assert r.counter("failures") == 1


def test_S23_long_states():
    days60 = 60 * DAY_MS
    r = Rig(start=PERIOD - 5000)
    r.connect_now()
    assert r.state() == w.CONNECTED
    before = r.status()["time_in_state_ms"]
    r.run_days(60)
    assert r.state() == w.CONNECTED
    assert r.status()["time_in_state_ms"] == before + days60

    r.set_link(w.LINK_DOWN)
    r.advance(50)
    assert r.state() == w.BACKOFF
    # The long clock is past MicroPython's small ints (2^30) by now; the backoff's timer
    # counts only its own ms, which stay small (no allocation per poll on a board)
    assert r.mgr._clock_ms >= 1 << 30
    assert r.mgr._in_state_ms < 1 << 30
    assert r.mgr._elapsed(r.clock.now()) < 1 << 30
    r.mgr.stop()
    r.advance(50)
    assert r.state() == w.IDLE
    before = r.status()["time_in_state_ms"]
    age = r.status()["failure_age_ms"]
    r.run_days(60)
    assert r.status()["time_in_state_ms"] == before + days60
    assert r.status()["failure_age_ms"] == age + days60


def check_event(ev, event_id, reason=w.NONE, raw=0, retry_ms=0):
    assert ev is not None, w.EVENT_NAMES[event_id]
    assert (ev.id, ev.reason, ev.raw, ev.retry_ms) == (event_id, reason, raw, retry_ms), \
        (w.EVENT_NAMES[ev.id], ev.reason, ev.raw, ev.retry_ms)


def test_S24_events():
    # Two networks with SELECT_STRONGEST on the scanning link, so the first join comes after a
    # scan (TestNet is seen, NetB isn't)
    r = Rig(join_timeout_ms=1000, restart_after_failures=1, scan=True,
            networks=[("TestNet", "secret-pass"), ("NetB", None)], select=w.SELECT_STRONGEST)
    r.link.add("TestNet", -40)
    r.connect_now()
    assert len(r.events) == 4
    check_event(r.events[0], w.EVENT_STARTED)
    check_event(r.events[1], w.EVENT_SCANNING)
    check_event(r.events[2], w.EVENT_JOINING)
    check_event(r.events[3], w.EVENT_CONNECTED)

    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    check_event(r.events[4], w.EVENT_DISCONNECTED, w.IP_LOST)
    check_event(r.last_event(), w.EVENT_LINK_INTERRUPTED, w.IP_LOST)
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.AUTH_FAILED, 202, 500)

    # AUTH_FAILED doesn't escalate; the JOIN_TIMEOUT after it does (restart after 1)
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_restarts(1)
    assert r.link.restarts == 1
    check_event(r.first_event(w.EVENT_RADIO_RESTARTED), w.EVENT_RADIO_RESTARTED)
    assert r.logged("restart", "cb:RADIO_RESTARTED")

    # A failure that doesn't escalate, then the interface off when the backoff ends (after
    # the restart the round starts over: SCANNING, then JOINING)
    r.advance(110)
    assert r.state() == w.JOINING
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    r.set_link(w.LINK_OFF)
    r.advance(5000)
    check_event(r.first_event(w.EVENT_INTERFACE_OFF), w.EVENT_INTERFACE_OFF)

    # A change of networks while running
    assert r.mgr.set_network("NetB")
    r.advance(60)
    check_event(r.last_event(), w.EVENT_NETWORK_CHANGED)

    r.mgr.stop()
    r.advance(60)
    check_event(r.last_event(), w.EVENT_STOPPED)

    # Every transition's event came (the internet probe's notices: S58); every name
    for event_id in range(w.EVENT_INTERNET_UP):
        assert r.first_event(event_id) is not None, w.EVENT_NAMES[event_id]
    assert w.EVENT_NAMES == ("STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED", "FAILED",
                             "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED",
                             "NETWORK_CHANGED", "SCANNING", "INTERNET_UP", "INTERNET_DOWN")


def test_S25_disconnected():
    # Each exit from CONNECTED: one DISCONNECTED just before the transition's own event, with
    # its reason and raw; leaving RECOVERING raises none (the link was already down)
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    assert r.logged("cb:CONNECTED", "cb:DISCONNECTED", "cb:LINK_INTERRUPTED")
    check_event(r.events[3], w.EVENT_DISCONNECTED, w.LINK_LOST)
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.logged("cb:LINK_INTERRUPTED", "leave", "cb:FAILED")

    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    assert r.logged("cb:CONNECTED", "leave", "cb:DISCONNECTED", "cb:FAILED")
    check_event(r.events[3], w.EVENT_DISCONNECTED, w.AUTH_FAILED, 202)
    check_event(r.events[4], w.EVENT_FAILED, w.AUTH_FAILED, 202, 500)

    r = Rig()
    r.connect_now()
    r.mgr.stop()
    r.advance(60)
    assert r.logged("cb:CONNECTED", "leave", "cb:DISCONNECTED", "cb:STOPPED")
    check_event(r.events[3], w.EVENT_DISCONNECTED)

    # One DISCONNECTED per disconnect, also over many reconnects
    r = Rig()
    r.connect_now()
    for _ in range(5):
        r.set_link(w.LINK_DOWN)
        r.advance(60)
        r.set_link(w.LINK_UP)
        r.advance(40000)
    assert len([e for e in r.events if e.id == w.EVENT_DISCONNECTED]) == 5
    assert r.counter("disconnects") == 5

    # A callback that unsets itself during DISCONNECTED still gets the rest of that
    # transition's events (FAILED), and nothing after
    r = Rig()
    r.connect_now()
    r.unset_cb_in_disconnected = True
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert len(r.events) == 5
    check_event(r.events[3], w.EVENT_DISCONNECTED, w.LINK_LOST)
    check_event(r.events[4], w.EVENT_FAILED, w.LINK_LOST, 0, 500)
    r.advance(2000)
    assert r.state() == w.JOINING
    assert len(r.events) == 5


def test_S26_stop_starts_over():
    # 5 JOIN_TIMEOUTs (a restart due, the backoff grown), stop() during the 5th backoff, then
    # start() and an AUTH_FAILED: the first backoff again, and no restart after it
    r = Rig(join_timeout_ms=1000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(5)
    assert r.state() == w.BACKOFF
    r.mgr.stop()
    r.advance(60)
    assert r.state() == w.IDLE

    r.set_link(w.LINK_DOWN)
    r.mgr.start()
    r.advance(100)
    assert r.state() == w.JOINING
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.AUTH_FAILED, 202, 500)
    r.advance(1000)
    assert r.link.restarts == 0


def no_traffic_cycle(r):
    """Report no traffic on the current connection, see FAILED NO_TRAFFIC with the first
    backoff, then run until CONNECTED again (the link stays UP)."""
    assert r.mgr.report_no_traffic(r.status()["connection"])
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.NO_TRAFFIC, 0, 500)
    r.advance(700)
    assert r.state() == w.CONNECTED


def test_S27_no_traffic_report():
    # A report for the current connection: leave(), DISCONNECTED then FAILED NO_TRAFFIC
    r = Rig()
    r.connect_now()
    conn = r.status()["connection"]
    assert conn == 1
    assert r.first_event(w.EVENT_CONNECTED).connection == conn
    assert r.mgr.report_no_traffic(conn)
    r.advance(60)
    assert r.logged("cb:CONNECTED", "leave", "cb:DISCONNECTED", "cb:FAILED")
    check_event(r.events[3], w.EVENT_DISCONNECTED, w.NO_TRAFFIC)
    check_event(r.events[4], w.EVENT_FAILED, w.NO_TRAFFIC, 0, 500)
    assert r.link.leaves == 1
    assert r.counter("disconnects") == 1
    assert r.counter("failures") == 1
    assert r.counter("failures_by_reason")[w.NO_TRAFFIC] == 1
    assert w.REASON_NAMES[w.NO_TRAFFIC] == "NO_TRAFFIC"

    # The status shows 0 outside CONNECTED; the numbers keep counting across stop() and a
    # change of networks, so an old number never comes back
    r = Rig()
    r.join_now()
    assert r.status()["connection"] == 0
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.status()["connection"] == 1
    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    assert r.state() == w.RECOVERING
    assert r.status()["connection"] == 0
    assert not r.mgr.report_no_traffic(1)
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.state() == w.BACKOFF
    assert r.status()["connection"] == 0
    r.mgr.stop()
    r.advance(60)
    r.connect_now()  # only entries to CONNECTED take a number: the 2nd
    assert r.status()["connection"] == 2
    assert r.mgr.set_network("NetB")
    r.advance(60)
    r.advance(200)
    assert r.state() == w.CONNECTED
    assert r.status()["connection"] == 3
    assert not r.mgr.report_no_traffic(2)

    # Not connected: false, whatever the number
    r = Rig()
    r.join_now()
    assert not r.mgr.report_no_traffic(0)
    assert not r.mgr.report_no_traffic(1)
    assert not r.mgr.report_traffic_ok(1)

    # The JOINING -> CONNECTED race: a report made during the link read that ends JOINING
    # comes before the commit and is false; one from the CONNECTED callback, with the new
    # number, is recorded and carried out at the next due poll
    r = Rig()
    r.join_now()
    r.report_in_link = True
    r.report_in_connected = True
    r.set_link(w.LINK_UP)
    r.advance(60)  # one due poll: JOINING reads UP, CONNECTED
    r.report_in_link = False
    assert r.state() == w.CONNECTED
    assert r.reports_recorded == 1
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.NO_TRAFFIC, 0, 500)
    assert r.counter("failures") == 1

    # An old number after RECOVERING -> CONNECTED (the driver's own rejoin): false
    r = Rig()
    r.connect_now()
    conn = r.status()["connection"]
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    assert r.status()["connection"] == conn + 1
    assert not r.mgr.report_no_traffic(conn)
    assert r.mgr.report_no_traffic(conn + 1)

    # A report, and the link DOWN at the same poll: the driver's row wins (LINK_LOST)
    r = Rig()
    r.connect_now()
    assert r.mgr.report_no_traffic(r.status()["connection"])
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.LINK_LOST, 0, 500)
    assert r.counter("failures_by_reason")[w.NO_TRAFFIC] == 0

    # A report then OK before the poll: the last one wins, no failure
    r = Rig()
    r.connect_now()
    conn = r.status()["connection"]
    assert r.mgr.report_no_traffic(conn)
    assert r.mgr.report_traffic_ok(conn)
    r.advance(1000)
    assert r.state() == w.CONNECTED
    assert r.counter("failures") == 0

    # The number wraps from 0xFFFFFFFF to 1, skipping 0 (the C core's uint32_t)
    r = Rig()
    r.connect_now()
    r.mgr._connection = 0xFFFFFFFF
    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    assert r.status()["connection"] == 1
    assert r.last_event().connection == 1


def test_S28_escalation_by_no_traffic():
    # Each rejoin connects at once: every backoff is the first one, and the 5th NO_TRAFFIC's
    # backoff ends in a radio restart (the reconnects in between don't reset the count)
    r = Rig()
    r.connect_now()
    for _ in range(4):
        no_traffic_cycle(r)
    assert r.link.restarts == 0
    assert r.mgr._restartable == 4
    no_traffic_cycle(r)
    assert r.link.restarts == 1
    assert r.logged("restart", "cb:RADIO_RESTARTED")

    # An OK after the 2nd reconnect resets the count: 5 more are needed
    r = Rig()
    r.connect_now()
    no_traffic_cycle(r)
    no_traffic_cycle(r)
    assert r.mgr.report_traffic_ok(r.status()["connection"])
    r.advance(60)
    assert r.mgr._restartable == 0
    assert not r.mgr._traffic_unproven
    for _ in range(4):
        no_traffic_cycle(r)
    assert r.link.restarts == 0
    no_traffic_cycle(r)
    assert r.link.restarts == 1

    # An OK with nothing unproven changes nothing
    r = Rig()
    r.connect_now()
    assert r.mgr.report_traffic_ok(r.status()["connection"])
    r.advance(1000)
    assert r.state() == w.CONNECTED
    assert len(r.events) == 3
    assert r.mgr._restartable == 0

    # An OK, then IP_LOST at the same poll: the OK is applied before the link is read
    r = Rig()
    r.connect_now()
    no_traffic_cycle(r)
    assert r.mgr._restartable == 1
    assert r.mgr.report_traffic_ok(r.status()["connection"])
    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    assert r.state() == w.RECOVERING
    assert r.mgr._restartable == 0
    assert not r.mgr._traffic_unproven

    # An OK made during the very read that reports NO_IP: recorded, and applied at that poll
    r = Rig()
    r.connect_now()
    no_traffic_cycle(r)
    r.report_ok_in_link = True
    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    assert r.reports_recorded == 1
    assert r.state() == w.RECOVERING
    assert r.mgr._restartable == 0
    assert not r.mgr._traffic_unproven

    # RECOVERING -> CONNECTED keeps traffic_unproven and the count
    r = Rig()
    r.connect_now()
    no_traffic_cycle(r)
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    assert r.mgr._restartable == 1
    assert r.mgr._traffic_unproven


THREE = [("NetA", "pass-a"), ("NetB", "pass-b"), ("NetC", None)]  # test credentials only


def connect_to_netb():
    """Three networks: NetA's join fails, NetB connects (the link UP)."""
    r = Rig(networks=THREE)
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    r.set_link(w.LINK_UP)
    r.advance(700)
    assert r.state() == w.CONNECTED
    assert r.status()["ssid"] == "NetB"
    assert r.last_event().ssid == "NetB"
    return r


def test_S29_several_networks():
    # Join failures move round robin, A, B, C, A, each join with its own pair; FAILED names
    # the network that failed, and the status the one tried next
    order = ("NetA", "NetB", "NetC", "NetA")
    r = Rig(networks=THREE)
    st = r.status()
    assert (st["ssid"], st["network"], st["network_count"], st["failure_ssid"]) == \
        ("NetA", 0, 3, "")
    r.join_now()
    assert r.first_event(w.EVENT_STARTED).ssid == "NetA"
    assert r.first_event(w.EVENT_JOINING).ssid == "NetA"
    for i in range(3):
        r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
        r.advance(60)
        assert r.last_event().id == w.EVENT_FAILED
        assert r.last_event().ssid == order[i]
        assert r.status()["failure_ssid"] == order[i]
        assert r.status()["ssid"] == order[i + 1]
        assert r.status()["network"] == (i + 1) % 3
        r.set_link(w.LINK_DOWN)
        r.advance(2100)
        assert r.last_event().ssid == order[i + 1]
    assert r.link.joined == [("NetA", "pass-a"), ("NetB", "pass-b"), ("NetC", None),
                             ("NetA", "pass-a")]

    # Connected to NetB: a drop retries NetB first
    r = connect_to_netb()
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.LINK_LOST, 0, 500)
    assert r.last_event().ssid == "NetB"
    assert r.events[-2].ssid == "NetB"  # the DISCONNECTED
    r.advance(600)
    assert r.link.joined[-1] == ("NetB", "pass-b")

    # Connected to NetB: a RECOVERY_TIMEOUT retries NetB first
    r = connect_to_netb()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(20100)
    assert r.counter("failures_by_reason")[w.RECOVERY_TIMEOUT] == 1
    r.advance(600)
    assert r.link.joined[-1] == ("NetB", "pass-b")

    # Connected to NetB: NO_TRAFFIC moves on to NetC
    r = connect_to_netb()
    assert r.mgr.report_no_traffic(r.status()["connection"])
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.NO_TRAFFIC, 0, 500)
    assert r.last_event().ssid == "NetB"
    r.advance(600)
    assert r.link.joined[-1] == ("NetC", None)

    # stop() names the network it left; start() begins again with NetA
    r.mgr.stop()
    r.advance(60)
    assert r.last_event().id == w.EVENT_STOPPED
    assert r.last_event().ssid == "NetC"
    assert r.status()["ssid"] == "NetA"
    joins = len(r.link.joined)
    r.mgr.start()
    r.advance(100)
    assert len(r.link.joined) == joins + 1
    assert r.link.joined[-1] == ("NetA", "pass-a")

    # The escalation counts across networks: 5 JOIN_TIMEOUTs on A, B, C, A, B, then the
    # restart
    r = Rig(networks=THREE, join_timeout_ms=1000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(5)
    assert r.link.restarts == 0
    r.run_restarts(1)
    assert r.link.restarts == 1
    assert [s for s, _ in r.link.joined[:5]] == ["NetA", "NetB", "NetC", "NetA", "NetB"]

    # A network that always connects but never carries traffic doesn't hold the manager
    r = Rig(networks=THREE[:2])
    r.connect_now()
    assert r.status()["ssid"] == "NetA"
    no_traffic_cycle(r)
    assert r.status()["ssid"] == "NetB"
    assert r.link.joined[-1] == ("NetB", "pass-b")

    # The SSID is read-only: the networks change only through the API
    try:
        r.mgr.ssid = "Other"
        assert False, "ssid assigned"
    except AttributeError:
        pass


def count_events(r, event_id):
    return len([e for e in r.events if e.id == event_id])


def test_S30_network_change():
    # Connected to TestNet, then set_network(NetB): DISCONNECTED (NONE, TestNet),
    # NETWORK_CHANGED (NetB), one leave(), a join with NetB's pair; the counters kept
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB", "pass-b")
    assert r.status()["network_change_pending"]
    assert r.status()["ssid"] == "TestNet"  # not yet carried out
    r.advance(60)
    assert r.logged("cb:CONNECTED", "leave", "cb:DISCONNECTED", "cb:NETWORK_CHANGED")
    check_event(r.events[3], w.EVENT_DISCONNECTED)
    assert r.events[3].ssid == "TestNet"
    check_event(r.events[4], w.EVENT_NETWORK_CHANGED)
    assert r.events[4].ssid == "NetB"
    assert r.state() == w.STARTING
    assert r.link.leaves == 1
    assert not r.status()["network_change_pending"]
    assert r.status()["ssid"] == "NetB"
    r.advance(200)
    assert r.state() == w.CONNECTED
    assert r.link.joined[-1] == ("NetB", "pass-b")
    assert (r.counter("disconnects"), r.counter("join_attempts"),
            r.counter("join_successes")) == (1, 2, 2)

    # In IDLE without a start: changed at the next due poll, with no event
    r = Rig()
    assert r.mgr.set_network("NetB", "pass-b")
    r.advance(60)
    assert r.events == []
    assert not r.status()["network_change_pending"]
    assert r.status()["ssid"] == "NetB"
    r.join_now()
    assert r.link.joined[0] == ("NetB", "pass-b")

    # start() and a change, both in IDLE: STARTED and JOINING name NetB
    r = Rig()
    assert r.mgr.set_network("NetB", "pass-b")
    r.join_now()
    assert r.first_event(w.EVENT_STARTED).ssid == "NetB"
    assert r.first_event(w.EVENT_JOINING).ssid == "NetB"
    assert count_events(r, w.EVENT_NETWORK_CHANGED) == 0
    assert r.link.joined[0] == ("NetB", "pass-b")

    # stop() and a change: STOPPED names TestNet, and the next start joins NetB
    r = Rig()
    r.connect_now()
    r.mgr.stop()
    assert r.mgr.set_network("NetB", "pass-b")
    r.advance(60)
    assert r.last_event().id == w.EVENT_STOPPED
    assert r.last_event().ssid == "TestNet"
    assert count_events(r, w.EVENT_NETWORK_CHANGED) == 0
    assert r.status()["ssid"] == "NetB"
    r.join_now()
    assert r.link.joined[-1] == ("NetB", "pass-b")

    # NetB then NetC before the poll: the last request wins
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB", "pass-b")
    assert r.mgr.set_network("NetC")
    r.advance(60)
    assert r.last_event().ssid == "NetC"
    r.advance(100)
    assert r.link.joined[-1] == ("NetC", None)

    # NetC requested from inside this poll's leave(): carried out now
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB", "pass-b")
    r.set_network_in_leave = "NetC"
    r.advance(60)
    assert r.last_event().ssid == "NetC"
    assert not r.status()["network_change_pending"]
    assert count_events(r, w.EVENT_NETWORK_CHANGED) == 1

    # NetB requested from inside join() (an ordinary port call, in the STARTING step): it
    # doesn't touch that transition, and waits for the next due poll
    r = Rig()
    r.set_network_in_join = "NetB"
    r.join_now()
    assert r.logged("join", "cb:JOINING", "leave", "cb:NETWORK_CHANGED")
    assert r.first_event(w.EVENT_JOINING).ssid == "TestNet"
    assert r.link.joined[0] == ("TestNet", "secret-pass")
    assert count_events(r, w.EVENT_NETWORK_CHANGED) == 1
    assert r.last_event().ssid == "NetB"

    # The same SSID with a new password: a change like any other; the join gets the new pair
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("TestNet", "new-pass")
    r.advance(60)
    assert r.last_event().id == w.EVENT_NETWORK_CHANGED
    r.advance(200)
    assert r.state() == w.CONNECTED
    assert r.link.joined[-1] == ("TestNet", "new-pass")

    # NetD requested from the DISCONNECTED callback: after the commit, so a second
    # NETWORK_CHANGED at the next due poll
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB", "pass-b")
    r.set_network_in_disconnected = "NetD"
    r.advance(60)
    assert r.last_event().ssid == "NetB"
    assert r.status()["network_change_pending"]
    r.advance(60)
    assert count_events(r, w.EVENT_NETWORK_CHANGED) == 2
    assert r.last_event().ssid == "NetD"
    assert r.counter("disconnects") == 1

    # An invalid request after a valid one: ValueError, and the valid one is carried out
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB", "pass-b")
    for bad in (lambda: r.mgr.set_network(""), lambda: r.mgr.set_network("a" * 33),
                lambda: r.mgr.set_networks([]), lambda: r.mgr.set_networks(["ab"])):
        try:
            bad()
            assert False, "an invalid network accepted"
        except ValueError:
            pass
    r.advance(60)
    assert r.last_event().ssid == "NetB"

    # One network to a list, and a list to one network; the list is copied
    r = Rig()
    r.connect_now()
    nets = [["NetA", "pass-a"], ["NetB", "pass-b"], ["NetC", None]]
    assert r.mgr.set_networks(nets)
    nets[0][0] = "Changed"
    nets.append(["NetD", None])
    r.advance(60)
    assert r.last_event().ssid == "NetA"
    assert r.status()["network_count"] == 3
    assert r.mgr.set_network("Solo")
    r.advance(60)
    assert r.last_event().ssid == "Solo"
    assert r.status()["network_count"] == 1
    r.advance(100)
    assert r.link.joined[-1] == ("Solo", None)

    # A change in BACKOFF with a radio restart due: no restart (the escalation starts over)
    r = Rig(join_timeout_ms=1000)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(5)
    assert r.state() == w.BACKOFF
    assert r.mgr.set_network("NetB", "pass-b")
    r.advance(60)
    assert r.last_event().id == w.EVENT_NETWORK_CHANGED
    assert r.mgr._restartable == 0
    r.run_failures(5)
    assert r.link.restarts == 0
    r.run_restarts(1)
    assert r.link.restarts == 1


def hold_while_leaving(r, ms):
    """Poll whenever due for ms of fake time while the link reads LINK_LEAVING: no join, and
    every poll returns a wait above 0 (no spin)."""
    joins = r.link.joins
    left = ms
    while left > 0:
        wait = r.mgr.poll()
        assert 0 < wait <= r.mgr.poll_period_ms, wait
        step = min(wait, left)
        r.clock.add(step)
        left -= step
    assert r.link.joins == joins


def test_S31_join_waits_for_leaving():
    # A change of networks while connected: leave(), NETWORK_CHANGED, STARTING. The link
    # reads LEAVING: no join for 250 ms, then DOWN, and the join at the next due poll
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB")
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.advance(60)
    assert r.last_event().id == w.EVENT_NETWORK_CHANGED
    joins = r.link.joins
    hold_while_leaving(r, 250)
    assert r.state() == w.STARTING
    r.set_link(w.LINK_DOWN)
    r.advance(50)
    assert r.link.joins == joins + 1
    assert r.state() == w.JOINING

    # LEAVING that never ends: the join once leave_timeout_ms (300) has passed in STARTING
    r = Rig()
    r.connect_now()
    assert r.mgr.set_network("NetB")
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.advance(60)
    joins = r.link.joins
    hold_while_leaving(r, 290)
    r.advance(60)
    assert r.link.joins == joins + 1
    assert r.state() == w.JOINING

    # The interface start timeout isn't the deadline when a join is waiting for a leave
    r = Rig(start_timeout_ms=10, leave_timeout_ms=85)
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.mgr.start()
    assert r.mgr.poll() == 10
    r.clock.add(10)
    assert r.mgr.poll() == 50
    r.clock.add(50)
    assert r.mgr.poll() == 25
    assert r.link.joins == 0
    r.clock.add(25)
    r.mgr.poll()
    assert r.state() == w.JOINING

    # BACKOFF with no delay (jitter 100 %, rand32() 0) after a failure that left the
    # association: retry is due at once; if the first retry sees LEAVING, defer the join
    r = Rig(jitter_pct=100)
    r.connect_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.clock.add(r.mgr.poll_period_ms)
    assert r.mgr.poll() == 0
    assert r.state() == w.BACKOFF
    check_event(r.last_event(), w.EVENT_FAILED, w.AUTH_FAILED, 202, 0)
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    hold_while_leaving(r, 200)
    assert r.state() == w.BACKOFF
    r.set_link(w.LINK_DOWN)
    r.advance(50)
    assert r.state() == w.JOINING

    # With no leave to wait for, a zero backoff retries at the same tick
    r = Rig(jitter_pct=100)
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.clock.add(r.mgr.poll_period_ms)
    assert r.mgr.poll() == 0
    assert r.status()["next_retry_ms"] == 0
    r.set_link(w.LINK_DOWN)
    r.mgr.poll()
    assert r.state() == w.JOINING
    assert r.link.joins == 2

    # leave_timeout_ms 0: no wait at all
    r = Rig(leave_timeout_ms=0)
    r.connect_now()
    assert r.mgr.set_network("NetB")
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.advance(60)
    joins = r.link.joins
    r.advance(60)
    assert r.link.joins == joins + 1

    # LEAVING where no join is due is DOWN: JOINING keeps joining, CONNECTED and RECOVERING
    # lose the link
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.advance(1000)
    assert r.state() == w.JOINING
    assert r.counter("failures") == 0
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.LINK_LOST, 3, 500)
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    r.set_link(w.LINK_LEAVING, w.NONE, 3)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.LINK_LOST, 3, 500)


# ---- Port rules (the C rows M02, M03, M06, M07, M08 and M09 have no MicroPython counterpart) ----

def test_M01_esp_reasons():
    assert w.map_esp_reason(8) == (w.LINK_DOWN, w.NONE)
    for code in (202, 205, 15, 204):
        assert w.map_esp_reason(code) == (w.LINK_FAILED, w.AUTH_FAILED), code
    for code in (201, 210, 211, 212):
        assert w.map_esp_reason(code) == (w.LINK_FAILED, w.AP_NOT_FOUND), code
    assert w.map_esp_reason(203) == (w.LINK_FAILED, w.ASSOC_FAILED)
    for code in (200, 2, 4):
        assert w.map_esp_reason(code) == (w.LINK_FAILED, w.LINK_LOST), code


def test_M04_cyw43_codes():
    assert w.map_cyw43(3, False) == (w.LINK_UP, w.NONE)
    assert w.map_cyw43(2, False) == (w.LINK_NO_IP, w.NONE)
    assert w.map_cyw43(1, False) == (w.LINK_JOINING, w.NONE)
    assert w.map_cyw43(-1, False) == (w.LINK_FAILED, w.ASSOC_FAILED)
    assert w.map_cyw43(-2, False) == (w.LINK_FAILED, w.AP_NOT_FOUND)
    assert w.map_cyw43(-3, False) == (w.LINK_FAILED, w.AUTH_FAILED)
    for code in (0, 7, -9):
        assert w.map_cyw43(code, False) == (w.LINK_DOWN, w.NONE), code


class FakeRp2Wlan:
    """rp2's WLAN: status() is the cyw43 link code."""

    def __init__(self):
        self.code = 0
        self.is_active = True
        self.calls = []

    def active(self, *args):
        if args:
            self.calls.append("active(%s)" % args[0])
            self.is_active = args[0]
            return None
        return self.is_active

    def connect(self, ssid, key, **kwargs):
        self.calls.append("connect")
        self.connect_kwargs = kwargs  # bssid=, channel=
        self.code = 1  # cyw43_wifi_join() sets the join state before it returns

    def disconnect(self):
        self.calls.append("disconnect")
        self.code = 0

    def deinit(self):
        self.calls.append("deinit")

    def status(self, *args):
        if args:
            return -48  # 'rssi'
        return self.code

    def config(self, name):
        return 6  # 'channel'

    def ifconfig(self):
        return ("192.168.1.23", "255.255.255.0", "192.168.1.1", "192.168.1.1")


def test_M05_cyw43_join_tracker():
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan)
    assert link.join("TestNet", "secret-pass")  # armed
    wlan.code = 1
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 0
    assert link.read() == (w.LINK_FAILED, w.CONNECT_FAILED, 0)
    link.leave()  # disarmed
    assert link.read()[0] == w.LINK_DOWN
    link.join("TestNet", "secret-pass")
    wlan.code = 3
    assert link.read()[0] == w.LINK_UP  # disarms
    wlan.code = 0
    assert link.read()[0] == w.LINK_DOWN


# ---- MicroPython only ----

class FakeEsp32Wlan:
    """ESP32's WLAN as MicroPython's network_wlan.c keeps it: the latest disconnect reason
    (cleared only on GOT_IP), connected (GOT_IP), and a requested connect() with its
    reconnect count (reconnects=0 is stored as 1). status() puts them together as the given
    MicroPython version does: from 1.22 on, 201, 202 (also for 205) and, from 1.23, 210 to
    212 show before STAT_CONNECTING, and 8 shows as STAT_IDLE. status('rssi') raises unless
    associated. Setting code is a test's event: 1010 GOT_IP, 1000 idle, a reason a
    disconnect event."""

    def __init__(self, mp=(1, 24)):
        self.mp = mp
        self.reason = 0
        self.connected = False
        self.requested = False
        self.reconnects = 0
        self.associated = False
        self.address = "0.0.0.0"
        self.is_active = True
        self.configured = {}
        # The driver refuses: connect(), disconnect(), active(x) and status('rssi') raise this
        # (OSError for the codes MicroPython names, RuntimeError for the rest)
        self.fails = None
        self.calls = []
        self.code_after_connect = None  # a disconnect event lands right after connect()

    @property
    def code(self):
        return self.status()

    @code.setter
    def code(self, value):
        if value == 1010:
            self.connected = True
            self.reason = 0
        elif value == 1000:
            self.connected = False
            self.requested = False
            self.reason = 0
        else:
            self.disconnect_event(value)

    def disconnect_event(self, reason):
        self.connected = False
        self.reason = reason
        if self.requested:
            self.reconnects += 1  # at the 1 reconnect stored for reconnects=0: no retry

    def _refuse(self):
        if self.fails is not None:
            raise self.fails("Wifi Unknown Error 0xffff")

    def active(self, *args):
        if args:
            self.calls.append("active(%s)" % args[0])
            self._refuse()
            self.is_active = args[0]
            if args[0]:
                self.reconnects = 0  # STA_START
            return None
        return self.is_active

    def config(self, *args, **kwargs):
        self.configured.update(kwargs)
        return 6 if args else None  # 'channel'

    def connect(self, ssid, key, **kwargs):
        self.calls.append("connect")
        self.connect_kwargs = kwargs  # bssid=
        self._refuse()
        self.reconnects = 0
        self.requested = True
        if self.code_after_connect is not None:
            self.disconnect_event(self.code_after_connect)

    def disconnect(self):
        self.calls.append("disconnect")
        self.requested = False  # before the driver call; an association's 8 comes later
        self._refuse()

    def status(self, *args):
        if args:
            self._refuse()
            if not self.associated:
                raise OSError(-1)
            return -60  # 'rssi'
        code = None
        if self.connected:
            code = 1010
        elif self.mp >= (1, 22):
            if self.reason in (201, 202) or (self.mp >= (1, 23) and 210 <= self.reason <= 212):
                code = self.reason
            elif self.reason == 205:
                code = 202
            elif self.reason == 8:
                code = 1000
        if code is None:
            if self.requested and self.reconnects < 1:
                code = 1001
            elif self.reason == 0:
                code = 1000
            else:
                code = self.reason
        return code

    def ifconfig(self):
        return (self.address, "255.255.255.0", "192.168.1.1", "192.168.1.1")


def test_P01_esp32_got_ip_without_address():
    wlan = FakeEsp32Wlan()
    link = w.Esp32Link(wlan)
    assert wlan.configured == {"reconnects": 0}
    wlan.code = 1010  # STAT_GOT_IP
    wlan.associated = True
    assert link.read()[0] == w.LINK_NO_IP
    wlan.address = "192.168.1.23"
    assert link.read()[0] == w.LINK_UP


def test_P02_esp32_previous_code():
    # MicroPython 1.20 and 1.21: connect() shows STAT_CONNECTING until this attempt's own
    # disconnect, so every code after it is this attempt's, the old one's too
    wlan = FakeEsp32Wlan(mp=(1, 21))
    link = w.Esp32Link(wlan)
    wlan.code = 201  # the previous attempt's failure
    assert link.join("TestNet", "secret-pass")
    assert link.read() == (w.LINK_JOINING, w.NONE, 1001)
    wlan.code = 201
    assert link.read() == (w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    assert link.join("TestNet", "secret-pass")
    wlan.code = 202
    assert link.read() == (w.LINK_FAILED, w.AUTH_FAILED, 202)

    # 1.22 and later: the old code shows until GOT_IP or a new disconnect. While it shows it
    # is no news; a new disconnect with another code is this attempt's; after GOT_IP a code
    # is new again
    wlan = FakeEsp32Wlan()
    link = w.Esp32Link(wlan)
    wlan.code = 201
    assert link.join("TestNet", "secret-pass")
    assert link.read() == (w.LINK_JOINING, w.NONE, 201)
    wlan.code = 205  # shown as 202
    assert link.read() == (w.LINK_FAILED, w.AUTH_FAILED, 202)
    assert link.join("TestNet", "secret-pass")
    assert link.read() == (w.LINK_JOINING, w.NONE, 202)
    wlan.code = 1010
    wlan.associated = True
    wlan.address = "192.168.1.23"
    assert link.read()[0] == w.LINK_UP
    wlan.associated = False
    wlan.code = 202
    assert link.read() == (w.LINK_FAILED, w.AUTH_FAILED, 202)

    for mp in ((1, 21), (1, 24)):
        # A code that lands right after connect(), other than the one before: this attempt's
        wlan = FakeEsp32Wlan(mp=mp)
        link = w.Esp32Link(wlan)
        wlan.code = 201
        wlan.code_after_connect = 202
        assert link.join("TestNet", "secret-pass")
        assert link.read() == (w.LINK_FAILED, w.AUTH_FAILED, 202), mp

        # Through the manager: an old AUTH_FAILED, then a driver that never answers. Each
        # join ends in JOIN_TIMEOUT (the code still showing as raw), which escalates: a radio
        # restart after one failure
        wlan = FakeEsp32Wlan(mp=mp)
        wlan.code = 202
        r = Rig(link=w.Esp32Link(wlan), join_timeout_ms=1000, restart_after_failures=1)
        r.mgr.start()
        r.advance(5000)
        failed = r.first_event(w.EVENT_FAILED)
        assert failed.reason == w.JOIN_TIMEOUT, mp
        assert failed.raw == (202 if mp >= (1, 22) else 1001), mp
        assert r.ms_between(w.EVENT_JOINING, w.EVENT_FAILED) == 1000, mp
        assert r.counter("failures_by_reason")[w.AUTH_FAILED] == 0, mp
        assert r.counter("radio_restarts") >= 1, mp
        assert "active(False)" in wlan.calls, mp


def test_P03_esp32_associated_with_previous_code():
    for mp in ((1, 21), (1, 24)):
        wlan = FakeEsp32Wlan(mp=mp)
        wlan.code = 202
        r = Rig(link=w.Esp32Link(wlan))
        r.mgr.start()
        r.advance(100)
        assert r.state() == w.JOINING, mp
        wlan.associated = True
        assert r.link.read()[0] == w.LINK_NO_IP, mp
        r.advance(25000)
        assert r.first_event(w.EVENT_FAILED).reason == w.DHCP_TIMEOUT, mp


def test_P04_rp2_join_ends_without_code():
    wlan = FakeRp2Wlan()
    r = Rig(link=w.Cyw43Link(wlan))
    r.mgr.start()
    r.advance(100)
    assert r.state() == w.JOINING
    wlan.code = 1
    r.advance(100)
    assert r.state() == w.JOINING
    wlan.code = 0
    r.advance(100)
    assert r.state() == w.BACKOFF
    assert r.status()["last_reason"] == w.CONNECT_FAILED


def test_P05_esp32_driver_refuses():
    for error in (OSError, RuntimeError):
        wlan = FakeEsp32Wlan()
        link = w.Esp32Link(wlan)
        wlan.fails = error
        assert not link.join("TestNet", "secret-pass")
        link.leave()
        link.radio_restart()
        assert wlan.calls == ["connect", "disconnect", "active(False)"], wlan.calls
        wlan.associated = True
        assert link.read()[0] == w.LINK_DOWN  # status('rssi') refused: not associated
        assert link.info() == {"ip": None, "rssi": None, "channel": None, "bssid": None}
        wlan.is_active = False
        assert link.read()[0] == w.LINK_OFF

        # Through the manager: a refusing driver never ends poll()
        wlan = FakeEsp32Wlan()
        r = Rig(link=w.Esp32Link(wlan))
        wlan.fails = error
        r.mgr.start()
        r.advance(100)
        assert r.status()["last_reason"] == w.DRIVER_ERROR
        r.mgr.stop()
        r.advance(100)
        assert r.state() == w.IDLE


def test_P06_radio_restart_calls():
    wlan = FakeRp2Wlan()
    w.Cyw43Link(wlan).radio_restart()
    assert wlan.calls == ["deinit", "active(True)"]  # the chip off, then up
    wlan = FakeEsp32Wlan()
    w.Esp32Link(wlan).radio_restart()
    assert wlan.calls == ["active(False)", "active(True)"]


class CYW43(FakeRp2Wlan):
    """Named as MicroPython's cyw43 driver type."""


class WLAN(FakeEsp32Wlan):
    """Named as MicroPython's ESP32 driver type."""


def test_P07_link_choice():
    assert isinstance(w.link_for(None), w.HostLink)
    r = Rig(link=w.link_for(None))
    r.mgr.start()
    r.advance(200)
    assert r.state() == w.CONNECTED
    assert isinstance(w.link_for(CYW43()), w.Cyw43Link)
    assert isinstance(w.link_for(WLAN(), "esp32"), w.Esp32Link)
    for wlan, platform in ((WLAN(), "rp2"), (FakeRp2Wlan(), "rp2")):  # NINA, ESP-Hosted
        try:
            w.link_for(wlan, platform)
            assert False, "an unknown driver accepted"
        except ValueError:
            pass


class ScriptedWifi:
    """A manager stand-in whose poll() returns a scripted wait, 0 included."""

    def __init__(self, waits):
        self.waits = waits
        self.polls = 0

    def poll(self):
        wait = self.waits[self.polls % len(self.waits)]
        self.polls += 1
        return wait


def test_P08_asyncio_run():
    # A plain test (main() calls each test as a function): it drives the coroutines with
    # asyncio.run() and catches CancelledError itself (a BaseException on CPython). It needs
    # asyncio: the unix port's standard build has it (README, Tests)
    try:
        import asyncio
    except ImportError:
        import uasyncio as asyncio
    wifi = ScriptedWifi([50, 0, 20, 0, 7])
    slept = []

    async def fake_sleep(ms):
        slept.append(ms)
        await asyncio.sleep(0)

    async def run_then_cancel():
        task = asyncio.create_task(w.run(wifi, fake_sleep))
        while len(slept) < 10:
            await asyncio.sleep(0)
        task.cancel()
        try:
            await task
        except asyncio.CancelledError:
            polls = wifi.polls
            for _ in range(5):
                await asyncio.sleep(0)
            return polls == wifi.polls  # no poll after the cancel
        return False

    # run() sleeps exactly what poll() returns, 0 included; cancelling ends it
    assert asyncio.run(run_then_cancel())
    assert slept[:10] == [50, 0, 20, 0, 7, 50, 0, 20, 0, 7]
    assert wifi.polls == len(slept)

    # The default sleep: sleep_ms where asyncio has it (MicroPython), else sleep in seconds
    class WithSleepMs:
        def sleep_ms(self, ms):
            return ("ms", ms)

    class WithSleep:
        def sleep(self, seconds):
            return ("s", seconds)

    assert w._default_sleep(WithSleepMs())(5) == ("ms", 5)
    assert w._default_sleep(WithSleep())(250) == ("s", 0.25)

    # On MicroPython, the real default sleep (asyncio.sleep_ms) for a few passes
    if sys.implementation.name == "micropython":
        wifi = ScriptedWifi([1, 0, 2])

        async def run_default():
            task = asyncio.create_task(w.run(wifi))
            await asyncio.sleep_ms(30)
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass

        asyncio.run(run_default())
        assert wifi.polls >= 3


class FakeRp2WlanDhcp(FakeRp2Wlan):
    """rp2's WLAN on MicroPython 1.24 or later: ipconfig('dhcp4') (DHCP running) and
    ipconfig('has_dhcp4') (the address bound). connect_sets_join False keeps the old code,
    as when the old link is still up when connect() returns; disconnect_clears False keeps
    it after disconnect(), until the disassociation event (the test sets the code)."""

    def __init__(self):
        FakeRp2Wlan.__init__(self)
        self.dhcp_running = True
        self.dhcp_bound = False
        self.connect_sets_join = True
        self.disconnect_clears = True

    def connect(self, ssid, key):
        self.calls.append("connect")
        if self.connect_sets_join:
            self.code = 1

    def disconnect(self):
        self.calls.append("disconnect")
        if self.disconnect_clears:
            self.code = 0

    def ipconfig(self, name):
        return {"dhcp4": self.dhcp_running, "has_dhcp4": self.dhcp_bound}[name]


def bound_on_neta(wlan):
    """A Cyw43Link whose address counted on NetA, connected (status 3)."""
    link = w.Cyw43Link(wlan)
    assert link.join("NetA", "pass-a")
    wlan.code = 3
    wlan.dhcp_bound = True
    assert link.read()[0] == w.LINK_UP
    return link


def test_P09_rp2_address_until_dhcp_confirms():
    # leave() of the association, its disassociation not handled yet: LINK_LEAVING (raw: the
    # code) and no address, until the code falls to 0; then DOWN. Nothing waits in the link
    wlan = FakeRp2WlanDhcp()
    link = bound_on_neta(wlan)
    wlan.disconnect_clears = False
    link.leave()
    assert wlan.code == 3  # the event hasn't come yet
    assert link.read() == (w.LINK_LEAVING, w.NONE, 3)
    assert link.info()["ip"] is None
    wlan.code = 1  # the link flag fell, but the leave hasn't finished
    link.leave()
    assert link.read() == (w.LINK_LEAVING, w.NONE, 1)
    wlan.code = 0  # the disassociation is handled
    assert link.read()[0] == w.LINK_DOWN
    assert link.join("NetB", "pass-b")
    wlan.code = 3
    wlan.dhcp_bound = False  # the lease re-requested on NetB
    assert link.read() == (w.LINK_NO_IP, w.NONE, 3)
    assert link.info()["ip"] is None
    wlan.code = 0
    assert link.read()[:2] == (w.LINK_FAILED, w.CONNECT_FAILED)  # still armed
    wlan.code = 3
    wlan.dhcp_bound = True
    assert link.read()[0] == w.LINK_UP
    assert link.info()["ip"] == "192.168.1.23"

    # The disassociation never comes, and the manager joins after its leave_timeout_ms: the
    # join ends LEAVING; the old link (3, never seen gone) is JOINING, not this join's; then
    # 1, NO_IP until bound, UP
    wlan = FakeRp2WlanDhcp()
    link = bound_on_neta(wlan)
    wlan.disconnect_clears = False
    wlan.connect_sets_join = False
    link.leave()
    assert link.read()[0] == w.LINK_LEAVING
    assert link.join("NetB", "pass-b")
    assert link.read() == (w.LINK_JOINING, w.NONE, 3)
    assert link.info()["ip"] is None
    wlan.code = 1
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 3
    wlan.dhcp_bound = False
    assert link.read()[0] == w.LINK_NO_IP
    wlan.dhcp_bound = True
    assert link.read()[0] == w.LINK_UP

    # A same-SSID password change must still see the old association go after a leave
    # timeout. Losing just the address (code 2) does not prove the association went.
    for old_code in (2, 3):
        wlan = FakeRp2WlanDhcp()
        link = bound_on_neta(wlan)
        wlan.disconnect_clears = False
        wlan.connect_sets_join = False
        wlan.code = old_code
        link.leave()
        assert link.read() == (w.LINK_LEAVING, w.NONE, old_code)
        assert link.join("NetA", "new-pass")
        for code in (2, 3):
            wlan.code = code
            assert link.read() == (w.LINK_JOINING, w.NONE, code)
            assert link.info()["ip"] is None
        wlan.code = 1
        assert link.read()[0] == w.LINK_JOINING
        wlan.code = 3
        wlan.dhcp_bound = False
        assert link.read()[0] == w.LINK_NO_IP  # the held address, until DHCP confirms it
        wlan.dhcp_bound = True
        assert link.read()[0] == w.LINK_UP

    # No association to leave (the link already down): never LEAVING
    wlan = FakeRp2WlanDhcp()
    link = bound_on_neta(wlan)
    wlan.code = 0  # the drop already happened
    link.leave()
    assert link.read()[0] == w.LINK_DOWN

    # The same SSID: the address held from before is NO_IP until DHCP confirms it
    wlan = FakeRp2WlanDhcp()
    link = bound_on_neta(wlan)
    link.leave()
    wlan.dhcp_bound = False
    assert link.join("NetA", "pass-a")
    wlan.code = 3
    assert link.read()[0] == w.LINK_NO_IP
    assert link.info()["ip"] is None
    wlan.dhcp_bound = True
    assert link.read()[0] == w.LINK_UP
    assert link.info()["ip"] == "192.168.1.23"

    # The driver's own rejoin after a drop (no join of ours): the same, and a refused
    # address (2) stays NO_IP until a new lease binds
    wlan = FakeRp2WlanDhcp()
    link = bound_on_neta(wlan)
    wlan.code = 1
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 3
    wlan.dhcp_bound = False
    assert link.read()[0] == w.LINK_NO_IP
    wlan.code = 2
    assert link.read()[0] == w.LINK_NO_IP
    wlan.code = 3
    wlan.dhcp_bound = True
    assert link.read()[0] == w.LINK_UP

    # The first join: no address yet (2), then 3 once bound
    wlan = FakeRp2WlanDhcp()
    link = w.Cyw43Link(wlan)
    assert link.join("NetA", "pass-a")
    wlan.code = 2
    assert link.read()[0] == w.LINK_NO_IP
    wlan.code = 3
    wlan.dhcp_bound = True
    assert link.read()[0] == w.LINK_UP

    # No ipconfig() (MicroPython before 1.24): after the old link is seen gone, 3 counts
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan)
    assert link.join("NetA", "pass-a")
    wlan.code = 3
    assert link.read()[0] == w.LINK_UP
    wlan.connect = lambda ssid, key: wlan.calls.append("connect")  # the old link still up
    wlan.disconnect = lambda: wlan.calls.append("disconnect")
    link.leave()
    assert link.join("NetB", "pass-b")
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 1
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 3
    assert link.read()[0] == w.LINK_UP

    # Through the manager: NetA's link stays up through leave() and the switch to NetB.
    # The manager holds the join while LEAVING (each poll returns a wait above 0), joins
    # after leave_timeout_ms; the old link stuck at 3 is then JOINING until the join
    # timeout: JOIN_TIMEOUT (restartable), and a retry
    wlan = FakeRp2WlanDhcp()
    r = Rig(link=w.Cyw43Link(wlan), networks=[("NetA", "pass-a"), ("NetB", "pass-b")],
            join_timeout_ms=1000)
    r.mgr.start()
    r.advance(100)
    wlan.code = 3
    wlan.dhcp_bound = True
    r.advance(100)
    assert r.state() == w.CONNECTED
    wlan.connect_sets_join = False
    wlan.disconnect_clears = False
    assert r.mgr.report_no_traffic(r.status()["connection"])
    joins = wlan.calls.count("connect")
    r.advance(60)
    assert r.state() == w.BACKOFF  # the backoff (500), then LEAVING held for 300
    r.advance(700)
    assert wlan.calls.count("connect") == joins
    r.advance(200)
    assert wlan.calls.count("connect") == joins + 1
    assert r.state() == w.JOINING
    r.advance(1000)
    assert r.counter("failures_by_reason")[w.JOIN_TIMEOUT] == 1


def test_P11_asyncio_probe_socket_errors():
    import errno

    sys.path.append(_HERE + "/../examples/micropython")
    import asyncio_basic as example

    # The probe address: worked out once at startup, from an IPv4 address only. CPython and
    # the boards' lwIP give it as (ip, port), MicroPython's unix port as sockaddr bytes (the
    # port at offset 2 and the address at 4, on Linux and macOS alike)
    target = example.probe_target("192.168.1.23", 80)
    addr = target[-1]
    if isinstance(addr, (bytes, bytearray)):
        assert bytes(addr[2:8]) == bytes([0, 80, 192, 168, 1, 23]), addr
    else:
        assert addr == ("192.168.1.23", 80)
    for bad in ("router.lan", "192.168.1", "192.168.1.256", "192.168.1.x", "1.2.3.4.5", ""):
        try:
            example.probe_target(bad, 80)
        except ValueError:
            continue
        raise AssertionError(bad)

    class FailingSocket:
        def __init__(self, failure):
            self.failure = failure
            self.closed = 0

        def socket(self, family, sock_type, protocol):
            assert (family, sock_type, protocol) == target[:3]
            if self.failure == "create":
                raise OSError(errno.ENOMEM)
            if self.failure == "create_heap":
                raise MemoryError()  # MicroPython allocates the socket on its heap
            return self

        def setblocking(self, blocking):
            assert not blocking
            if self.failure == "setup":
                raise OSError(errno.EIO)

        def connect(self, addr):
            assert addr == target[-1]
            if self.failure == "connect_local":
                raise OSError(errno.ENOBUFS, "no buffers")
            if self.failure == "connect_heap":
                raise MemoryError()
            raise OSError(errno.ECONNREFUSED, "connection refused")

        def close(self):
            self.closed += 1

    class ReportedFailure(Exception):
        pass

    class ProbeWifi:
        def status(self):
            return {"connection": 1}

        def report_no_traffic(self, connection):
            assert connection == 1
            assert attempts == ["create_heap", "create", "connect"]
            raise ReportedFailure()

    attempts = []

    async def scripted_probe(probe_to):
        failure = ("create_heap", "create", "connect")[len(attempts)]
        attempts.append(failure)
        example.socket = FailingSocket(failure)
        return await real_probe(probe_to)

    async def check_reports():
        example.connected.set()
        try:
            await example.check_traffic(ProbeWifi(), target)
        except ReportedFailure:
            pass
        finally:
            example.connected.clear()

    real_socket = example.socket
    real_probe = example.probe_once
    probe_period = example.PROBE_EVERY_S
    try:
        # The board couldn't make the probe: None. The exchange failed: False. A socket made
        # is closed exactly once
        for failure, expected in (("create", None), ("create_heap", None), ("setup", None),
                                  ("connect_local", None), ("connect_heap", None),
                                  ("connect", False)):
            fake = FailingSocket(failure)
            example.socket = fake
            assert example.asyncio.run(example.probe_once(target)) is expected, failure
            assert fake.closed == (0 if failure.startswith("create") else 1), failure

        # The checker reports only the failed exchange, not the probes it couldn't make (no
        # heap, no socket), and goes on after them
        example.PROBE_EVERY_S = 0
        example.probe_once = scripted_probe
        example.asyncio.run(check_reports())
        assert attempts == ["create_heap", "create", "connect"]
    finally:
        example.socket = real_socket
        example.probe_once = real_probe
        example.PROBE_EVERY_S = probe_period


def test_P10_esp32_got_ip_after_leave():
    # leave() with GOT_IP still showing: LINK_LEAVING and no address until the disconnect
    # event (8) shows; then DOWN; NetB's GOT_IP counts. Nothing waits in the link
    for mp in ((1, 21), (1, 24)):
        wlan = FakeEsp32Wlan(mp=mp)
        link = w.Esp32Link(wlan)
        assert link.join("NetA", "pass-a")
        wlan.code = 1010
        wlan.associated = True
        wlan.address = "192.168.1.23"
        assert link.read()[0] == w.LINK_UP
        link.leave()  # the disconnect event hasn't come yet: status still GOT_IP
        assert link.read() == (w.LINK_LEAVING, w.NONE, 1010)
        assert link.info()["ip"] is None
        wlan.code = 8
        wlan.associated = False
        assert link.read()[0] == w.LINK_DOWN
        assert link.join("NetB", "pass-b")
        # The 8: 1.20 and 1.21 show STAT_CONNECTING after connect(), later ones STAT_IDLE
        # until GOT_IP or a new disconnect (no news either way)
        expected = (w.LINK_JOINING, w.NONE, 1001) if mp < (1, 22) else (w.LINK_DOWN, w.NONE, 1000)
        assert link.read() == expected, mp
        wlan.code = 1010
        wlan.associated = True
        assert link.read()[0] == w.LINK_UP
        assert link.info()["ip"] == "192.168.1.23"

        # The event never comes and the manager joins after its leave_timeout_ms: the join ends
        # LEAVING, GOT_IP stays JOINING until the status shows something else
        wlan = FakeEsp32Wlan(mp=mp)
        link = w.Esp32Link(wlan)
        assert link.join("NetA", "pass-a")
        wlan.code = 1010
        wlan.associated = True
        wlan.address = "192.168.1.23"
        assert link.read()[0] == w.LINK_UP
        link.leave()
        assert link.read()[0] == w.LINK_LEAVING
        assert link.join("NetB", "pass-b")
        assert link.read()[0] == w.LINK_JOINING
        wlan.code = 8
        wlan.associated = False
        assert link.read()[0] == w.LINK_DOWN
        wlan.code = 1010
        wlan.associated = True
        assert link.read()[0] == w.LINK_UP

        # The event already came (8) when leave() is read: DOWN at once; NetB's GOT_IP counts
        wlan = FakeEsp32Wlan(mp=mp)
        link = w.Esp32Link(wlan)
        link.leave()
        wlan.code = 8
        assert link.read()[0] == w.LINK_DOWN
        assert link.join("NetB", "pass-b")
        wlan.code = 1010
        wlan.associated = True
        wlan.address = "192.168.1.23"
        assert link.read()[0] == w.LINK_UP

        # Through the manager: a driver that never drops (GOT_IP stays after leave()) is held as
        # LEAVING for leave_timeout_ms, then joined, then ends in JOIN_TIMEOUT, which escalates
        wlan = FakeEsp32Wlan(mp=mp)
        r = Rig(link=w.Esp32Link(wlan), join_timeout_ms=1000)
        r.mgr.start()
        r.advance(100)
        wlan.code = 1010
        wlan.associated = True
        wlan.address = "192.168.1.23"
        r.advance(100)
        assert r.state() == w.CONNECTED
        assert r.mgr.report_no_traffic(r.status()["connection"])
        r.advance(3500)
        assert r.counter("failures_by_reason")[w.JOIN_TIMEOUT] == 1


# ---- status lines ----

def test_C01_status_connected():
    r = Rig()
    r.connect_now()
    out = "\n".join(w.status_lines(r.mgr)) + "\n"
    for needle in ("State       : CONNECTED for 0 s\n", "SSID        : TestNet\n",
                   "IP          : 192.168.1.23\n", "RSSI        : -54 dBm\n",
                   "Last failure: none\n",
                   "Joins       : 1 attempts, 1 connected, 0 failures\n",
                   "Disconnects : 0\n", "Restarts    : 0 radio restarts\n"):
        assert needle in out, needle
    assert "Hint" not in out
    assert "secret-pass" not in out
    assert "Next retry" not in out


def test_C02_status_backoff():
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    out = "\n".join(w.status_lines(r.mgr)) + "\n"
    for needle in ("State       : BACKOFF", "Last failure: AUTH_FAILED (code 202), 0 s ago\n",
                   "Hint        : check the password (a weak signal can cause this too)\n",
                   "Next retry  : in 0."):
        assert needle in out, needle
    assert "secret-pass" not in out


def test_C03_status_failure_without_hint():
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    out = "\n".join(w.status_lines(r.mgr)) + "\n"
    for needle in ("Last failure: LINK_LOST", "Disconnects : 1\n", "Next retry  : in "):
        assert needle in out, needle
    assert "Hint" not in out
    assert w.reason_hint(w.LINK_LOST) is None
    assert w.reason_hint(w.JOIN_TIMEOUT) is not None


def test_C05_status_several_networks():
    # Several networks: the one tried next with its place (from 1), and the network of the
    # failure, with a 32-byte SSID and the longest reason and code
    long_ssid = "0123456789abcdef0123456789abcdef"
    r = Rig(networks=[(long_ssid, None), ("NetB", None)])
    r.join_now()
    r.set_link(w.LINK_FAILED, w.RECOVERY_TIMEOUT, -2147483648)
    r.advance(60)
    out = "\n".join(w.status_lines(r.mgr)) + "\n"
    assert "SSID        : NetB (2 of 2)\n" in out
    assert ("Last failure: RECOVERY_TIMEOUT (code -2147483648) on %s, 0 s ago\n" % long_ssid
            in out)

    # One network: the lines as before; NO_TRAFFIC has a hint
    r = Rig()
    r.connect_now()
    assert r.mgr.report_no_traffic(r.status()["connection"])
    r.advance(60)
    out = "\n".join(w.status_lines(r.mgr)) + "\n"
    for needle in ("SSID        : TestNet\n", "Last failure: NO_TRAFFIC (code 0), 0 s ago\n",
                   "Hint        : check the router, or the address the application checks\n"):
        assert needle in out, needle
    assert " of " not in out
    assert " on " not in out

    # After a change of networks the failure's network is unknown: no " on "
    r = Rig(networks=THREE)
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    assert r.status()["failure_ssid"] == "NetA"
    assert r.mgr.set_networks(THREE[:2])
    r.advance(60)
    assert r.status()["failure_ssid"] == ""
    assert r.status()["has_failure"]
    out = "\n".join(w.status_lines(r.mgr)) + "\n"
    assert "Last failure: AUTH_FAILED (code 202), 0 s ago\n" in out
    assert " on " not in out


# ---- Choosing the network (S36 to S39) ----

def scan_rig(select=w.SELECT_STRONGEST, prefer_last=False, networks=None, **config):
    """Three networks (or networks) on the scanning link; the scan sees NetB at -70 and NetC
    at -50 (NetA isn't seen) unless the test clears it."""
    r = Rig(scan=True, networks=THREE if networks is None else networks, select=select,
            prefer_last=prefer_last, **config)
    r.link.add("NetB", -70)
    r.link.add("NetC", -50)
    return r


def run_until_join(r):
    joins = r.link.joins
    guard = 0
    while r.link.joins == joins and guard < 2000:
        r.advance(50)
        guard += 1
    assert r.link.joins > joins


def fail_and_rejoin(r):
    """The join in progress fails (AP_NOT_FOUND, which never escalates), then the next join."""
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    r.advance(60)
    assert r.last_event().id == w.EVENT_FAILED
    r.set_link(w.LINK_DOWN)
    run_until_join(r)


def joined(r):
    return [ssid for ssid, _ in r.link.joined]


def connect_b_after_c(prefer_last=False):
    """STRONGEST: NetC's join fails, then NetB connects."""
    r = scan_rig(prefer_last=prefer_last)
    r.join_now()
    fail_and_rejoin(r)
    assert joined(r) == ["NetC", "NetB"]
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED and r.status()["ssid"] == "NetB"
    return r


def count_events(r, event_id):
    return sum(1 for e in r.events if e.id == event_id)


def test_S36_choose_by_scan():
    # STRONGEST: a scan first, then NetC, NetB, NetA (unseen); every network tried, a new
    # round scans again. STARTED and SCANNING name the list's first, JOINING the chosen
    r = scan_rig()
    r.join_now()
    assert r.link.scan_starts == 1 and r.state() == w.JOINING
    assert r.link.joined[0] == ("NetC", None)
    assert r.first_event(w.EVENT_STARTED).ssid == "NetA"
    assert r.first_event(w.EVENT_SCANNING).ssid == "NetA"
    assert r.first_event(w.EVENT_JOINING).ssid == "NetC"
    assert r.status()["ssid"] == "NetC" and r.status()["network"] == 2
    fail_and_rejoin(r)
    fail_and_rejoin(r)
    assert r.link.scan_starts == 1
    assert r.link.joined[1:] == [("NetB", "pass-b"), ("NetA", "pass-a")]
    fail_and_rejoin(r)
    assert r.link.scan_starts == 2 and joined(r)[3] == "NetC"
    assert count_events(r, w.EVENT_SCANNING) == 2
    assert r.counter("failures") == 3 and r.status()["failure_ssid"] == "NetA"

    # SEEN: the seen networks in list order (NetB, NetC), then NetA
    r = scan_rig(select=w.SELECT_SEEN)
    r.join_now()
    fail_and_rejoin(r)
    fail_and_rejoin(r)
    assert joined(r) == ["NetB", "NetC", "NetA"] and r.link.scan_starts == 1

    # prefer_last: NetB connected last, so after stop() and start() it goes first, with no
    # scan; when its join fails, a scan and the strongest untried, NetC
    r = connect_b_after_c(prefer_last=True)
    r.mgr.stop()
    r.advance(60)
    scans = r.link.scan_starts
    r.join_now()
    assert r.link.scan_starts == scans and joined(r)[-1] == "NetB"
    fail_and_rejoin(r)
    assert r.link.scan_starts == scans + 1 and joined(r)[-1] == "NetC"

    # A change of networks forgets the last connected: the first join comes from a scan
    r = connect_b_after_c(prefer_last=True)
    scans = r.link.scan_starts
    assert r.mgr.set_networks(THREE)
    r.set_link(w.LINK_DOWN)
    run_until_join(r)
    assert r.first_event(w.EVENT_NETWORK_CHANGED) is not None
    assert r.link.scan_starts == scans + 1 and joined(r)[-1] == "NetC"


def test_S37_rounds():
    # Connected to NetB: a drop retries NetB with no scan; when that join fails, a scan and
    # the strongest untried (NetC)
    r = connect_b_after_c()
    scans = r.link.scan_starts
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.LINK_LOST, 0, 500)
    run_until_join(r)
    assert r.link.scan_starts == scans and joined(r)[-1] == "NetB"
    fail_and_rejoin(r)
    assert r.link.scan_starts == scans + 1 and joined(r)[-1] == "NetC"

    # NO_TRAFFIC on NetB: the next choice excludes NetB, with prefer_last too
    for prefer_last in (False, True):
        r = connect_b_after_c(prefer_last)
        assert r.mgr.report_no_traffic(r.status()["connection"])
        r.advance(60)
        check_event(r.last_event(), w.EVENT_FAILED, w.NO_TRAFFIC, 0, 500)
        r.set_link(w.LINK_DOWN)
        run_until_join(r)
        assert joined(r)[-1] == "NetC", prefer_last

    # Connected, then the interface off past the backoff: INTERFACE_OFF starts a new round
    r = connect_b_after_c()
    scans = r.link.scan_starts
    r.set_link(w.LINK_OFF)
    r.advance(1000)
    assert r.first_event(w.EVENT_INTERFACE_OFF) is not None
    r.set_link(w.LINK_DOWN)
    run_until_join(r)
    assert r.link.scan_starts == scans + 1 and joined(r)[-1] == "NetC"

    # A STARTING timeout, then BACKOFF: the round is fresh
    r = scan_rig()
    r.mgr.start()
    r.set_link(w.LINK_OFF)
    r.advance(5100)
    assert r.state() == w.BACKOFF
    assert r.counter("failures_by_reason")[w.DRIVER_ERROR] == 1
    r.set_link(w.LINK_DOWN)
    run_until_join(r)
    assert r.link.scan_starts == 1 and joined(r) == ["NetC"]

    # ORDER with prefer_last, before anything connected: S29's order exactly (A, B, C, A, B,
    # then C after the radio restart), the same as ORDER alone
    for prefer_last in (False, True):
        r = Rig(networks=THREE, join_timeout_ms=1000, prefer_last=prefer_last)
        r.join_now()
        r.set_link(w.LINK_JOINING, w.NONE, 1)
        r.run_failures(5)
        r.run_restarts(1)
        run_until_join(r)
        assert joined(r) == ["NetA", "NetB", "NetC", "NetA", "NetB", "NetC"], prefer_last

    # RADIO_RESTARTED starts a new round: a scan again
    r = scan_rig(join_timeout_ms=1000, restart_after_failures=1)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_restarts(1)
    run_until_join(r)
    assert r.link.scan_starts == 2 and joined(r)[-1] == "NetC"

    # No scan when only one untried network is left
    r = scan_rig(networks=[("NetA", "pass-a"), ("NetB", "pass-b")])
    r.link.scan_results = []
    r.link.add("NetA", -50)
    r.join_now()
    r.set_link(w.LINK_UP)
    r.advance(60)
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    run_until_join(r)
    fail_and_rejoin(r)
    assert joined(r) == ["NetA", "NetA", "NetB"] and r.link.scan_starts == 1


def test_S38_no_scan():
    # One network: no scan, even with STRONGEST. ORDER on a scanning link: no scan
    r = scan_rig(networks=[("NetA", "pass-a")])
    r.join_now()
    assert r.link.scan_starts == 0 and r.state() == w.JOINING
    r = scan_rig(select=w.SELECT_ORDER)
    r.join_now()
    assert r.link.scan_starts == 0 and joined(r) == ["NetA"]

    # STRONGEST on a link that can't scan: list order, no SCANNING
    r = Rig(networks=THREE, select=w.SELECT_STRONGEST)
    r.join_now()
    fail_and_rejoin(r)
    assert joined(r) == ["NetA", "NetB"] and count_events(r, w.EVENT_SCANNING) == 0
    assert r.mgr.get_scan_entry(0) is None

    # A scan that can't start: list order for the round, no failure
    r = scan_rig()
    r.link.scan_start_ok = False
    r.join_now()
    assert r.link.scan_starts == 1 and count_events(r, w.EVENT_SCANNING) == 0
    assert joined(r) == ["NetA"] and r.counter("failures") == 0
    fail_and_rejoin(r)
    assert joined(r) == ["NetA", "NetB"] and r.link.scan_starts == 1

    # A scan that fails: SCANNING, then list order, no failure
    r = scan_rig()
    r.link.scan_answer = w.SCAN_FAILED
    r.join_now()
    assert count_events(r, w.EVENT_SCANNING) == 1 and joined(r) == ["NetA"]
    assert r.counter("failures") == 0

    # A scan that never ends: at scan_timeout_ms, list order; the wait never passes it
    r = scan_rig(scan_timeout_ms=1000)
    r.link.scan_answer = w.SCAN_RUNNING
    r.mgr.start()
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.state() == w.SCANNING
    r.clock.add(990 - r.status()["time_in_state_ms"])
    assert r.mgr.poll() <= 10
    r.advance(20)
    assert r.state() == w.JOINING and joined(r) == ["NetA"] and r.counter("failures") == 0

    # During SCANNING: the status shows the latest network; the interface off is FAILED
    # DRIVER_ERROR with no leave(), and the next choice scans again
    r = scan_rig()
    r.link.scan_answer = w.SCAN_RUNNING
    r.mgr.start()
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.state() == w.SCANNING and r.status()["ssid"] == "NetA"
    leaves = r.link.leaves
    r.set_link(w.LINK_OFF)
    r.advance(60)
    check_event(r.last_event(), w.EVENT_FAILED, w.DRIVER_ERROR, 0, 500)
    assert r.link.leaves == leaves
    r.set_link(w.LINK_DOWN)
    r.link.scan_answer = w.SCAN_DONE
    run_until_join(r)
    assert r.link.scan_starts == 2 and joined(r) == ["NetC"]

    # stop() and a change of networks during SCANNING: leave(), and no FAILED
    r = scan_rig()
    r.link.scan_answer = w.SCAN_RUNNING
    r.mgr.start()
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    r.mgr.stop()
    r.advance(60)
    assert r.last_event().id == w.EVENT_STOPPED and r.link.leaves == 1
    r.mgr.start()
    r.advance(110)
    assert r.state() == w.SCANNING
    assert r.mgr.set_networks(THREE)
    r.advance(60)
    assert r.first_event(w.EVENT_NETWORK_CHANGED) is not None and r.link.leaves == 2
    assert count_events(r, w.EVENT_FAILED) == 0


def test_S39_scan_config_and_view():
    # A policy out of range, or a policy that scans without a scan timeout: ValueError.
    # ORDER (prefer_last too) needs no scan timeout
    def rejects(**config):
        try:
            w.OWLink(FakeScanLink([]), "NetA", "pass-a", now_ms=lambda: 0,
                     ticks_diff=fake_ticks_diff, **config)
        except ValueError:
            return True
        return False

    assert rejects(select=3)
    assert rejects(select=w.SELECT_STRONGEST, scan_timeout_ms=0)
    assert rejects(select=w.SELECT_SEEN, scan_timeout_ms=0)
    assert not rejects(select=w.SELECT_ORDER, prefer_last=True, scan_timeout_ms=0)

    # The scan methods all or none
    for name in ("scan_start", "scan_poll", "scan_entry"):
        link = FakeScanLink([])
        setattr(link, name, None)
        try:
            w.OWLink(link, "NetA", "pass-a", now_ms=lambda: 0, ticks_diff=fake_ticks_diff)
        except ValueError:
            continue
        raise AssertionError(name)

    # The application's view: the link's results; None past the last or without a scan
    r = scan_rig()
    entry = r.mgr.get_scan_entry(0)
    assert entry["ssid"] == "NetB" and entry["rssi_dbm"] == -70 and entry["channel"] == 6
    assert set(entry) == {"ssid", "bssid", "rssi_dbm", "channel", "open"}
    assert r.mgr.get_scan_entry(2) is None
    assert Rig().mgr.get_scan_entry(0) is None


# ---- Health probes ----

class FakeProbeLink(FakeLink):
    """FakeLink with the optional probe: whether probe_start() sends one, what probe_read()
    answers, and what the latest start got (the fake clock too)."""

    def __init__(self, log, clock):
        super().__init__(log)
        self.clock = clock
        self.probe_start_ok = True
        self.probe_answer = w.PROBE_RUNNING
        self.probe_starts = 0
        self.probe_reads = 0
        self.probe_target = None
        self.probe_timeout = None
        self.probe_at = None

    def probe_start(self, target, timeout_ms):
        self.probe_starts += 1
        self.probe_target = target
        self.probe_timeout = timeout_ms
        self.probe_at = self.clock.t
        self.log.append("probe")
        return self.probe_start_ok

    def probe_read(self):
        self.probe_reads += 1
        return self.probe_answer


def health_rig(**config):
    """Health on: a probe every second, a 300 ms timeout, 2 failures (the default)."""
    config.setdefault("health_period_ms", 1000)
    config.setdefault("health_timeout_ms", 300)
    return Rig(probe=True, **config)


def run_until_probe(r, n):
    guard = 0
    while r.link.probe_starts < n and guard < 100000:
        r.advance(10)
        guard += 1


def advance_to(r, at):
    """Run to at on the fake clock (the last poll there)."""
    r.advance(fake_ticks_diff(at, r.clock.t))


def latest_event(r, event_id):
    found = None
    for event in r.events:
        if event.id == event_id:
            found = event
    return found


def health_cycle(r):
    """Run until the probes have made one more NO_TRAFFIC rejoin, then until CONNECTED."""
    target = r.counter("failures_by_reason")[w.NO_TRAFFIC] + 1
    guard = 0
    while r.counter("failures_by_reason")[w.NO_TRAFFIC] < target and guard < 10000:
        r.advance(50)
        guard += 1
    guard = 0
    while r.state() != w.CONNECTED and guard < 10000:
        r.advance(50)
        guard += 1


def test_S41_health_probes():
    # Off by default: no probe, and the status says so
    r = Rig(probe=True)
    r.connect_now()
    r.advance(5000)
    assert r.link.probe_starts == 0 and r.link.probe_reads == 0
    assert not r.status()["health_on"]

    # Every probe answered: the first a period after CONNECTED, to the gateway with the
    # timeout; the next a period after the previous one ended; no rejoin
    r = health_rig()
    r.link.probe_answer = w.PROBE_OK
    r.connect_now()
    assert r.status()["health_on"]
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    run_until_probe(r, 1)
    assert fake_ticks_diff(r.link.probe_at, t0) == 1000
    assert r.link.probe_target == (0, 0, 0, 0) and r.link.probe_timeout == 300
    run_until_probe(r, 2)
    assert fake_ticks_diff(r.link.probe_at, t0) == 2050  # read at 1050, the next a period on
    r.advance(10000)
    assert r.state() == w.CONNECTED
    assert count_events(r, w.EVENT_FAILED) == 0 and r.link.leaves == 0
    assert r.link.probe_starts >= 10
    assert r.counter("probes") == r.link.probe_starts
    assert r.counter("probe_failures") == 0 and r.counter("probes_skipped") == 0

    # A set target goes to the link as it is
    r = health_rig(health_target=[10, 0, 0, 7])
    r.connect_now()
    run_until_probe(r, 1)
    assert r.link.probe_target == (10, 0, 0, 7)

    # A probe that can't be sent: skipped, tried again a period later, never read
    r = health_rig()
    r.link.probe_start_ok = False
    r.connect_now()
    advance_to(r, r.first_event(w.EVENT_CONNECTED).tick + 3020)
    assert r.link.probe_starts == 3 and r.link.probe_reads == 0
    assert r.counter("probes_skipped") == 3 and r.counter("probes") == 0
    assert r.state() == w.CONNECTED

    # No answer: the link is read first (RUNNING), then the timeout counts as a failure; the
    # second in a row rejoins with NO_TRAFFIC, the counters current at the FAILED event
    r = health_rig()
    r.connect_now()
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    advance_to(r, t0 + 1250)
    assert r.link.probe_starts == 1 and r.counter("probe_failures") == 0
    advance_to(r, t0 + 1350)
    assert r.counter("probe_failures") == 1 and r.state() == w.CONNECTED
    advance_to(r, t0 + 2650)  # the second at 2300, its timeout at 2600
    assert r.link.probe_starts == 2 and r.link.leaves == 1
    failed = r.first_event(w.EVENT_FAILED)
    assert failed.reason == w.NO_TRAFFIC and fake_ticks_diff(failed.tick, t0) == 2600
    assert failed.probe_failures == 2 and r.counter("probes") == 2
    assert r.mgr._restartable == 1 and r.mgr._traffic_unproven

    # An answer read after the timeout (the poll came late): it counts as an answer
    r = health_rig()
    r.connect_now()
    run_until_probe(r, 1)
    r.clock.add(1000)
    r.link.probe_answer = w.PROBE_OK
    r.mgr.poll()
    assert not r.mgr._probing and r.counter("probe_failures") == 0

    # A send error (start True, then FAILED): a failure; two in a row rejoin, and after the
    # rejoin the count starts over
    r = health_rig()
    r.link.probe_answer = w.PROBE_FAILED
    r.connect_now()
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    advance_to(r, t0 + 2100)  # failed at 1050 and 2100
    assert count_events(r, w.EVENT_FAILED) == 1
    assert r.first_event(w.EVENT_FAILED).reason == w.NO_TRAFFIC
    assert r.first_event(w.EVENT_FAILED).probe_failures == 2 and r.link.leaves == 1
    guard = 0
    while r.state() != w.CONNECTED and guard < 1000:
        r.advance(10)
        guard += 1
    assert r.state() == w.CONNECTED
    assert r.mgr._probe_fails == 0 and not r.mgr._probing


def test_S42_health_rejoins():
    # Five NO_TRAFFIC rejoins by the probes: a radio restart. Each reconnect starts the failed
    # probes from 0, but not the escalation (a hung driver "connects")
    r = health_rig()
    r.link.probe_answer = w.PROBE_FAILED
    r.connect_now()
    for _ in range(4):
        health_cycle(r)
    assert r.link.restarts == 0 and r.mgr._restartable == 4
    assert r.counter("probe_failures") == 8
    health_cycle(r)
    assert r.link.restarts == 1

    # An answered probe after the 2nd reconnect proves it: 5 more are needed
    r = health_rig()
    r.link.probe_answer = w.PROBE_FAILED
    r.connect_now()
    health_cycle(r)
    health_cycle(r)
    assert r.mgr._traffic_unproven
    r.link.probe_answer = w.PROBE_OK
    run_until_probe(r, r.link.probe_starts + 1)
    r.advance(60)
    assert r.mgr._restartable == 0 and not r.mgr._traffic_unproven
    r.link.probe_answer = w.PROBE_FAILED
    for _ in range(4):
        health_cycle(r)
    assert r.link.restarts == 0
    health_cycle(r)
    assert r.link.restarts == 1

    # RECOVERING abandons the probe and resets the count; back in CONNECTED, the first probe a
    # period later, and one failure doesn't rejoin
    r = health_rig()
    r.link.probe_answer = w.PROBE_FAILED
    r.connect_now()
    run_until_probe(r, 1)
    r.advance(60)
    assert r.mgr._probe_fails == 1
    r.link.probe_answer = w.PROBE_RUNNING
    run_until_probe(r, 2)
    assert r.mgr._probing
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.advance(60)
    assert r.state() == w.RECOVERING
    assert not r.mgr._probing and r.mgr._probe_fails == 0
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    t0 = latest_event(r, w.EVENT_CONNECTED).tick
    r.link.probe_answer = w.PROBE_FAILED
    run_until_probe(r, 3)
    assert fake_ticks_diff(r.link.probe_at, t0) == 1000
    r.advance(60)
    assert r.state() == w.CONNECTED and r.mgr._probe_fails == 1
    assert r.counter("probes") == 3 and r.counter("probe_failures") == 2

    # The application's OK and a failed probe in one poll: the OK first, so the failure
    # counts 1 and there's no rejoin
    r = health_rig()
    r.link.probe_answer = w.PROBE_FAILED
    r.connect_now()
    run_until_probe(r, 1)
    r.advance(60)
    assert r.mgr._probe_fails == 1
    r.link.probe_answer = w.PROBE_RUNNING
    run_until_probe(r, 2)
    r.link.probe_answer = w.PROBE_FAILED
    assert r.mgr.report_traffic_ok(r.status()["connection"])
    r.advance(60)
    assert r.state() == w.CONNECTED and r.mgr._probe_fails == 1
    assert r.counter("probe_failures") == 2

    # The application's NO_TRAFFIC and an answered probe in one poll: the report rejoins
    r.link.probe_answer = w.PROBE_RUNNING
    run_until_probe(r, 3)
    r.link.probe_answer = w.PROBE_OK
    assert r.mgr.report_no_traffic(r.status()["connection"])
    r.advance(60)
    assert latest_event(r, w.EVENT_FAILED).reason == w.NO_TRAFFIC
    assert r.mgr._probe_fails == 0

    # The link reads DOWN in the poll that reaches the limit: the driver's row wins
    # (LINK_LOST), and the failure is still counted
    r = health_rig()
    r.link.probe_answer = w.PROBE_FAILED
    r.connect_now()
    run_until_probe(r, 1)
    r.advance(60)
    r.link.probe_answer = w.PROBE_RUNNING
    run_until_probe(r, 2)
    r.link.probe_answer = w.PROBE_FAILED
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.first_event(w.EVENT_FAILED).reason == w.LINK_LOST
    assert r.counter("failures_by_reason")[w.NO_TRAFFIC] == 0
    assert r.first_event(w.EVENT_FAILED).probe_failures == 2
    assert not r.mgr._traffic_unproven


def connect_by_polls(r):
    """start(), then polls as they fall due until CONNECTED (any poll period); the wait the
    poll that connected returned."""
    r.mgr.start()
    r.set_link(w.LINK_DOWN)
    wait = 0
    guard = 0
    while r.state() != w.JOINING and guard < 1000:
        wait = r.mgr.poll()
        r.clock.add(wait or 1)
        guard += 1
    r.set_link(w.LINK_UP)
    while r.state() != w.CONNECTED and guard < 2000:
        r.clock.add(wait or 1)
        wait = r.mgr.poll()
        guard += 1
    return wait


def test_S43_health_config_and_wait():
    def rejects(link=None, **config):
        try:
            w.OWLink(FakeProbeLink([], Clock(0)) if link is None else link, "NetA", "pass-a",
                     now_ms=lambda: 0, ticks_diff=fake_ticks_diff, **config)
        except ValueError:
            return True
        return False

    # Checked only with health on: a timeout of 0 or not below the period, or no failures,
    # is a ValueError. Zero-filled health settings are valid (off), with or without a probe
    on = {"health_period_ms": 1000, "health_timeout_ms": 300}
    assert not rejects(**on)
    assert rejects(health_period_ms=1000, health_timeout_ms=0)
    assert rejects(health_period_ms=1000, health_timeout_ms=1000)
    assert not rejects(health_period_ms=1000, health_timeout_ms=999)
    assert rejects(health_failures=0, **on)
    assert rejects(health_failures=256, **on)
    assert rejects(health_period_ms=-1)
    assert rejects(health_period_ms=(1 << 28) + 1, health_timeout_ms=300)
    assert not rejects(health_timeout_ms=0, health_failures=0)
    assert not rejects(FakeLink([]), health_timeout_ms=0, health_failures=0)
    for target in ((0, 0, 0), (0, 0, 0, 256), (0, 0, 0, -1), ("1", 0, 0, 0), 5):
        assert rejects(health_target=target), target

    # Health on with a link that can't probe: ValueError (the C OWLINK_ERR_UNSUPPORTED)
    assert rejects(FakeLink([]), **on)

    # The probe methods both or none: ValueError, health on or off
    for name in ("probe_start", "probe_read"):
        half = FakeProbeLink([], Clock(0))
        setattr(half, name, None)
        assert rejects(half), name

    # The next wait includes the next probe and the probe's deadline: a poll period of
    # 1000 ms, a probe every 1500, a timeout of 300
    r = health_rig(poll_period_ms=1000, health_period_ms=1500)
    wait = connect_by_polls(r)
    assert wait == 1000  # the poll period comes first
    r.clock.add(wait)
    wait = r.mgr.poll()
    assert wait == 500  # then the probe
    r.clock.add(wait)
    wait = r.mgr.poll()
    assert r.link.probe_starts == 1 and wait == 300  # then its deadline
    r.clock.add(wait)
    wait = r.mgr.poll()
    assert r.counter("probe_failures") == 1 and wait == 1000
    r.clock.add(wait)
    assert r.mgr.poll() == 500


def test_C06_status_health():
    # The Health line only with health on: probes sent, failed and skipped
    r = health_rig()
    r.link.probe_answer = w.PROBE_OK
    r.connect_now()
    advance_to(r, r.first_event(w.EVENT_CONNECTED).tick + 1100)
    text = "\n".join(w.status_lines(r.mgr)) + "\n"
    assert "Health      : 1 probes, 0 failed, 0 skipped\n" in text, text
    r = Rig(probe=True)
    r.connect_now()
    assert "Health" not in "\n".join(w.status_lines(r.mgr))


def reply_packet(ident, seq, ihl=5):
    """The echo reply to ident and seq, after an IPv4 header of ihl words."""
    packet = bytearray(ihl * 4) + w.icmp_echo_build(ident, seq)
    packet[0] = 0x40 | ihl
    packet[9] = 1
    packet[ihl * 4] = 0
    return bytes(packet)


def test_P12_icmp_echo():
    # The same vectors as test_owlink.c's M12: id 0x1234, sequence 1; then 0xFFFF, 0xFFFF
    assert bytes(w.icmp_echo_build(0x1234, 1)) == bytes([
        0x08, 0x00, 0x75, 0x2E, 0x12, 0x34, 0x00, 0x01,
        0x4F, 0x57, 0x4C, 0x70, 0x72, 0x6F, 0x62, 0x65])
    assert bytes(w.icmp_echo_build(0xFFFF, 0xFFFF)) == bytes([
        0x08, 0x00, 0x87, 0x63, 0xFF, 0xFF, 0xFF, 0xFF,
        0x4F, 0x57, 0x4C, 0x70, 0x72, 0x6F, 0x62, 0x65])
    packet = reply_packet(0x1234, 7)
    assert w.icmp_echo_match(packet, 0x1234, 7)
    assert w.icmp_echo_match(packet[:28], 0x1234, 7)   # the payload cut off
    assert not w.icmp_echo_match(packet[:27], 0x1234, 7)
    assert not w.icmp_echo_match(packet, 0x1234, 6)    # a late reply
    assert not w.icmp_echo_match(packet, 0x1235, 7)    # someone else's
    for offset, value in ((20, 8), (9, 17), (0, 0x65), (0, 0x44)):  # request, UDP, IPv6, IHL 4
        bad = bytearray(packet)
        bad[offset] = value
        assert not w.icmp_echo_match(bad, 0x1234, 7), (offset, value)
    assert not w.icmp_echo_match(packet[:19], 0x1234, 7)
    packet = reply_packet(0xBEEF, 0x0102, ihl=6)       # options: the echo at byte 24
    assert w.icmp_echo_match(packet, 0xBEEF, 0x0102)
    assert not w.icmp_echo_match(packet[:31], 0xBEEF, 0x0102)


class FakeRawSocket:
    def __init__(self, mod):
        self.mod = mod
        self.sent = []
        self.queue = []  # packets recv() returns, in order
        self.closed = False
        self.blocking = True
        mod.sockets.append(self)

    def setblocking(self, flag):
        self.blocking = flag

    def sendto(self, data, addr):
        if self.mod.send_error is not None:
            raise self.mod.send_error
        self.sent.append((bytes(data), addr))

    def recv(self, n):
        assert n == 96
        self.mod.recvs += 1
        if self.mod.recv_error is not None:
            raise self.mod.recv_error
        return self.queue.pop(0)[:n]

    def close(self):
        self.closed = True
        if self.mod.close_error:
            raise OSError(5)


class FakeSocketModule:
    """socket with SOCK_RAW: the sockets made, and errors to raise."""
    AF_INET = 2
    SOCK_RAW = 3

    def __init__(self):
        self.sockets = []
        self.socket_error = None
        self.send_error = None
        self.recv_error = None
        self.close_error = False
        self.recvs = 0

    def socket(self, family, kind, proto):
        assert (family, kind, proto) == (2, 3, 1)
        if self.socket_error is not None:
            raise self.socket_error
        return FakeRawSocket(self)


class FakePoll:
    """select.poll(): ipoll(0) gives POLLIN while a socket has packets queued, and POLLHUP
    always when hup is set (as rp2's raw sockets)."""

    def __init__(self):
        self.registered = []
        self.hup = False

    def register(self, sock, mask):
        assert mask == FakeSelectModule.POLLIN
        self.registered.append(sock)

    def unregister(self, sock):
        self.registered.remove(sock)

    def ipoll(self, timeout):
        assert timeout == 0
        for sock in self.registered:
            ev = (FakeSelectModule.POLLIN if sock.queue else 0) | \
                (FakeSelectModule.POLLHUP if self.hup else 0)
            if ev:
                yield (sock, ev)


class FakeSelectModule:
    POLLIN = 1
    POLLHUP = 16

    def __init__(self):
        self.polls = []

    def poll(self):
        p = FakePoll()
        self.polls.append(p)
        return p


def probe_link(kind):
    """A board link with its probe on fake socket and select modules and a fake clock."""
    clock = Clock(1000)
    mod = FakeSocketModule()
    sel = FakeSelectModule()
    wlan = FakeRp2Wlan() if kind == "rp2" else FakeEsp32Wlan()
    cls = w.Cyw43Link if kind == "rp2" else w.Esp32Link
    link = cls(wlan, socket_mod=mod, select_mod=sel, now_ms=clock.now,
               ticks_diff=fake_ticks_diff)
    return link, wlan, mod, sel.polls[0], clock


def sent_seq(mod):
    data = mod.sockets[-1].sent[-1][0]
    return (data[6] << 8) | data[7]


def raiser(error):
    def fn(*args):
        raise error
    return fn


def test_P13_raw_socket_probe():
    for kind in ("rp2", "esp32"):
        link, wlan, mod, poll, clock = probe_link(kind)

        # No reply yet: RUNNING, no recv(); POLLHUP alone (rp2 always): no recv() either
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        assert not s.blocking and poll.registered == [s]
        assert s.sent[0][1] == ("192.168.1.1", 0)  # the gateway, from ifconfig()[2]
        assert link.probe_read() == w.PROBE_RUNNING and mod.recvs == 0
        poll.hup = True
        assert link.probe_read() == w.PROBE_RUNNING and mod.recvs == 0
        poll.hup = False

        # The reply: OK, the socket closed and unregistered; it stays OK
        s.queue.append(reply_packet(w._ICMP_ID, sent_seq(mod)))
        assert link.probe_read() == w.PROBE_OK
        assert s.closed and poll.registered == []
        assert link.probe_read() == w.PROBE_OK

        # Foreign packets before the reply (a late reply, another id, a request): skipped, up
        # to 4 read per probe_read()
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        seq = sent_seq(mod)
        request = bytearray(reply_packet(w._ICMP_ID, seq))
        request[20] = 8
        s.queue += [reply_packet(w._ICMP_ID, seq - 1), reply_packet(0x1111, seq),
                    bytes(request), reply_packet(w._ICMP_ID, seq)]
        assert link.probe_read() == w.PROBE_OK
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        s.queue += [reply_packet(0x1111, 1)] * 4 + [reply_packet(w._ICMP_ID, sent_seq(mod))]
        assert link.probe_read() == w.PROBE_RUNNING
        assert link.probe_read() == w.PROBE_OK

        # A set target
        assert link.probe_start((10, 0, 0, 7), 300)
        assert mod.sockets[-1].sent[0][1] == ("10.0.0.7", 0)
        link.leave()

        # Before the send: no gateway, MemoryError or OSError from ifconfig() or the socket:
        # skipped, no socket left open
        wlan.ifconfig = lambda: ("0.0.0.0", "0.0.0.0", "0.0.0.0", "0.0.0.0")
        assert not link.probe_start((0, 0, 0, 0), 300)
        for error in (MemoryError(), OSError(5)):
            wlan.ifconfig = raiser(error)
            assert not link.probe_start((0, 0, 0, 0), 300)
        del wlan.ifconfig
        for error in (MemoryError(), OSError(23)):
            mod.socket_error = error
            assert not link.probe_start((0, 0, 0, 0), 300)
        mod.socket_error = None

        # At the send: ENOMEM (no buffer) or MemoryError skipped; any other OSError FAILED.
        # The socket is closed either way
        for error in (OSError(12), MemoryError()):
            mod.send_error = error
            assert not link.probe_start((0, 0, 0, 0), 300)
            assert mod.sockets[-1].closed and poll.registered == []
        mod.send_error = OSError(113)
        assert link.probe_start((0, 0, 0, 0), 300)
        assert mod.sockets[-1].closed and link.probe_read() == w.PROBE_FAILED
        mod.send_error = None

        # recv() raising, MemoryError included: FAILED, the socket closed
        for error in (OSError(5), MemoryError()):
            assert link.probe_start((0, 0, 0, 0), 300)
            s = mod.sockets[-1]
            s.queue.append(b"x")
            mod.recv_error = error
            assert link.probe_read() == w.PROBE_FAILED and s.closed
            mod.recv_error = None

        # The link's deadline: FAILED and closed, through probe_read() or through read()
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        clock.add(299)
        assert link.probe_read() == w.PROBE_RUNNING
        clock.add(1)
        assert link.probe_read() == w.PROBE_FAILED and s.closed
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        clock.add(300)
        link.read()
        assert s.closed and poll.registered == []
        assert link.probe_read() == w.PROBE_FAILED

        # read() giving LINK_OFF closes the socket: RUNNING (abandoned)
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        wlan.is_active = False
        assert link.read()[0] == w.LINK_OFF
        assert s.closed and link.probe_read() == w.PROBE_RUNNING
        wlan.is_active = True

        # leave() closes the socket: RUNNING; a close that raises escapes nothing
        assert link.probe_start((0, 0, 0, 0), 300)
        s = mod.sockets[-1]
        link.leave()
        assert s.closed and link.probe_read() == w.PROBE_RUNNING
        mod.close_error = True
        assert link.probe_start((0, 0, 0, 0), 300)
        link.leave()
        mod.close_error = False

        # A new start closes the socket still open; the earlier probe's reply doesn't count
        assert link.probe_start((0, 0, 0, 0), 300)
        old = mod.sockets[-1]
        old_seq = sent_seq(mod)
        assert link.probe_start((0, 0, 0, 0), 300)
        assert old.closed and poll.registered == [mod.sockets[-1]]
        mod.sockets[-1].queue.append(reply_packet(w._ICMP_ID, old_seq))
        assert link.probe_read() == w.PROBE_RUNNING
        link.leave()


def test_P14_probe_offered():
    # A link on a MicroPython without SOCK_RAW (or without select.poll()): no probe, and
    # health on such a link is a ValueError
    class NoRaw:
        AF_INET = 2

    class NoPoll:
        POLLIN = 1

    for cls, wlan in ((w.Cyw43Link, FakeRp2Wlan()), (w.Esp32Link, FakeEsp32Wlan())):
        for mod, sel in ((NoRaw(), FakeSelectModule()), (FakeSocketModule(), NoPoll())):
            link = cls(wlan, socket_mod=mod, select_mod=sel, now_ms=Clock(0).now,
                       ticks_diff=fake_ticks_diff)
            assert link.probe_start is None and link.probe_read is None
            w.OWLink(link, "NetA", "pass-a", now_ms=lambda: 0, ticks_diff=fake_ticks_diff)
            try:
                w.OWLink(link, "NetA", "pass-a", now_ms=lambda: 0, ticks_diff=fake_ticks_diff,
                         health_period_ms=1000, health_timeout_ms=300)
                assert False, "accepted health without a probe"
            except ValueError:
                pass
        link = cls(wlan, socket_mod=FakeSocketModule(), select_mod=FakeSelectModule(),
                   now_ms=Clock(0).now, ticks_diff=fake_ticks_diff)
        w.OWLink(link, "NetA", "pass-a", now_ms=lambda: 0, ticks_diff=fake_ticks_diff,
                 health_period_ms=1000, health_timeout_ms=300)

    # Through the manager, on rp2: a probe a period after CONNECTED, its reply read, no rejoin
    clock = Clock(1000)
    mod = FakeSocketModule()
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan, socket_mod=mod, select_mod=FakeSelectModule(), now_ms=clock.now,
                       ticks_diff=fake_ticks_diff)
    r = Rig(link=link, clock=clock, health_period_ms=1000, health_timeout_ms=300)
    r.mgr.start()
    r.advance(100)
    wlan.code = 3
    r.advance(100)
    assert r.state() == w.CONNECTED
    r.advance(1000)
    assert len(mod.sockets) == 1
    mod.sockets[0].queue.append(reply_packet(w._ICMP_ID, sent_seq(mod)))
    r.advance(100)
    assert r.counter("probes") == 1 and r.counter("probe_failures") == 0
    assert mod.sockets[0].closed and r.state() == w.CONNECTED


# ---- BSSID joins ----

def ap(ident):
    """The access point 02:00:00:00:00:ident, as 6 bytes."""
    return bytes([2, 0, 0, 0, 0, ident])


class FakePinLink(FakeScanLink):
    """FakeScanLink with join_bssid(): each join's target in targets (None: by SSID)."""

    def __init__(self, log):
        super().__init__(log)
        self.targets = []

    def join(self, ssid, password):
        self.targets.append(None)
        return super().join(ssid, password)

    def join_bssid(self, ssid, password, bssid, channel):
        started = self.join(ssid, password)
        self.targets[-1] = (bytes(bssid), channel)
        return started

    def add_raw(self, ssid, rssi, bssid, is_open, channel):
        self.scan_results.append({"ssid": ssid, "bssid": bytes(bssid), "rssi_dbm": rssi,
                                  "channel": channel, "open": is_open})

    def add_ap(self, ssid, rssi, ident, is_open, channel):
        self.add_raw(ssid, rssi, ap(ident), is_open, channel)


def pin_rig(networks=None, **config):
    r = Rig(link=FakePinLink([]), networks=THREE if networks is None else networks, **config)
    r.link.log = r.log
    r.link.on_read = r._on_read
    r.link.on_leave = r._on_leave
    r.link.on_join = r._on_join
    return r


def fail_and_rejoin(r):
    """The join in progress fails (AP_NOT_FOUND), then the next join."""
    joins = r.link.joins
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    r.advance(60)
    assert r.last_event().id == w.EVENT_FAILED
    r.set_link(w.LINK_DOWN)
    guard = 0
    while r.link.joins == joins and guard < 2000:
        r.advance(50)
        guard += 1
    assert r.link.joins > joins


def joined_ap(r, k, ssid, ident, channel):
    assert r.link.joined[k][0] == ssid, r.link.joined
    assert r.link.targets[k] == (ap(ident), channel), r.link.targets


def joined_ssid(r, k, ssid):
    assert r.link.joined[k][0] == ssid, r.link.joined
    assert r.link.targets[k] is None, r.link.targets


def latest(r, event_id):
    found = None
    for event in r.events:
        if event.id == event_id:
            found = event
    return found


def test_S44_bssid_pin():
    pinned = [("NetA", "pass-a", ap(0xA1)), ("NetB", "pass-b", bytes(6)),
              ("NetC", None, ap(0xC3))]

    # List order: a pinned network joins through join_bssid() with channel 0, its JOINING
    # event names the access point and the FAILED after it none; the unpinned one by SSID
    r = pin_rig(pinned)
    r.join_now()
    joined_ap(r, 0, "NetA", 0xA1, 0)
    assert latest(r, w.EVENT_JOINING).bssid == ap(0xA1)
    fail_and_rejoin(r)
    assert r.first_event(w.EVENT_FAILED).bssid is None
    joined_ssid(r, 1, "NetB")
    assert latest(r, w.EVENT_JOINING).bssid is None
    fail_and_rejoin(r)
    joined_ap(r, 2, "NetC", 0xC3, 0)

    # After a connection, a drop: the plain retry goes through join_bssid() again
    r = pin_rig(pinned)
    r.connect_now()
    assert r.state() == w.CONNECTED
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert latest(r, w.EVENT_DISCONNECTED).bssid is None
    assert latest(r, w.EVENT_FAILED).bssid is None
    guard = 0
    while r.link.joins < 2 and guard < 2000:
        r.advance(50)
        guard += 1
    joined_ap(r, 1, "NetA", 0xA1, 0)

    # A pending change swaps its pins with its list: on, then off again
    r = pin_rig()
    r.connect_now()
    assert r.mgr.set_networks(pinned)
    guard = 0
    while r.link.joins < 2 and guard < 2000:
        r.advance(50)
        guard += 1
    joined_ap(r, 1, "NetA", 0xA1, 0)
    assert r.mgr.set_networks(THREE)
    while r.link.joins < 3 and guard < 4000:
        r.advance(50)
        guard += 1
    joined_ssid(r, 2, "NetA")

    # The checks: a group address → ValueError (the C OWLINK_ERR_BSSID), a wrong length too; a
    # pin on a link without join_bssid → ValueError (an all-zero one is no pin: accepted)
    def rejects(link, networks):
        try:
            w.OWLink(link, now_ms=lambda: 0, ticks_diff=fake_ticks_diff, networks=networks)
        except ValueError:
            return True
        return False

    group = [("NetA", "pass-a", bytes([1, 0, 0, 0, 0, 1]))]
    assert rejects(FakePinLink([]), group)
    assert rejects(FakePinLink([]), [("NetA", "pass-a", b"\x02\x00")])
    assert rejects(FakeLink([]), pinned)
    assert not rejects(FakeLink([]), [("NetA", "pass-a", bytes(6))])
    m = w.OWLink(FakeLink([]), "NetA", "pass-a", now_ms=lambda: 0, ticks_diff=fake_ticks_diff)
    try:
        m.set_networks(pinned)
        assert False, "accepted a pin on a link without join_bssid"
    except ValueError:
        pass
    assert m.status()["network_change_pending"] is False


def test_S45_scan_chosen_ap():
    # The chosen network's strongest access point, by BSSID and channel
    r = pin_rig(select=w.SELECT_STRONGEST, scan_bssid=True)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.link.add_ap("NetB", -50, 2, False, 11)
    r.link.add_ap("NetC", -60, 3, True, 6)
    r.join_now()
    joined_ap(r, 0, "NetB", 2, 11)
    assert latest(r, w.EVENT_JOINING).bssid == ap(2)

    # Only eligible entries count; the unseen network joins by SSID
    r = pin_rig(select=w.SELECT_STRONGEST, scan_bssid=True)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.link.add_ap("NetC", -60, 3, True, 6)
    r.link.add_ap("NetB", -50, 2, True, 11)
    r.join_now()
    joined_ap(r, 0, "NetC", 3, 6)
    fail_and_rejoin(r)
    joined_ap(r, 1, "NetB", 1, 1)
    fail_and_rejoin(r)
    joined_ssid(r, 2, "NetA")

    # A "" password matches open and secured entries alike; a zero or group BSSID is never a
    # target
    r = pin_rig([("NetD", ""), ("NetE", "pass-e")], select=w.SELECT_STRONGEST, scan_bssid=True)
    r.link.add_ap("NetD", -60, 5, False, 4)
    r.link.add_ap("NetD", -40, 4, True, 3)
    r.join_now()
    joined_ap(r, 0, "NetD", 4, 3)
    r = pin_rig(select=w.SELECT_STRONGEST, scan_bssid=True)
    r.link.add_raw("NetB", -40, bytes(6), False, 2)
    r.link.add_raw("NetB", -45, bytes([3, 0, 0, 0, 0, 7]), False, 2)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.join_now()
    joined_ap(r, 0, "NetB", 1, 1)

    # SEEN: the earliest network seen, its strongest eligible entry
    r = pin_rig(select=w.SELECT_SEEN, scan_bssid=True)
    r.link.add_ap("NetC", -40, 3, True, 6)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.link.add_ap("NetB", -50, 2, False, 11)
    r.join_now()
    joined_ap(r, 0, "NetB", 2, 11)

    # Without scan_bssid: ranked by SSID as before, joined by SSID
    r = pin_rig(select=w.SELECT_STRONGEST)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.link.add_ap("NetB", -50, 2, True, 11)
    r.link.add_ap("NetC", -60, 3, True, 6)
    r.join_now()
    joined_ssid(r, 0, "NetB")

    # A pinned network, also without scan_bssid: seen only through its pinned entry (or a
    # hidden one with the pin), which ranks it and gives the channel
    pinned_b = [("NetA", "pass-a"), ("NetB", "pass-b", ap(1)), ("NetC", None)]
    r = pin_rig(pinned_b, select=w.SELECT_STRONGEST)
    r.link.add_ap("NetB", -40, 2, False, 11)
    r.link.add_ap("NetB", -80, 1, False, 9)
    r.link.add_ap("NetC", -60, 3, True, 6)
    r.join_now()
    joined_ssid(r, 0, "NetC")
    fail_and_rejoin(r)
    joined_ap(r, 1, "NetB", 1, 9)
    r = pin_rig(pinned_b, select=w.SELECT_STRONGEST)
    r.link.add_ap("", -30, 1, False, 9)
    r.link.add_ap("NetC", -60, 3, True, 6)
    r.join_now()
    joined_ap(r, 0, "NetB", 1, 9)

    # One network with two access points: a scan before every join, the first included
    r = pin_rig([("NetB", "pass-b")], select=w.SELECT_STRONGEST, scan_bssid=True)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.link.add_ap("NetB", -50, 2, False, 11)
    r.join_now()
    assert r.link.scan_starts == 1
    joined_ap(r, 0, "NetB", 2, 11)
    fail_and_rejoin(r)
    assert r.link.scan_starts == 2
    joined_ap(r, 1, "NetB", 2, 11)

    # prefer_last with scan_bssid still scans, and targets the last network's entry
    r = pin_rig(select=w.SELECT_STRONGEST, prefer_last=True, scan_bssid=True)
    r.link.add_ap("NetB", -70, 1, False, 1)
    r.link.add_ap("NetC", -50, 3, True, 6)
    r.join_now()
    joined_ap(r, 0, "NetC", 3, 6)
    fail_and_rejoin(r)
    joined_ap(r, 1, "NetB", 1, 1)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    r.mgr.stop()
    r.advance(60)
    r.set_link(w.LINK_DOWN)
    scans = r.link.scan_starts
    r.mgr.start()
    guard = 0
    while r.link.joins < 3 and guard < 2000:
        r.advance(50)
        guard += 1
    assert r.link.scan_starts == scans + 1
    joined_ap(r, 2, "NetB", 1, 1)

    # scan_bssid on a link without join_bssid: ValueError (also with ORDER)
    for link in (FakeScanLink([]), FakeLink([])):
        try:
            w.OWLink(link, "NetA", "pass-a", now_ms=lambda: 0, ticks_diff=fake_ticks_diff,
                     scan_bssid=True)
            assert False, "accepted scan_bssid without join_bssid"
        except ValueError:
            pass


# ---- Cooldowns ----

FOUR = [("NetA", "pass-a"), ("NetB", "pass-b"), ("NetC", None), ("NetD", "pass-d")]
TEN = [("N%d" % i, "pass-%d" % i) for i in range(10)]
TWO = [("NetA", "pass-a"), ("NetB", "pass-b")]


def fail_table(r):
    """Joins to an SSID in r.fail read FAILED with its reason; the others r.link.reading. Each
    join's fake clock goes into r.join_at."""
    r.fail = {}
    r.join_at = []
    plain_read = r.link.read
    plain_join = r.link.join

    def read():
        reading = plain_read()
        if r.link.joined and r.link.joined[-1][0] in r.fail:
            return (w.LINK_FAILED, r.fail[r.link.joined[-1][0]], 201)
        return reading

    def join(ssid, password):
        r.join_at.append(r.clock.t)
        return plain_join(ssid, password)

    r.link.read = read
    r.link.join = join
    return r


def cool_rig(select=w.SELECT_ORDER, networks=None, cooldown_ms=600000, cooldown_failures=3,
             **config):
    """Cooldowns on, with a fixed 1 s backoff and no restarts unless config says otherwise."""
    config.setdefault("backoff_max_ms", 1000)
    config.setdefault("jitter_pct", 0)
    config.setdefault("restart_after_failures", 0)
    r = Rig(networks=THREE if networks is None else networks, select=select,
            cooldown_ms=cooldown_ms, cooldown_failures=cooldown_failures, **config)
    return fail_table(r)


def join_failing(r):
    """start() with every join failing (AP_NOT_FOUND): the first join started and failed."""
    r.mgr.start()
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    r.advance(100)
    assert r.last_event().id == w.EVENT_FAILED


def net(r, index):
    return r.mgr.get_network_state(index)


def run_until_state(r, state):
    guard = 0
    while r.state() != state and guard < 10000:
        r.advance(10)
        guard += 1
    assert r.state() == state


def no_traffic_now(r):
    assert r.mgr.report_no_traffic(r.status()["connection"])
    r.advance(60)
    assert r.last_event().reason == w.NO_TRAFFIC


def joins(r, n):
    for _ in range(n):
        run_until_join(r)


def test_S46_cooldown():
    # NetA not found, NetB and NetC unable to start (DRIVER_ERROR, which doesn't count): after
    # two failed joins NetA cools, and the rounds skip it until its cooldown ends
    r = cool_rig(cooldown_ms=10000, cooldown_failures=2)
    r.fail = {"NetA": w.AP_NOT_FOUND, "NetB": w.DRIVER_ERROR, "NetC": w.DRIVER_ERROR}
    r.join_now()
    run_until_join(r)
    assert net(r, 0) == {"failures": 1, "cooling": False, "cooldown_left_ms": 0}
    joins(r, 3)
    assert joined(r) == ["NetA", "NetB", "NetC", "NetA", "NetB"]
    st = net(r, 0)
    assert st["failures"] == 0 and st["cooling"] and 0 < st["cooldown_left_ms"] <= 10000
    end = r.clock.t + st["cooldown_left_ms"]
    assert net(r, 1)["failures"] == 0 and net(r, 2)["failures"] == 0
    s = r.status()
    assert s["counters"]["cooldowns"] == 1 and s["networks_cooling"] == 1 and s["cooldown_on"]
    for _ in range(30):
        run_until_join(r)
        if joined(r)[-1] == "NetA":
            assert 0 <= fake_ticks_diff(r.join_at[-1], end) < 4000
            break
    else:
        assert False, "NetA never tried again"

    # CONNECTED clears a network's count; LINK_LOST doesn't count; NO_TRAFFIC does. A hollow
    # NetA keeps its count over its next CONNECTED, even after NetB proved traffic; an OK
    # report on NetA then clears it
    r = cool_rig(networks=TWO)
    r.fail = {"NetA": w.AP_NOT_FOUND, "NetB": w.AP_NOT_FOUND}
    r.join_now()
    joins(r, 2)
    assert net(r, 0)["failures"] == 1 and net(r, 1)["failures"] == 1
    del r.fail["NetA"]
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    assert net(r, 0)["failures"] == 0 and net(r, 1)["failures"] == 1
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.last_event().reason == w.LINK_LOST and net(r, 0)["failures"] == 0
    run_until_join(r)
    r.set_link(w.LINK_UP)
    r.advance(60)
    no_traffic_now(r)
    assert net(r, 0)["failures"] == 1
    del r.fail["NetB"]
    run_until_join(r)
    assert joined(r)[-1] == "NetB"
    r.advance(60)
    assert r.state() == w.CONNECTED and net(r, 1)["failures"] == 0
    assert r.mgr.report_traffic_ok(r.status()["connection"])
    r.advance(200)
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    r.fail["NetB"] = w.DRIVER_ERROR
    r.set_link(w.LINK_UP)
    run_until_join(r)
    assert joined(r)[-1] == "NetB"  # the plain retry
    run_until_join(r)
    assert joined(r)[-1] == "NetA"
    r.advance(60)
    assert r.state() == w.CONNECTED and net(r, 0)["failures"] == 1  # unproven: kept
    assert r.mgr.report_traffic_ok(r.status()["connection"])
    r.advance(200)
    assert net(r, 0)["failures"] == 0

    # An answered health probe clears the count too
    r = fail_table(health_rig(networks=TWO, cooldown_ms=600000))
    r.fail = {"NetB": w.DRIVER_ERROR}
    r.connect_now()
    no_traffic_now(r)
    joins(r, 2)
    assert joined(r)[2] == "NetA"
    r.advance(60)
    assert r.state() == w.CONNECTED and net(r, 0)["failures"] == 1
    r.link.probe_answer = w.PROBE_OK
    run_until_probe(r, 1)
    r.advance(200)
    assert net(r, 0)["failures"] == 0

    # Every network cooling: each tried once per round, the soonest-ending first (C, B, A),
    # with no scan (none available to rank)
    r = fail_table(Rig(scan=True, networks=THREE, select=w.SELECT_STRONGEST, cooldown_ms=600000,
                       cooldown_failures=1, backoff_max_ms=1000, jitter_pct=0,
                       restart_after_failures=0))
    r.link.add("NetA", -70)
    r.link.add("NetB", -60)
    r.link.add("NetC", -50)
    r.mgr.start()
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    joins(r, 9)
    assert joined(r) == ["NetC", "NetB", "NetA"] * 3
    assert r.link.scan_starts == 1
    assert r.counter("cooldowns") == 8 and r.status()["networks_cooling"] == 3

    # Every network cooling, the soonest one's join failing uncounted (DRIVER_ERROR, so its
    # cooldown still ends first): tried once in the round, then the next soonest
    r = cool_rig(cooldown_failures=1)
    join_failing(r)
    joins(r, 2)
    r.fail["NetA"] = w.DRIVER_ERROR
    run_until_join(r)
    assert r.status()["networks_cooling"] == 3 and joined(r)[3] == "NetA"
    run_until_join(r)
    assert joined(r)[4] == "NetB"

    # stop() clears every network's count and cooldown (the counters stay); so does a change
    # of networks, running or in IDLE
    r = cool_rig(cooldown_failures=1)
    join_failing(r)
    run_until_join(r)
    assert net(r, 0)["cooling"]
    r.mgr.stop()
    r.advance(60)
    assert r.state() == w.IDLE and not net(r, 0)["cooling"]
    assert r.status()["networks_cooling"] == 0 and r.counter("cooldowns") == 1
    r.mgr.start()
    run_until_join(r)
    r.advance(100)
    assert net(r, 0)["cooling"]
    r.set_link(w.LINK_OFF)
    run_until_state(r, w.STARTING)
    assert net(r, 0)["cooling"]
    r.mgr.set_networks(THREE)
    r.advance(60)
    assert count_events(r, w.EVENT_NETWORK_CHANGED) == 1
    assert not net(r, 0)["cooling"] and r.status()["networks_cooling"] == 0
    r.mgr.stop()
    r.advance(60)
    r.mgr.set_networks(TWO)
    r.advance(60)
    assert r.status()["network_count"] == 2 and not net(r, 0)["cooling"]

    # A hung driver: NetA, NetB, NetA, NetB, NetA all time out, NetA cools at its third; the
    # radio restart clears both (restartable failures), cooldown included
    r = cool_rig(networks=TWO, join_timeout_ms=1000, restart_after_failures=5)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(5)
    assert net(r, 0)["cooling"] and net(r, 1)["failures"] == 2
    assert r.status()["networks_cooling"] == 1
    r.run_restarts(1)
    assert net(r, 0) == {"failures": 0, "cooling": False, "cooldown_left_ms": 0}
    assert net(r, 1)["failures"] == 0 and r.status()["networks_cooling"] == 0

    # NetA's password is wrong (AUTH_FAILED), NetB to NetD time out: the restart after the
    # fifth timeout keeps NetA's two failures, and NetA cools at its third
    r = cool_rig(networks=FOUR, join_timeout_ms=1000, restart_after_failures=5)
    r.fail = {"NetA": w.AUTH_FAILED}
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_restarts(1)
    assert r.counter("failures") == 7
    assert net(r, 0)["failures"] == 2 and not net(r, 0)["cooling"]
    assert [net(r, i)["failures"] for i in (1, 2, 3)] == [0, 0, 0]
    r.run_failures(2)
    assert joined(r)[7:9] == ["NetD", "NetA"] and net(r, 0)["cooling"]

    # ORDER with cooldowns (in rounds), a radio restart, then STARTING's timeout: the next
    # join is the one without cooldowns (NetC), also with prefer_last
    for cooldown_ms, prefer_last in ((0, False), (600000, False), (600000, True)):
        r = Rig(networks=THREE, join_timeout_ms=1000, cooldown_ms=cooldown_ms,
                prefer_last=prefer_last)
        r.join_now()
        r.set_link(w.LINK_JOINING, w.NONE, 1)
        r.run_failures(5)
        r.set_link(w.LINK_OFF)
        r.run_failures(1)
        assert r.link.restarts == 1
        assert r.counter("failures_by_reason")[w.DRIVER_ERROR] == 1
        r.set_link(w.LINK_JOINING, w.NONE, 1)
        run_until_join(r)
        assert len(joined(r)) == 6 and joined(r)[5] == "NetC", (cooldown_ms, prefer_last)

    # STRONGEST: the interface off during a scan, then a scan that fails: list order goes on
    # from the last join (NetA failed: NetB next)
    r = Rig(scan=True, networks=THREE, select=w.SELECT_STRONGEST)
    r.link.add("NetB", -50)
    r.link.add("NetC", -60)
    r.mgr.start()
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    joins(r, 3)
    assert joined(r)[2] == "NetA"
    r.link.scan_answer = w.SCAN_RUNNING
    run_until_state(r, w.SCANNING)
    r.set_link(w.LINK_OFF)
    r.advance(60)
    assert r.state() == w.BACKOFF and r.last_event().reason == w.DRIVER_ERROR
    r.set_link(w.LINK_FAILED, w.AP_NOT_FOUND, 201)
    r.link.scan_answer = w.SCAN_FAILED
    run_until_join(r)
    assert r.link.scan_starts == 3 and joined(r)[3] == "NetB"

    # ORDER with cooldowns and nothing cooling: S29's order; the status shows the latest tried
    r = Rig(networks=THREE, join_timeout_ms=1000, cooldown_ms=600000, cooldown_failures=10)
    r.join_now()
    r.set_link(w.LINK_JOINING, w.NONE, 1)
    r.run_failures(1)
    assert r.status()["ssid"] == "NetA"
    r.run_failures(4)
    r.run_restarts(1)
    run_until_join(r)
    assert joined(r) == ["NetA", "NetB", "NetC", "NetA", "NetB", "NetC"]

    # prefer_last with the last connected network cooling: skipped, and the scan isn't skipped
    # for it
    r = fail_table(Rig(scan=True, networks=THREE, select=w.SELECT_STRONGEST, prefer_last=True,
                       cooldown_ms=600000, cooldown_failures=1, backoff_max_ms=1000,
                       jitter_pct=0, restart_after_failures=0))
    r.link.add("NetA", -70)
    r.link.add("NetB", -60)
    r.link.add("NetC", -50)
    r.fail = {"NetA": w.DRIVER_ERROR, "NetB": w.DRIVER_ERROR}
    r.mgr.start()
    r.set_link(w.LINK_UP)
    run_until_join(r)
    r.advance(60)
    assert r.state() == w.CONNECTED and r.status()["ssid"] == "NetC"
    no_traffic_now(r)
    assert net(r, 2)["cooling"]
    joins(r, 2)
    assert r.link.scan_starts == 2
    run_until_join(r)
    assert r.link.scan_starts == 3
    assert joined(r)[1:4] == ["NetB", "NetA", "NetB"]

    # STRONGEST / SEEN with the strongest / earliest seen network cooling: the next available
    # seen one; none seen available: the first available in list order (NetA, not NetD)
    for select, results, cools, expect in (
            (w.SELECT_STRONGEST, (("NetB", -60), ("NetC", -50)), "NetC",
             ["NetC", "NetB", "NetA", "NetD", "NetB"]),
            (w.SELECT_SEEN, (("NetC", -50), ("NetB", -60)), "NetB",
             ["NetB", "NetC", "NetA", "NetD", "NetC"])):
        r = fail_table(Rig(scan=True, networks=FOUR, select=select, cooldown_ms=600000,
                           cooldown_failures=1, backoff_max_ms=1000, jitter_pct=0,
                           restart_after_failures=0))
        for ssid, rssi in results:
            r.link.add(ssid, rssi)
        r.fail = {ssid: w.DRIVER_ERROR for ssid, _ in FOUR}
        r.fail[cools] = w.AP_NOT_FOUND
        r.mgr.start()
        joins(r, 5)
        assert joined(r) == expect, select
        assert r.link.scan_starts == 2

    # Without scan_bssid: one network cooling, two available: a scan; two cooling: none
    r = fail_table(Rig(scan=True, networks=THREE, select=w.SELECT_STRONGEST, cooldown_ms=600000,
                       cooldown_failures=1, backoff_max_ms=1000, jitter_pct=0,
                       restart_after_failures=0))
    r.link.add("NetA", -70)
    r.link.add("NetB", -60)
    r.link.add("NetC", -50)
    r.fail = {"NetC": w.AP_NOT_FOUND, "NetA": w.DRIVER_ERROR, "NetB": w.DRIVER_ERROR}
    r.mgr.start()
    joins(r, 3)
    r.fail["NetB"] = w.AP_NOT_FOUND
    run_until_join(r)
    assert r.link.scan_starts == 2 and joined(r)[3] == "NetB"
    joins(r, 2)
    assert r.link.scan_starts == 2 and joined(r)[4:6] == ["NetA", "NetA"]

    # A plain retry ignores cooldowns: NetB, cooling and unproven, connected through the
    # fallback, drops: its plain retry is NetB
    r = cool_rig(networks=TWO, cooldown_failures=1)
    r.fail = {"NetA": w.AP_NOT_FOUND}
    r.join_now()
    run_until_join(r)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    no_traffic_now(r)
    run_until_join(r)
    assert joined(r)[2] == "NetA"  # every network cooling: the untried one
    run_until_join(r)
    assert joined(r)[3] == "NetB"  # a new round: the soonest-ending
    r.advance(60)
    assert r.state() == w.CONNECTED and net(r, 1)["cooling"]
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    run_until_join(r)
    assert joined(r)[4] == "NetB" and net(r, 1)["cooling"]


def test_S47_cooldown_config_and_view():
    # cooldown_failures 0 with cooldowns on: ValueError; with them off: valid. cooldown_ms at
    # most 2^28
    assert rejects(cooldown_ms=1000, cooldown_failures=0)
    assert not rejects(cooldown_ms=1000, cooldown_failures=1)
    assert not rejects(cooldown_ms=0, cooldown_failures=0)
    assert not rejects(cooldown_ms=1 << 28)
    assert rejects(cooldown_ms=(1 << 28) + 1)
    assert rejects(cooldown_ms=-1)
    assert rejects(cooldown_failures=256)
    assert rejects(cooldown_failures=-1)

    # Cooldowns off (cooldown_failures 3, then 0): every network failing writes no slot; no
    # cooldown, every state zero, and list order as in 0.9.1 (the status on the next network)
    for failures in (3, 0):
        r = Rig(networks=THREE, cooldown_failures=failures)
        join_failing(r)
        assert r.status()["ssid"] == "NetB"
        r.run_failures(4)
        assert r.counter("failures") == 5
        assert joined(r) == ["NetA", "NetB", "NetC", "NetA", "NetB"]
        s = r.status()
        assert not s["cooldown_on"] and s["networks_cooling"] == 0
        assert s["counters"]["cooldowns"] == 0
        for i in range(3):
            assert net(r, i) == {"failures": 0, "cooling": False, "cooldown_left_ms": 0}
        assert all(slot[0] == 0xFF for slot in r.mgr._slots)

    # get_network_state(): None unless 0 <= index < the number of networks
    r = cool_rig(cooldown_ms=60000, cooldown_failures=1)
    join_failing(r)
    assert net(r, 0)["cooling"]
    assert net(r, 3) is None and net(r, -1) is None and net(r, 256) is None

    # The values (NetA failing, NetB and NetC uncounted): the time left counts down with the
    # clock; at its end, not cooling
    r = cool_rig(cooldown_ms=10000, cooldown_failures=2)
    r.fail = {"NetA": w.AP_NOT_FOUND, "NetB": w.DRIVER_ERROR, "NetC": w.DRIVER_ERROR}
    r.join_now()
    run_until_join(r)
    assert net(r, 0) == {"failures": 1, "cooling": False, "cooldown_left_ms": 0}
    joins(r, 3)
    st = net(r, 0)
    left = st["cooldown_left_ms"]
    assert st["failures"] == 0 and st["cooling"] and 1000 < left <= 10000
    r.clock.add(1000)
    assert net(r, 0)["cooldown_left_ms"] == left - 1000
    r.clock.add(left - 1000)
    assert net(r, 0) == {"failures": 0, "cooling": False, "cooldown_left_ms": 0}
    assert r.status()["networks_cooling"] == 0 and r.counter("cooldowns") == 1

    # The cooldown ends cooldown_ms after the failure's commit, exactly; a choice at that very
    # clock reading takes NetA (no longer cooling), where one a ms earlier would take NetB
    r = cool_rig(cooldown_ms=10000, cooldown_failures=1)
    r.fail = {"NetA": w.AP_NOT_FOUND, "NetB": w.DRIVER_ERROR, "NetC": w.DRIVER_ERROR}
    r.join_now()
    end = r.first_event(w.EVENT_FAILED).tick + 10000
    assert net(r, 0)["cooldown_left_ms"] == fake_ticks_diff(end, r.clock.t)
    joins(r, 2)
    assert joined(r)[2] == "NetC"
    r.clock.add(50)
    r.mgr.poll()  # NetC fails: BACKOFF, every network tried
    assert r.state() == w.BACKOFF and fake_ticks_diff(end, r.clock.t) > 1000
    r.clock.add(fake_ticks_diff(end, r.clock.t))
    r.mgr.poll()
    assert joined(r) == ["NetA", "NetB", "NetC", "NetA"]


def test_S49_cooldown_slots():
    # A fresh manager: eight free slots. Network 0's first failure takes one, which every read
    # then finds
    r = cool_rig(networks=TEN[:9])
    assert [slot[0] for slot in r.mgr._slots] == [0xFF] * 8
    r.fail = {"N1": w.DRIVER_ERROR, "N8": w.DRIVER_ERROR}
    join_failing(r)
    run_until_join(r)
    assert sum(1 for slot in r.mgr._slots if slot[0] == 0) == 1
    assert net(r, 0)["failures"] == 1

    # Nine networks, N1 and N8 not counted in the first round: seven slots taken. In the
    # second, N1 takes the free slot; N8 then replaces the slot not cooling with the fewest
    # failures (N1's, not the lowest slot)
    joins(r, 8)
    assert joined(r)[9] == "N0"
    r.fail = {}
    joins(r, 9)
    assert joined(r)[17:19] == ["N8", "N0"]
    assert [net(r, i)["failures"] for i in (8, 1, 0, 2, 7)] == [1, 0, 2, 2, 2]

    # Ten networks, each failure a cooldown: the slots fill, then (all eight cooling) N8 and N9
    # replace the slots whose cooldowns end soonest (N0's and N1's)
    r = cool_rig(networks=TEN, cooldown_failures=1)
    join_failing(r)
    joins(r, 10)
    assert [net(r, i)["cooling"] for i in (8, 9, 2, 0, 1)] == [True, True, True, False, False]
    assert r.status()["networks_cooling"] == 8 and r.counter("cooldowns") == 10
    assert joined(r)[10] == "N0"


# ---- Event history ----

def hist_start(r):
    """The number before the oldest kept: where a reader starts."""
    st = r.status()
    return (st["counters"]["events"] - st["history_count"]) & 0xFFFFFFFF


def two_events(r):
    """STOPPED then STARTED, from the requests (any state but IDLE)."""
    r.mgr.stop()
    r.clock.add(100)
    r.mgr.poll()
    r.mgr.start()
    r.clock.add(100)
    r.mgr.poll()


def history_rig():
    return pin_rig(networks=[("NetA", "pass-a", ap(1)), ("NetB", "pass-b")])


def test_S50_history():
    # A history of 4: STARTED, JOINING NetA (pinned), FAILED, JOINING NetB, CONNECTED: the
    # first is dropped; each entry is its event, numbered as the callbacks' events
    r = history_rig()
    r.mgr.set_history(4)
    st = r.status()
    assert st["history_capacity"] == 4 and st["history_count"] == 0
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    failed = latest(r, w.EVENT_FAILED)
    r.set_link(w.LINK_DOWN)
    run_until_join(r)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    st = r.status()
    assert st["counters"]["events"] == 5 and st["history_count"] == 4
    assert [e.number for e in r.events] == [1, 2, 3, 4, 5]
    assert hist_start(r) == 1
    e = r.mgr.get_history(1)
    assert e["number"] == 2 and e["id"] == w.EVENT_JOINING and e["ssid"] == "NetA"
    assert e["bssid"] == ap(1) and e["at_ms"] == r.events[1].tick - 1000
    e = r.mgr.get_history(2)
    assert (e["number"], e["id"], e["reason"], e["raw"]) == (3, w.EVENT_FAILED, w.AUTH_FAILED, 202)
    assert e["retry_ms"] == failed.retry_ms and e["ssid"] == "NetA" and e["bssid"] is None
    e = r.mgr.get_history(3)
    assert e["id"] == w.EVENT_JOINING and e["ssid"] == "NetB" and e["bssid"] is None
    e = r.mgr.get_history(4)
    assert e["number"] == 5 and e["id"] == w.EVENT_CONNECTED
    assert e["connection"] == r.status()["connection"]
    assert r.mgr.get_history(5) is None             # none newer
    assert r.mgr.get_history(0)["number"] == 2      # behind: the oldest

    # A drop: DISCONNECTED then FAILED, the same clock; inside the DISCONNECTED callback both
    # are already numbered and kept
    seen = []

    def cb(ev):
        r._on_event(ev)
        if ev.id == w.EVENT_DISCONNECTED:
            following = r.mgr.get_history(ev.number)
            seen.append(r.counter("events") == ev.number + 1 and following is not None and
                        following["id"] == w.EVENT_FAILED)

    r.mgr.set_event_cb(cb)
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert seen == [True]
    e = r.mgr.get_history(5)
    e2 = r.mgr.get_history(6)
    assert e["id"] == w.EVENT_DISCONNECTED and e["reason"] == w.LINK_LOST and e["ssid"] == "NetB"
    assert e2["id"] == w.EVENT_FAILED and e["at_ms"] == e2["at_ms"]
    assert hist_start(r) == 3

    # The age is worked out at each read
    e = r.mgr.get_history(6)
    r.clock.add(1000)
    e2 = r.mgr.get_history(6)
    assert e2["age_ms"] == e["age_ms"] + 1000 and e2["at_ms"] == e["at_ms"]

    # No callback: still numbered and kept
    n = r.counter("events")
    r.mgr.set_event_cb(None)
    two_events(r)
    assert r.counter("events") == n + 2 and r.mgr.get_history(n)["id"] == w.EVENT_STOPPED
    r.mgr.set_event_cb(r._on_event)

    # Off: nothing kept, the numbering goes on
    r.mgr.set_history(0)
    st = r.status()
    assert st["history_capacity"] == 0 and st["history_count"] == 0
    n = r.counter("events")
    two_events(r)
    assert r.counter("events") == n + 2 and r.mgr.get_history(0) is None

    # Set while running: emptied, the numbering continued
    r.mgr.set_history(4)
    two_events(r)
    assert r.status()["history_count"] == 2
    assert r.mgr.get_history(hist_start(r))["number"] == n + 3
    r.mgr.set_history(4)
    assert r.status()["history_count"] == 0
    two_events(r)
    assert r.status()["history_count"] == 2

    # A smaller history after the ring passed its slot 4: the newest four kept, in order
    r.mgr.set_history(8)
    for _ in range(3):
        two_events(r)
    r.mgr.set_history(4)
    n = r.counter("events")
    for _ in range(3):
        two_events(r)
    assert r.status()["history_count"] == 4
    after = hist_start(r)
    numbers = []
    while True:
        e = r.mgr.get_history(after)
        if e is None:
            break
        numbers.append(e["number"])
        after = e["number"]
    assert numbers == [n + 3, n + 4, n + 5, n + 6]

    # The numbers wrap: 4294967294, 4294967295, 0, 1; a reader started from the status reads
    # every one
    r.mgr.set_history(4)
    r.mgr.counters["events"] = 0xFFFFFFFD
    two_events(r)
    two_events(r)
    assert r.counter("events") == 1
    after = hist_start(r)
    assert after == 0xFFFFFFFD
    numbers = []
    while True:
        e = r.mgr.get_history(after)
        if e is None:
            break
        numbers.append(e["number"])
        after = e["number"]
    assert numbers == [0xFFFFFFFE, 0xFFFFFFFF, 0, 1]
    assert r.mgr.get_history(0xFFFFFFF0)["number"] == 0xFFFFFFFE   # behind, across the wrap
    assert r.mgr.get_history(-3)["number"] == 0xFFFFFFFE           # -3 is 0xFFFFFFFD

    # A new OWLink starts at 1
    r = Rig()
    r.join_now()
    assert [e.number for e in r.events] == [1, 2] and r.counter("events") == 2


def test_S51_history_config():
    # set_history(): 0 (off) to 65535; anything else raises ValueError
    r = Rig()
    for count in (-1, 65536, True, 1.5, "4", None):
        try:
            r.mgr.set_history(count)
            assert False, "accepted %r" % (count,)
        except ValueError:
            pass
    r.mgr.set_history(65535)
    assert r.status()["history_capacity"] == 65535
    r.mgr.set_history(0)
    assert r.status()["history_capacity"] == 0


def test_C08_history_lines():
    # Each kind of line: a pinned join's BSSID, a failure's reason, code and retry, a
    # connection's number, an interruption's reason without a code, a DISCONNECTED's code
    r = history_rig()
    r.mgr.set_history(8)
    r.join_now()
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    r.set_link(w.LINK_DOWN)
    run_until_join(r)
    r.set_link(w.LINK_UP)
    r.advance(60)
    r.set_link(w.LINK_JOINING, w.NONE, 7)
    r.advance(60)
    lines = w.history_lines(r.mgr)
    assert len(lines) == 8 and lines[0] == "History     : 7 of 7 events", lines
    tails = [line.split(" s ago: ", 1)[1] for line in lines[1:]]
    assert tails == ["STARTED NetA", "JOINING NetA (02:00:00:00:00:01)",
                     "FAILED NetA, AUTH_FAILED (code 202), retry in 0.5 s", "JOINING NetB",
                     "CONNECTED NetB, connection 1", "DISCONNECTED NetB, LINK_LOST (code 0)",
                     "LINK_INTERRUPTED NetB, LINK_LOST"], tails
    assert [line.split(" ", 1)[0] for line in lines[1:]] == ["#%d" % n for n in range(1, 8)]

    # Off
    assert w.history_lines(Rig().mgr) == ["History     : off"]

    # Across the wrap: 4294967295, 0, 1, 2, all shown
    r = Rig()
    r.mgr.start()
    r.set_link(w.LINK_OFF)
    r.clock.add(10)
    r.mgr.poll()
    r.mgr.set_history(4)
    r.mgr.counters["events"] = 0xFFFFFFFE
    two_events(r)
    two_events(r)
    lines = w.history_lines(r.mgr)
    assert lines[0] == "History     : 4 of 2 events"
    assert [line.split(" ", 1)[0] for line in lines[1:]] == ["#4294967295", "#0", "#1", "#2"]

    # The longest line, whole: the entry made so, the clock moved on
    r.mgr.set_history(1)
    r.mgr.counters["events"] = 0xFFFFFFFE
    r.mgr.stop()
    r.clock.add(100)
    r.mgr.poll()
    entry = r.mgr._history[0]
    entry.update({"id": w.EVENT_FAILED, "reason": w.RECOVERY_TIMEOUT, "raw": -2147483648,
                  "retry_ms": 4294967295, "ssid": "x" * 32, "bssid": None,
                  "at_ms": r.mgr._clock_at(r.clock.now()) - 4294967295999})
    lines = w.history_lines(r.mgr)
    assert lines[1] == ("#4294967295 4294967295.9 s ago: FAILED " + "x" * 32 +
                        ", RECOVERY_TIMEOUT (code -2147483648), retry in 4294967.2 s"), lines
    assert len(lines[1]) == 130


def test_C07_status_bssid():
    # The BSSID line where the link reports one, after Channel; a link whose info() has no
    # "bssid" key (FakeLink's) shows none
    r = pin_rig()
    r.connect_now()
    r.link.info = lambda: {"ip": "192.168.1.23", "rssi": -54, "channel": None,
                           "bssid": bytes([2, 0x11, 0x22, 0x33, 0x44, 0x55])}
    assert "BSSID       : 02:11:22:33:44:55" in w.status_lines(r.mgr)
    r = Rig()
    r.connect_now()
    assert not any(line.startswith("BSSID") for line in w.status_lines(r.mgr))
    assert not any(line.startswith("Cooldown") for line in w.status_lines(r.mgr))

    # The Cooldown line with cooldowns on: the networks cooling now, the cooldowns so far
    r = cool_rig(cooldown_ms=60000, cooldown_failures=1)
    join_failing(r)
    run_until_join(r)
    run_until_join(r)
    assert "Cooldown    : 2 cooling, 2 cooldowns" in w.status_lines(r.mgr)


def test_P15_link_join_bssid():
    # rp2: connect() with bssid= and never channel= (the CYW43439 fails a join with the hint);
    # the join's bookkeeping as join()'s
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan)
    assert link.join_bssid("NetA", "pass-a", ap(1), 6)
    assert wlan.connect_kwargs == {"bssid": ap(1)}
    assert link.join_bssid("NetA", "pass-a", ap(1), 0)
    assert wlan.connect_kwargs == {"bssid": ap(1)}
    wlan.code = 0
    assert link.read() == (w.LINK_FAILED, w.CONNECT_FAILED, 0)  # armed, as join() arms

    # An old link still up at the join: JOINING until it is seen gone (as P09)
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan)
    wlan.code = 3
    wlan.connect = lambda ssid, key, **kw: wlan.calls.append("connect")
    assert link.join_bssid("NetB", "pass-b", ap(2), 0)
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 1
    assert link.read()[0] == w.LINK_JOINING
    wlan.code = 3
    assert link.read()[0] == w.LINK_UP

    # A leave pending: the join supersedes it
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan)
    assert link.join("NetA", "pass-a")
    wlan.code = 3
    assert link.read()[0] == w.LINK_UP
    wlan.disconnect = lambda: wlan.calls.append("disconnect")  # the link stays up
    link.leave()
    assert link.read()[0] == w.LINK_LEAVING
    assert link.join_bssid("NetB", "pass-b", ap(2), 0)
    assert link.read()[0] != w.LINK_LEAVING

    # rp2 refusing: False, not armed
    wlan = FakeRp2Wlan()
    link = w.Cyw43Link(wlan)

    def refuse(ssid, key, **kw):
        raise OSError(1)

    wlan.connect = refuse
    assert not link.join_bssid("NetA", "pass-a", ap(1), 0)
    wlan.code = 0
    assert link.read()[0] == w.LINK_DOWN

    # ESP32: connect() with bssid= (no channel); a stale code reads as no news, as join()'s
    for mp in ((1, 21), (1, 24)):
        wlan = FakeEsp32Wlan(mp)
        link = w.Esp32Link(wlan)
        assert link.join_bssid("NetA", "pass-a", ap(1), 6)
        assert wlan.connect_kwargs == {"bssid": ap(1)}
        wlan = FakeEsp32Wlan(mp)
        link = w.Esp32Link(wlan)
        assert link.join("NetA", "pass-a")
        wlan.code = 201
        assert link.read()[1] == w.AP_NOT_FOUND
        assert link.join_bssid("NetA", "pass-a", ap(1), 0)
        assert link.read()[1] == w.NONE  # the previous attempt's code: no news
        for error in (OSError, RuntimeError):
            wlan = FakeEsp32Wlan(mp)
            link = w.Esp32Link(wlan)
            wlan.fails = error
            assert not link.join_bssid("NetA", "pass-a", ap(1), 0)

    # Both links offer it; the host link doesn't
    assert getattr(w.HostLink(), "join_bssid", None) is None


# ---- Roaming ----

ONE_A = [("NetA", "pass-a")]  # test credentials only


class FakeRoamLink(FakePinLink):
    """FakePinLink whose info() reports rssi and bssid (None: none); leave() can turn the
    reading to LINK_LEAVING, and the latest scan_start() is timed on the fake clock."""

    def __init__(self, log, clock):
        super().__init__(log)
        self.clock = clock
        self.rssi = -80
        self.bssid = ap(1)
        self.leaving_after_leave = False
        self.scan_at = None

    def leave(self):
        super().leave()
        if self.leaving_after_leave:
            self.reading = (w.LINK_LEAVING, w.NONE, 0)

    def scan_start(self):
        self.scan_at = self.clock.t
        return super().scan_start()

    def info(self):
        return {"ip": "192.168.1.23", "rssi": self.rssi, "channel": None, "bssid": self.bssid}


class FakeRoamProbeLink(FakeRoamLink):
    """FakeRoamLink with the probe: whether probe_start() sends one, what probe_read() answers,
    and when the latest started."""

    def __init__(self, log, clock):
        super().__init__(log, clock)
        self.probe_start_ok = True
        self.probe_answer = w.PROBE_RUNNING
        self.probe_starts = 0
        self.probe_at = None

    def probe_start(self, target, timeout_ms):
        self.probe_starts += 1
        self.probe_at = self.clock.t
        self.log.append("probe")
        return self.probe_start_ok

    def probe_read(self):
        return self.probe_answer


def roam_config(**config):
    """Roaming on the weak-signal trigger: an RSSI below -75 dBm, read every second; roam scans
    at least 10 s apart, a 3 s scan timeout; a fixed 1 s backoff, no restarts."""
    base = {"roam_rssi_dbm": -75, "roam_check_ms": 1000, "roam_scan_min_ms": 10000,
            "scan_timeout_ms": 3000, "backoff_max_ms": 1000, "jitter_pct": 0,
            "restart_after_failures": 0}
    base.update(config)
    return base


def roam_rig(networks=None, probe=False, **config):
    """A manager on the roaming link (networks: NetA alone by default), connected (its first
    join, at 1150) with info() reporting ap(1) at -80 dBm; no scan results; r.fail fails joins."""
    clock = Clock(1000)
    link = (FakeRoamProbeLink if probe else FakeRoamLink)([], clock)
    r = Rig(link=link, clock=clock, networks=ONE_A if networks is None else networks,
            **roam_config(**config))
    r.link.log = r.log
    r.link.on_read = r._on_read
    r.link.on_leave = r._on_leave
    r.link.on_join = r._on_join
    fail_table(r)
    r.connect_now()
    assert r.state() == w.CONNECTED
    return r


def poll_after(r, ms):
    r.clock.add(ms)
    r.mgr.poll()


def poll_until(r, attribute):
    """Poll 10 ms apart until the link's counter attribute has grown, and no further."""
    before = getattr(r.link, attribute)
    guard = 0
    while getattr(r.link, attribute) == before and guard < 100000:
        poll_after(r, 10)
        guard += 1
    assert getattr(r.link, attribute) > before


def wait_never_zero(r, ms):
    """Poll whenever due for ms: every wait above 0 (never polling again at once)."""
    left = ms
    while left > 0:
        wait = r.mgr.poll()
        assert 0 < wait <= r.mgr.poll_period_ms, wait
        step = min(wait, left)
        r.clock.add(step)
        left -= step


def events_of(r, event_id):
    return sum(1 for event in r.events if event.id == event_id)


def check_roam_event(r, ssid, ident):
    """The latest JOINING is a roam's to ap(ident) on ssid, right after a DISCONNECTED with
    ROAMING."""
    joining = latest(r, w.EVENT_JOINING)
    edge = latest(r, w.EVENT_DISCONNECTED)
    assert joining.reason == w.ROAMING and joining.bssid == ap(ident) and joining.ssid == ssid
    assert edge.reason == w.ROAMING and edge.raw == 0
    assert r.events.index(edge) + 1 == r.events.index(joining)


def roam_until_joining(r):
    """Poll until the roam's JOINING (the second), and no further."""
    guard = 0
    while events_of(r, w.EVENT_JOINING) < 2 and guard < 100000:
        poll_after(r, 10)
        guard += 1
    assert r.state() == w.JOINING and r.mgr._roam_join


def test_S52_weak_signal_roam():
    # Two weak reads (-80 below -75) start a scan; an access point of the same SSID 10 dB
    # stronger: leave(), DISCONNECTED then JOINING with ROAMING, join_bssid() to its BSSID and
    # channel, CONNECTED
    r = roam_rig()
    r.link.add_ap("NetA", -70, 2, False, 11)
    r.advance(1000)
    assert r.link.scan_starts == 0  # one weak read
    r.advance(1500)
    assert r.link.scan_starts == 1 and r.link.scan_at == 3150
    assert r.state() == w.CONNECTED
    assert r.logged("scan", "leave", "cb:DISCONNECTED", "cb:JOINING", "join", "cb:CONNECTED")
    check_roam_event(r, "NetA", 2)
    joined_ap(r, 1, "NetA", 2, 11)
    assert r.link.joined[1] == ("NetA", "pass-a")
    st = r.status()
    c = st["counters"]
    assert (c["roams"], c["roam_scans"], c["join_attempts"], c["join_successes"],
            c["disconnects"], c["failures"]) == (1, 1, 2, 2, 1, 0)
    assert c["failures_by_reason"][w.ROAMING] == 0 and st["roam_on"]

    # One weak read, then a strong one: no scan. Weak again twice: a scan
    r = roam_rig()
    r.advance(1000)
    r.link.rssi = -60
    r.advance(5000)
    assert r.link.scan_starts == 0
    r.link.rssi = -80
    r.advance(1000)
    assert r.link.scan_starts == 0  # the strong reads counted from 0 again
    r.advance(1100)
    assert r.link.scan_starts == 1

    # An RSSI equal to roam_rssi_dbm is not weak
    r = roam_rig()
    r.link.rssi = -75
    r.advance(5000)
    assert r.link.scan_starts == 0

    # A candidate only 5 dB stronger: no move (the margin is 8); exactly 8 dB: the move
    r = roam_rig()
    r.link.add_ap("NetA", -75, 2, False, 11)
    r.advance(2500)
    assert r.link.scan_starts == 1 and r.link.joins == 1 and r.state() == w.CONNECTED
    assert r.counter("roams") == 0
    r = roam_rig()
    r.link.add_ap("NetA", -72, 2, False, 11)
    r.advance(2500)
    joined_ap(r, 1, "NetA", 2, 11)

    # The current access point, a zero and a group BSSID are never chosen; nor an open access
    # point of a secured network
    r = roam_rig()
    r.link.add_ap("NetA", -40, 1, False, 1)
    r.link.add_raw("NetA", -41, bytes(6), False, 1)
    r.link.add_raw("NetA", -42, bytes([3, 0, 0, 0, 0, 7]), False, 1)
    r.link.add_ap("NetA", -43, 4, True, 1)
    r.link.add_ap("NetA", -71, 3, False, 9)
    r.advance(2500)
    joined_ap(r, 1, "NetA", 3, 9)
    r = roam_rig()
    r.link.add_ap("NetA", -43, 4, True, 1)
    r.advance(2500)
    assert r.link.scan_starts == 1 and r.link.joins == 1

    # A pinned network never roams (ROAM_SAME_SSID)
    r = roam_rig([("NetA", "pass-a", ap(1))])
    r.link.add_ap("NetA", -50, 2, False, 11)
    r.advance(2500)
    assert r.link.scan_starts == 1 and r.link.joins == 1

    # A second trigger within roam_scan_min_ms waits, and scans when it ends
    r = roam_rig()
    r.advance(2500)
    assert r.link.scan_starts == 1
    first = r.link.scan_at
    r.advance(first + 9990 - r.clock.t)
    assert r.link.scan_starts == 1
    r.advance(20)
    assert r.link.scan_starts == 2 and r.link.scan_at == first + 10000

    # After a roam scan the weak reads count from 0: with a 1 s minimum, the next scan comes
    # two reads (2 s) after it
    r = roam_rig(roam_scan_min_ms=1000)
    r.advance(2500)
    first = r.link.scan_at
    r.advance(first + 1990 - r.clock.t)
    assert r.link.scan_starts == 1
    r.advance(20)
    assert r.link.scan_starts == 2 and r.link.scan_at == first + 2000

    # A scan that never ends: given up at scan_timeout_ms (3025, off the poll period's beat),
    # no move; a failed scan: no move
    r = roam_rig(scan_timeout_ms=3025)
    r.link.add_ap("NetA", -50, 2, False, 11)
    r.link.scan_answer = w.SCAN_RUNNING
    r.advance(2200)
    assert r.link.scan_starts == 1 and r.mgr._roam_scanning
    r.advance(r.link.scan_at + 3020 - r.clock.t)
    assert r.mgr._roam_scanning
    r.advance(10)
    assert not r.mgr._roam_scanning and r.link.joins == 1 and r.state() == w.CONNECTED
    r = roam_rig()
    r.link.add_ap("NetA", -50, 2, False, 11)
    r.link.scan_answer = w.SCAN_FAILED
    r.advance(2500)
    assert r.link.scan_starts == 1 and not r.mgr._roam_scanning and r.link.joins == 1

    # No RSSI: no weak read, and at the decision no move; an RSSI without a BSSID: no move
    r = roam_rig()
    r.link.add_ap("NetA", -50, 2, False, 11)
    r.link.rssi = None
    r.advance(5000)
    assert r.link.scan_starts == 0
    r.link.rssi = -80
    r.link.scan_answer = w.SCAN_RUNNING
    r.advance(2000)
    assert r.link.scan_starts == 1
    r.link.rssi = None
    r.link.scan_answer = w.SCAN_DONE
    r.advance(100)
    assert not r.mgr._roam_scanning and r.link.joins == 1
    r = roam_rig()
    r.link.add_ap("NetA", -50, 2, False, 11)
    r.link.scan_answer = w.SCAN_RUNNING
    r.advance(2100)
    assert r.link.scan_starts == 1
    r.link.bssid = None
    r.link.scan_answer = w.SCAN_DONE
    r.advance(100)
    assert not r.mgr._roam_scanning and r.link.joins == 1


def test_S53_periodic_roam():
    # roam_scan_ms alone: a scan every period while connected, the first a period after
    # CONNECTED, each next a period after the latest scan's start
    r = roam_rig(roam_rssi_dbm=0, roam_scan_ms=20000)
    r.advance(19900)
    assert r.link.scan_starts == 0
    r.advance(100)
    assert r.link.scan_starts == 1 and r.link.scan_at == 21150
    r.advance(20000)
    assert r.link.scan_starts == 2 and r.link.scan_at == 41150
    assert r.status()["roam_on"]

    # Both triggers: a weak trigger between periods scans (once the minimum has passed) and
    # moves the next periodic scan a period after it
    r = roam_rig(roam_scan_ms=20000, roam_scan_min_ms=5000)
    r.link.rssi = -60
    r.advance(20100)
    assert r.link.scan_starts == 1 and r.link.scan_at == 21150
    r.link.rssi = -80
    r.advance(5000)  # weak at 22150 and 23150: asked, held by the minimum until 26150
    r.link.rssi = -60
    assert r.link.scan_starts == 2 and r.link.scan_at == 26150
    r.advance(19800)
    assert r.link.scan_starts == 2
    r.advance(100)
    assert r.link.scan_starts == 3 and r.link.scan_at == 46150

    # roam_scan_min_ms holds a periodic scan: a 5 s period with a 10 s minimum scans every 10 s
    r = roam_rig(roam_rssi_dbm=0, roam_scan_ms=5000)
    r.advance(5100)
    assert r.link.scan_at == 6150
    r.advance(9800)
    assert r.link.scan_starts == 1
    r.advance(200)
    assert r.link.scan_starts == 2 and r.link.scan_at == 16150
    r.advance(10000)
    assert r.link.scan_starts == 3 and r.link.scan_at == 26150


def test_S54_roam_scope():
    # ROAM_LIST: another network of the list, stronger by the margin: the move to it
    r = roam_rig(THREE, roam_scope=w.ROAM_LIST)
    r.link.add_ap("NetB", -60, 5, False, 3)
    r.advance(2500)
    check_roam_event(r, "NetB", 5)
    assert latest(r, w.EVENT_DISCONNECTED).ssid == "NetA"
    joined_ap(r, 1, "NetB", 5, 3)
    assert r.link.joined[1] == ("NetB", "pass-b") and r.status()["ssid"] == "NetB"

    # ROAM_SAME_SSID (the default) ignores the other networks
    r = roam_rig(THREE)
    r.link.add_ap("NetB", -50, 5, False, 3)
    r.advance(2500)
    assert r.link.scan_starts == 1 and r.link.joins == 1

    # A pinned other network only through its pin
    r = roam_rig([("NetA", "pass-a"), ("NetB", "pass-b", ap(9)), ("NetC", None)],
                 roam_scope=w.ROAM_LIST)
    r.link.add_ap("NetB", -50, 5, False, 3)
    r.link.add_ap("NetB", -60, 9, False, 4)
    r.advance(2500)
    joined_ap(r, 1, "NetB", 9, 4)

    # An open network only through its open access points
    r = roam_rig(THREE, roam_scope=w.ROAM_LIST)
    r.link.add_ap("NetC", -50, 6, False, 1)
    r.link.add_ap("NetC", -65, 7, True, 2)
    r.advance(2500)
    joined_ap(r, 1, "NetC", 7, 2)
    assert r.link.joined[1] == ("NetC", None)

    # Ties: the earlier network (whatever the entries' order), then the earlier entry
    r = roam_rig(THREE, roam_scope=w.ROAM_LIST)
    r.link.add_ap("NetC", -60, 6, True, 1)
    r.link.add_ap("NetB", -60, 5, False, 2)
    r.advance(2500)
    joined_ap(r, 1, "NetB", 5, 2)
    r = roam_rig(THREE, roam_scope=w.ROAM_LIST)
    r.link.add_ap("NetA", -60, 3, False, 1)
    r.link.add_ap("NetA", -60, 2, False, 2)
    r.advance(2500)
    joined_ap(r, 1, "NetA", 3, 1)

    # A cooling network is never chosen: NetA cools after its failed join, NetB connects, and
    # NetA's stronger access point is skipped
    clock = Clock(1000)
    link = FakeRoamLink([], clock)
    r = Rig(link=link, clock=clock, networks=THREE,
            **roam_config(roam_scope=w.ROAM_LIST, cooldown_ms=600000, cooldown_failures=1))
    r.link.log = r.log
    fail_table(r)
    r.fail = {"NetA": w.AUTH_FAILED}
    r.join_now()
    assert r.last_event().id == w.EVENT_FAILED
    r.fail = {}
    run_until_join(r)
    assert r.link.joined[1][0] == "NetB"
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED and net(r, 0)["cooling"]
    r.link.add_ap("NetA", -40, 7, False, 1)
    r.advance(2500)
    assert r.link.scan_starts == 1 and r.link.joins == 2


def test_S55_failed_roam():
    # The roam's join fails (AUTH_FAILED): FAILED names the target's network; the next join is
    # a plain retry of the network left, by SSID; neither network's cooldown count moves. In
    # rounds (cooldowns) and without them
    rounds = {"roam_scope": w.ROAM_LIST, "cooldown_ms": 600000, "cooldown_failures": 1}
    r = roam_rig(THREE, **rounds)
    r.link.add_ap("NetB", -60, 5, False, 3)
    r.fail = {"NetB": w.AUTH_FAILED}
    r.advance(2300)
    ev = r.last_event()
    assert ev.id == w.EVENT_FAILED and ev.reason == w.AUTH_FAILED and ev.ssid == "NetB"
    assert r.status()["failure_ssid"] == "NetB"
    assert net(r, 1) == {"failures": 0, "cooling": False, "cooldown_left_ms": 0}
    assert r.counter("cooldowns") == 0 and not r.mgr._roam_join
    r.fail = {}
    run_until_join(r)
    joined_ssid(r, 2, "NetA")
    assert net(r, 0)["failures"] == 0
    r = roam_rig(THREE, roam_scope=w.ROAM_LIST)  # ORDER without rounds
    r.link.add_ap("NetB", -60, 5, False, 3)
    r.fail = {"NetB": w.AUTH_FAILED}
    r.advance(2300)
    assert r.last_event().id == w.EVENT_FAILED
    r.fail = {}
    run_until_join(r)
    joined_ssid(r, 2, "NetA")

    # That retry failing too: the normal rules (the next network, the cooldown count)
    r = roam_rig(THREE, **rounds)
    r.link.add_ap("NetB", -60, 5, False, 3)
    r.fail = {"NetB": w.AUTH_FAILED}
    roam_until_joining(r)
    r.fail["NetA"] = w.AUTH_FAILED  # the roam's join on
    r.advance(100)
    assert r.last_event().id == w.EVENT_FAILED and r.last_event().ssid == "NetB"
    run_until_join(r)
    joined_ssid(r, 2, "NetA")
    r.advance(60)
    assert r.last_event().id == w.EVENT_FAILED
    assert net(r, 0)["cooling"] and r.counter("cooldowns") == 1
    run_until_join(r)
    assert r.link.joined[3][0] != "NetA"

    # A timed-out roam join (JOIN_TIMEOUT) falls back the same way; its timeout runs from the
    # join_bssid() call, which waited 200 ms for the old association to go
    r = roam_rig()
    r.link.add_ap("NetA", -60, 2, False, 11)
    r.link.leaving_after_leave = True
    roam_until_joining(r)
    commit = latest(r, w.EVENT_JOINING).tick
    r.link.leaving_after_leave = False
    hold_while_leaving(r, 200)
    r.set_link(w.LINK_DOWN)
    poll_until(r, "joins")
    k = r.link.joins - 1
    assert fake_ticks_diff(r.join_at[k], commit) >= 200
    joined_ap(r, k, "NetA", 2, 11)
    r.advance(fake_ticks_diff(r.join_at[k] + 19950, r.clock.t))
    assert r.state() == w.JOINING
    wait_never_zero(r, 40)
    r.advance(60)
    ev = r.last_event()
    assert ev.id == w.EVENT_FAILED and ev.reason == w.JOIN_TIMEOUT
    assert fake_ticks_diff(ev.tick, r.join_at[k]) == 20000
    run_until_join(r)
    joined_ssid(r, k + 1, "NetA")

    # The owed join waits while the link reads LINK_LEAVING, and at leave_timeout_ms (300)
    # joins anyway
    r = roam_rig()
    r.link.add_ap("NetA", -60, 2, False, 11)
    r.link.leaving_after_leave = True
    roam_until_joining(r)
    commit = latest(r, w.EVENT_JOINING).tick
    joins = r.link.joins
    r.link.leaving_after_leave = False
    hold_while_leaving(r, 290)
    poll_until(r, "joins")
    assert r.link.joins == joins + 1 and fake_ticks_diff(r.join_at[-1], commit) == 300

    # join_bssid() returning False: leave() and FAILED with DRIVER_ERROR, then the fallback
    r = roam_rig()
    r.link.add_ap("NetA", -60, 2, False, 11)
    roam_until_joining(r)
    r.link.join_ok = False
    leaves = r.link.leaves
    poll_until(r, "joins")
    r.advance(10)
    assert r.last_event().id == w.EVENT_FAILED and r.last_event().reason == w.DRIVER_ERROR
    assert r.link.leaves == leaves + 1
    r.link.join_ok = True
    run_until_join(r)
    joined_ssid(r, r.link.joins - 1, "NetA")

    # The failed target is skipped by the next 5 roam scans, then chosen again; the next roam
    # scan waits out roam_scan_min_ms from the failed roam's scan
    r = roam_rig(roam_scan_min_ms=3000)
    r.link.add_ap("NetA", -60, 2, False, 11)
    roam_until_joining(r)
    r.fail = {"NetA": w.AUTH_FAILED}  # the roam's join on
    commit = r.link.scan_at
    r.advance(100)
    assert r.last_event().id == w.EVENT_FAILED
    r.fail = {}
    run_until_join(r)
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert r.state() == w.CONNECTED
    poll_until(r, "scan_starts")
    assert fake_ticks_diff(r.link.scan_at, commit) >= 3000
    for _ in range(4):
        poll_until(r, "scan_starts")
    r.advance(100)
    assert (r.counter("roam_scans"), r.counter("roams")) == (6, 1)
    poll_until(r, "scan_starts")
    r.advance(100)
    assert r.counter("roams") == 2
    check_roam_event(r, "NetA", 2)

    # A change of networks during the roam's JOINING: NETWORK_CHANGED, and the next failure
    # follows the normal rules on the new list
    r = roam_rig()
    r.link.add_ap("NetA", -60, 2, False, 11)
    r.link.leaving_after_leave = True
    roam_until_joining(r)
    assert r.mgr.set_networks(THREE)
    r.set_link(w.LINK_DOWN)
    r.link.leaving_after_leave = False
    r.advance(60)
    assert not r.mgr._roam_join and latest(r, w.EVENT_NETWORK_CHANGED) is not None
    run_until_join(r)
    k = r.link.joins - 1
    joined_ssid(r, k, "NetA")
    fail_and_rejoin(r)
    joined_ssid(r, k + 1, "NetB")

    # The link drops during a roam scan: the driver's row wins, the scan is forgotten
    r = roam_rig()
    r.link.scan_answer = w.SCAN_RUNNING
    r.advance(2200)
    assert r.mgr._roam_scanning
    r.set_link(w.LINK_DOWN)
    r.advance(60)
    assert r.last_event().reason == w.LINK_LOST and not r.mgr._roam_scanning

    # LINK_INTERRUPTED during a roam scan, then back: the next roam scan's start is refused
    # (the link's old scan runs on), and retried a check later; the waits are never 0
    r = roam_rig(roam_scan_min_ms=1000)
    r.link.scan_answer = w.SCAN_RUNNING
    r.advance(2200)
    assert r.mgr._roam_scanning
    r.set_link(w.LINK_JOINING)
    r.advance(60)
    assert r.state() == w.RECOVERING and not r.mgr._roam_scanning
    r.set_link(w.LINK_UP)
    r.link.scan_start_ok = False
    r.link.scan_answer = w.SCAN_DONE
    r.advance(60)
    assert r.state() == w.CONNECTED
    poll_until(r, "scan_starts")  # refused
    refused = r.link.scan_at
    assert not r.mgr._roam_scanning
    wait_never_zero(r, 900)
    r.link.scan_start_ok = True
    poll_until(r, "scan_starts")
    assert fake_ticks_diff(r.link.scan_at, refused) == 1000 and r.mgr._roam_scanning

    # NO_TRAFFIC with roaming on: the same rejoin as ever
    r = roam_rig()
    no_traffic_now(r)


def test_S55_roam_and_probes():
    # A probe and a roam scan due at the same poll: the scan first; the probe starts at the poll
    # that reads the scan's end, never while it runs
    r = roam_rig(probe=True, roam_rssi_dbm=0, roam_scan_ms=2000, health_period_ms=2000,
                 health_timeout_ms=300)
    r.link.probe_answer = w.PROBE_OK
    r.link.scan_answer = w.SCAN_RUNNING
    r.advance(2100)
    assert r.link.scan_starts == 1 and r.link.scan_at == 3150 and r.link.probe_starts == 0
    wait_never_zero(r, 1000)
    assert r.link.probe_starts == 0  # the probe's due passed: held by the scan
    r.link.scan_answer = w.SCAN_DONE
    r.advance(50)
    assert r.link.probe_starts == 1 and r.logged("scan", "probe")

    # A probe in flight holds a roam scan until it ends (its timeout); the wait is never 0
    r = roam_rig(probe=True, roam_rssi_dbm=0, roam_scan_ms=1100, health_period_ms=1000,
                 health_timeout_ms=300)
    r.advance(1000)
    assert r.link.probe_starts == 1 and r.link.probe_at == 2150
    wait_never_zero(r, 250)  # asked at 2250, held by the probe until 2450
    assert r.link.scan_starts == 0
    r.advance(100)
    assert r.link.scan_starts == 1 and r.link.scan_at == 2450

    # The minimum already passed, a probe in flight: the request waits for the probe (its
    # timeout), the waits never 0. Weak reads every 300 ms: a scan at 1750; the probe at 2150
    # (900 ms timeout); asked at 2350, the minimum (500 ms) passed: held until 3050
    r = roam_rig(probe=True, roam_check_ms=300, roam_scan_min_ms=500, health_period_ms=1000,
                 health_timeout_ms=900)
    r.advance(1200)
    assert r.link.scan_starts == 1 and r.link.scan_at == 1750 and r.link.probe_at == 2150
    wait_never_zero(r, 650)
    assert r.link.scan_starts == 1
    r.advance(100)
    assert r.link.scan_starts == 2 and r.link.scan_at == 3050


class FakeBssidLink(FakeLink):
    """FakeLink with join_bssid() but no scan."""

    def join_bssid(self, ssid, password, bssid, channel):
        return self.join(ssid, password)


def test_S56_roam_config():
    clock = Clock(1000)

    def manager(link, **config):
        return w.OWLink(link, "NetA", "pass-a", now_ms=clock.now, ticks_diff=fake_ticks_diff,
                        **config)

    def roam_rejects(link, **config):
        try:
            manager(link, **config)
        except ValueError:
            return True
        return False

    # Off by default, and with both triggers 0 whatever the rest says
    assert not roam_rejects(FakeLink([]), roam_check_ms=0, roam_scan_min_ms=0, roam_margin_db=255)
    assert not manager(FakeLink([])).status()["roam_on"]
    on = roam_config()
    assert manager(FakePinLink([]), **on).status()["roam_on"]

    # ValueError: a positive or out-of-range roam_rssi_dbm, roam_check_ms 0 with the weak
    # trigger, a timer above 2^28 ms, roam_margin_db above 255, roam_scope 2, roaming with
    # scan_timeout_ms 0 (each trigger)
    pin = FakePinLink([])
    assert roam_rejects(pin, **dict(on, roam_rssi_dbm=1))
    assert roam_rejects(pin, **dict(on, roam_rssi_dbm=-32769))
    assert roam_rejects(pin, **dict(on, roam_rssi_dbm=True))
    assert roam_rejects(pin, **dict(on, roam_check_ms=0))
    assert not roam_rejects(pin, **dict(on, roam_check_ms=0, roam_rssi_dbm=0, roam_scan_ms=1000))
    for name in ("roam_check_ms", "roam_scan_ms", "roam_scan_min_ms"):
        assert roam_rejects(pin, **dict(on, **{name: (1 << 28) + 1})), name
        assert roam_rejects(pin, **dict(on, **{name: -1})), name
    assert roam_rejects(pin, **dict(on, roam_margin_db=256))
    assert roam_rejects(pin, **dict(on, roam_scope=2))
    assert roam_rejects(pin, roam_scope=2)  # roaming off: checked all the same
    assert roam_rejects(pin, **dict(on, scan_timeout_ms=0))
    assert roam_rejects(pin, **dict(on, scan_timeout_ms=0, roam_rssi_dbm=0, roam_scan_ms=1000))
    assert not roam_rejects(pin, **dict(on, scan_timeout_ms=0, roam_rssi_dbm=0))

    # A link without the scan, or without join_bssid(): ValueError (the board links can't roam)
    assert roam_rejects(FakeBssidLink([]), **on)
    assert roam_rejects(FakeScanLink([]), **on)
    assert roam_rejects(FakeScanLink([]), roam_scan_ms=1000)
    assert getattr(w.Cyw43Link, "scan_start", None) is None
    assert getattr(w.Esp32Link, "scan_start", None) is None


def test_S57_roam_reason_from_link():
    # A link's reading with reason ROAMING is taken as one without a reason: FAILED is
    # CONNECT_FAILED while joining and LINK_LOST after; JOINING at the join timeout is
    # JOIN_TIMEOUT; nothing is counted under ROAMING
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_FAILED, w.ROAMING, 7)
    r.advance(60)
    assert r.last_event().reason == w.CONNECT_FAILED
    r = Rig()
    r.connect_now()
    r.set_link(w.LINK_FAILED, w.ROAMING, 7)
    r.advance(60)
    assert r.last_event().reason == w.LINK_LOST
    r = Rig()
    r.join_now()
    r.set_link(w.LINK_JOINING, w.ROAMING, 7)
    r.advance(20000)
    assert r.last_event().reason == w.JOIN_TIMEOUT
    assert r.counter("failures_by_reason")[w.ROAMING] == 0
    assert w.REASON_NAMES[w.ROAMING] == "ROAMING" and len(w.REASON_NAMES) == 13
    assert w.reason_hint(w.ROAMING) is None


def test_C09_status_roaming():
    # The Roaming line with roaming on: the roams and roam scans so far; none with it off
    r = roam_rig()
    assert "Roaming     : 0 roams, 0 scans" in w.status_lines(r.mgr)
    r.link.add_ap("NetA", -60, 2, False, 11)
    r.advance(2500)
    assert "Roaming     : 1 roams, 1 scans" in w.status_lines(r.mgr)
    r = Rig()
    r.connect_now()
    assert not any(line.startswith("Roaming") for line in w.status_lines(r.mgr))


def test_C08_history_lines_roam():
    # A roam in the history lines: DISCONNECTED with ROAMING (code 0), then JOINING naming the
    # access point it targets, with ROAMING
    r = roam_rig()
    r.mgr.set_history(8)
    r.link.add_ap("NetA", -60, 2, False, 11)
    r.advance(2500)
    lines = w.history_lines(r.mgr)
    assert any(line.endswith(" s ago: DISCONNECTED NetA, ROAMING (code 0)") for line in lines)
    assert any(line.endswith(" s ago: JOINING NetA (02:00:00:00:00:02), ROAMING")
               for line in lines), lines


# ---- The internet probe (S58 on) ----

class InetMethods:
    """A fake link's internet probes: whether a start succeeds, what the read answers with its
    code, and what the latest start got (the fake clock too)."""

    def inet_init(self):
        self.inet_start_ok = True
        self.inet_answer = w.PROBE_RUNNING
        self.inet_code = 0
        self.inet_starts = 0
        self.inet_reads = 0
        self.inet_http = False
        self.inet_args = None
        self.inet_at = None
        self.inet_start_ms = 0  # how long each start takes

    def _inet_start(self, http, args):
        self.inet_starts += 1
        self.inet_http = http
        self.inet_args = args
        self.inet_at = self.clock.t
        self.clock.add(self.inet_start_ms)
        self.log.append("http" if http else "dns")
        return self.inet_start_ok

    def dns_start(self, server, host, timeout_ms):
        return self._inet_start(False, (server, host, timeout_ms))

    def http_start(self, server, host, path, port, timeout_ms):
        return self._inet_start(True, (server, host, path, port, timeout_ms))

    def dns_read(self):
        self.inet_reads += 1
        return (self.inet_answer, self.inet_code)

    http_read = dns_read


class FakeInetLink(InetMethods, FakeProbeLink):
    def __init__(self, log, clock):
        FakeProbeLink.__init__(self, log, clock)
        self.inet_init()


class FakeRoamInetLink(InetMethods, FakeRoamProbeLink):
    def __init__(self, log, clock):
        FakeRoamProbeLink.__init__(self, log, clock)
        self.inet_init()


def inet_config(kind=w.INET_DNS, **config):
    """The internet probe on: every second, a 300 ms timeout, 2 failures (the default); DNS
    for example.com, or HTTP of /generate_204 from connectivity.example."""
    base = {"inet_period_ms": 1000, "inet_timeout_ms": 300, "inet_kind": kind,
            "inet_host": "connectivity.example" if kind == w.INET_HTTP else "example.com",
            "inet_path": "/generate_204"}
    base.update(config)
    return base


def inet_rig(kind=w.INET_DNS, off=False, **config):
    clock = Clock(1000)
    r = Rig(link=FakeInetLink([], clock), clock=clock,
            **(config if off else inet_config(kind, **config)))
    r.link.log = r.log
    return r


def run_until_inet(r, n):
    guard = 0
    while r.link.inet_starts < n and guard < 100000:
        r.advance(5)
        guard += 1
    assert r.link.inet_starts >= n


def run_until_count(r, event_id, n):
    guard = 0
    while count_events(r, event_id) < n and guard < 100000:
        r.advance(5)
        guard += 1
    assert count_events(r, event_id) >= n


def test_S58_dns_probe():
    # Off by default: no probe, and the status says so
    r = inet_rig(off=True)
    r.connect_now()
    r.advance(5000)
    assert r.link.inet_starts == 0 and r.link.inet_reads == 0
    assert not r.status()["inet_on"] and r.status()["inet_state"] == w.INTERNET_UNKNOWN

    # A pass: the first probe at the first poll that reads UP after CONNECTED, with the name,
    # the station's DNS server and the timeout; INTERNET_UP with raw 0 and the connection, the
    # state OK, CONNECTED kept; the next probe a period after the poll that read the result
    r = inet_rig()
    r.link.inet_answer = w.PROBE_OK
    r.connect_now()
    assert r.status()["inet_on"]
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    assert r.link.inet_starts == 1 and fake_ticks_diff(r.link.inet_at, t0) == 1
    assert not r.link.inet_http and r.link.inet_args == ((0, 0, 0, 0), "example.com", 300)
    up = r.first_event(w.EVENT_INTERNET_UP)
    assert fake_ticks_diff(up.tick, t0) == 21 and up.raw == 0 and up.reason == w.NONE
    assert up.connection == r.first_event(w.EVENT_CONNECTED).connection
    assert up.ssid == "TestNet" and up.bssid is None
    st = r.status()
    assert st["inet_state"] == w.INTERNET_OK and st["inet_code"] == 0
    assert st["state"] == w.CONNECTED and st["connection"] == up.connection
    assert st["time_in_state_ms"] == fake_ticks_diff(r.clock.t, t0)
    run_until_inet(r, 2)
    assert fake_ticks_diff(r.link.inet_at, t0) == 1021
    r.advance(3000)
    assert count_events(r, w.EVENT_INTERNET_UP) == 1
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0

    # A pass proves traffic: after a NO_TRAFFIC rejoin the escalation starts over
    r = inet_rig()
    r.connect_now()
    assert r.mgr.report_no_traffic(r.status()["connection"])
    run_until_count(r, w.EVENT_CONNECTED, 2)
    assert r.mgr._traffic_unproven and r.mgr._restartable == 1
    r.link.inet_answer = w.PROBE_OK
    run_until_count(r, w.EVENT_INTERNET_UP, 1)
    assert not r.mgr._traffic_unproven and r.mgr._restartable == 0

    # Failures: RCODE 3, then NODATA (-2): INTERNET_DOWN with the last code, still CONNECTED;
    # the probes go on: a timeout (-1) is one more failure, no event; then a pass
    r = inet_rig()
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 3
    r.connect_now()
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    assert r.counter("inet_failures") == 1 and r.status()["inet_code"] == 3
    assert r.status()["inet_state"] == w.INTERNET_UNKNOWN
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = -2
    run_until_inet(r, 2)
    r.advance(30)
    down = r.first_event(w.EVENT_INTERNET_DOWN)
    assert down.raw == -2 and fake_ticks_diff(down.tick, t0) == 1041
    assert down.connection == r.status()["connection"]
    assert r.state() == w.CONNECTED and r.status()["inet_state"] == w.INTERNET_DOWN
    assert r.status()["inet_code"] == -2 and r.link.leaves == 0
    r.link.inet_answer = w.PROBE_RUNNING
    run_until_inet(r, 3)
    assert fake_ticks_diff(r.link.inet_at, t0) == 2041
    r.advance(320)  # its timeout at 2341
    assert r.counter("inet_failures") == 3 and r.status()["inet_code"] == -1
    assert r.mgr._inet_fails == 3 and count_events(r, w.EVENT_INTERNET_DOWN) == 1
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 0
    run_until_inet(r, 4)
    r.advance(30)
    assert count_events(r, w.EVENT_INTERNET_UP) == 1
    assert latest_event(r, w.EVENT_INTERNET_UP).raw == 0
    assert r.status()["inet_state"] == w.INTERNET_OK and r.mgr._inet_fails == 0
    assert r.counter("inet_probes") == 4 and r.counter("inet_skipped") == 0
    assert count_events(r, w.EVENT_FAILED) == 0

    # A FAILED read is a failure whatever its code, 0 included
    r = inet_rig()
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = 0
    r.connect_now()
    assert r.counter("inet_failures") == 1 and count_events(r, w.EVENT_INTERNET_UP) == 0
    assert r.mgr._inet_fails == 1

    # Back in CONNECTED within a period of the last read (through RECOVERING): the first probe
    # at the first poll that reads UP, not at the old due
    r = inet_rig()
    r.link.inet_answer = w.PROBE_OK
    r.connect_now()
    starts = r.link.inet_starts
    r.set_link(w.LINK_JOINING)
    r.advance(60)
    assert r.state() == w.RECOVERING
    r.set_link(w.LINK_UP)
    r.advance(60)
    assert count_events(r, w.EVENT_CONNECTED) == 2 and r.link.inet_starts == starts + 1
    assert fake_ticks_diff(r.link.inet_at, latest_event(r, w.EVENT_CONNECTED).tick) == 1
    assert fake_ticks_diff(r.link.inet_at, r.first_event(w.EVENT_CONNECTED).tick) < 1000

    # A start the link refuses: skipped, tried again a period later, never read
    r = inet_rig()
    r.link.inet_start_ok = False
    r.connect_now()
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    advance_to(r, t0 + 2020)
    assert r.link.inet_starts == 3 and fake_ticks_diff(r.link.inet_at, t0) == 2001
    assert r.link.inet_reads == 0
    assert r.counter("inet_skipped") == 3 and r.counter("inet_probes") == 0
    assert r.status()["inet_state"] == w.INTERNET_UNKNOWN

    # Leaving CONNECTED: the probe forgotten, the count reset, the state UNKNOWN, no event;
    # back in CONNECTED, the first probe at its first UP poll
    r = inet_rig()
    r.link.inet_answer = w.PROBE_OK
    r.connect_now()
    assert r.status()["inet_state"] == w.INTERNET_OK
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = 3
    run_until_inet(r, 2)
    r.advance(30)
    assert r.mgr._inet_fails == 1
    r.link.inet_answer = w.PROBE_RUNNING
    run_until_inet(r, 3)
    assert r.mgr._inet_probing
    r.set_link(w.LINK_DOWN)
    r.advance(30)
    assert latest_event(r, w.EVENT_FAILED).reason == w.LINK_LOST
    assert r.status()["inet_state"] == w.INTERNET_UNKNOWN
    assert not r.mgr._inet_probing and r.mgr._inet_fails == 0
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0
    starts = r.link.inet_starts
    r.set_link(w.LINK_UP)
    run_until_count(r, w.EVENT_CONNECTED, 2)
    run_until_inet(r, starts + 1)
    assert fake_ticks_diff(r.link.inet_at, latest_event(r, w.EVENT_CONNECTED).tick) == 1


def test_S59_http_probe():
    # http_start() gets the DNS server, the host, the path, the port and the timeout; 204
    # passes: INTERNET_UP with raw 204
    r = inet_rig(w.INET_HTTP, inet_port=8080, inet_dns_server=[9, 0, 0, 7])
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 204
    r.connect_now()
    assert r.link.inet_http
    assert r.link.inet_args == ((9, 0, 0, 7), "connectivity.example", "/generate_204", 8080, 300)
    assert r.first_event(w.EVENT_INTERNET_UP).raw == 204
    assert r.status()["inet_state"] == w.INTERNET_OK and r.status()["inet_code"] == 204

    # With one failure the limit, each failing code reads down with it; a pass reads up
    r = inet_rig(w.INET_HTTP, inet_failures=1)
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 204
    r.connect_now()
    for code in (302, 200, -1, -2, -3):
        downs = count_events(r, w.EVENT_INTERNET_DOWN)
        ups = count_events(r, w.EVENT_INTERNET_UP)
        r.link.inet_answer = w.PROBE_OK if code > 0 else w.PROBE_FAILED
        r.link.inet_code = code
        run_until_count(r, w.EVENT_INTERNET_DOWN, downs + 1)
        assert latest_event(r, w.EVENT_INTERNET_DOWN).raw == code
        assert r.status()["inet_code"] == code
        r.link.inet_answer = w.PROBE_OK
        r.link.inet_code = 204
        run_until_count(r, w.EVENT_INTERNET_UP, ups + 1)
    assert r.counter("inet_failures") == 5 and r.state() == w.CONNECTED

    # inet_status 200: 200 passes, 204 fails
    r = inet_rig(w.INET_HTTP, inet_status=200, inet_failures=1)
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 200
    r.connect_now()
    assert r.first_event(w.EVENT_INTERNET_UP).raw == 200
    r.link.inet_code = 204
    run_until_count(r, w.EVENT_INTERNET_DOWN, 1)
    assert latest_event(r, w.EVENT_INTERNET_DOWN).raw == 204

    # A start that takes 100 ms: the timeout counts from its return
    r = inet_rig(w.INET_HTTP, inet_failures=1)
    r.link.inet_start_ms = 100
    r.connect_now()
    start = r.link.inet_at + 100  # its return
    advance_to(r, start + 290)
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0
    advance_to(r, start + 310)
    assert fake_ticks_diff(r.first_event(w.EVENT_INTERNET_DOWN).tick, start) == 300

    # The link's own deadline (FAILED with -2) before the timeout: the event carries -2; a link
    # that keeps reading RUNNING: -1 at inet_timeout_ms
    r = inet_rig(w.INET_HTTP, inet_failures=1)
    r.connect_now()
    start = r.link.inet_at
    advance_to(r, start + 250)
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = -2
    advance_to(r, start + 280)
    down = r.first_event(w.EVENT_INTERNET_DOWN)
    assert down.raw == -2 and fake_ticks_diff(down.tick, start) <= 300
    r = inet_rig(w.INET_HTTP, inet_failures=1)
    r.connect_now()
    start = r.link.inet_at
    advance_to(r, start + 290)
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0
    advance_to(r, start + 310)
    down = r.first_event(w.EVENT_INTERNET_DOWN)
    assert down.raw == -1 and fake_ticks_diff(down.tick, start) == 300


def roam_inet_rig(**config):
    """roam_rig() on a roaming link with the probe and the internet probes."""
    clock = Clock(1000)
    r = Rig(link=FakeRoamInetLink([], clock), clock=clock, networks=ONE_A,
            **roam_config(**config))
    r.link.log = r.log
    r.link.on_read = r._on_read
    r.link.on_leave = r._on_leave
    r.link.on_join = r._on_join
    fail_table(r)
    r.connect_now()
    assert r.state() == w.CONNECTED
    return r


def test_S60_inet_order():
    # inet_rejoin: the limit leaves and fails with NO_TRAFFIC (no INTERNET_DOWN), counting
    # towards a radio restart; after the rejoin a pass starts the escalation over
    r = inet_rig(inet_rejoin=True)
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = -1
    r.connect_now()
    run_until_count(r, w.EVENT_FAILED, 1)
    assert latest_event(r, w.EVENT_FAILED).reason == w.NO_TRAFFIC and r.link.leaves == 1
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0
    assert r.mgr._restartable == 1 and r.counter("inet_failures") == 2
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 0
    run_until_count(r, w.EVENT_INTERNET_UP, 1)
    assert r.mgr._restartable == 0 and not r.mgr._traffic_unproven

    # The link reads DOWN at the poll whose failure reaches the limit: the driver's row wins
    r = inet_rig()
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = 3
    r.connect_now()
    assert r.mgr._inet_fails == 1
    r.link.inet_answer = w.PROBE_RUNNING
    run_until_inet(r, 2)
    r.link.inet_answer = w.PROBE_FAILED
    r.set_link(w.LINK_DOWN)
    r.advance(30)
    assert latest_event(r, w.EVENT_FAILED).reason == w.LINK_LOST
    assert count_events(r, w.EVENT_INTERNET_DOWN) == 0
    assert r.status()["inet_state"] == w.INTERNET_UNKNOWN and r.counter("inet_failures") == 2

    # A pass at a poll that reads JOINING: traffic proven, no INTERNET_UP
    r = inet_rig()
    r.connect_now()
    assert r.mgr.report_no_traffic(r.status()["connection"])
    run_until_count(r, w.EVENT_CONNECTED, 2)
    run_until_inet(r, r.link.inet_starts + 1)
    assert r.mgr._traffic_unproven
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 0
    r.set_link(w.LINK_JOINING)
    r.advance(30)
    assert r.state() == w.RECOVERING and not r.mgr._traffic_unproven
    assert count_events(r, w.EVENT_INTERNET_UP) == 0

    # With the health probe on both run, each with its own count: a health OK between two
    # internet failures doesn't stop the internet limit
    r = inet_rig(health_period_ms=1000, health_timeout_ms=300)
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = -1
    r.link.probe_answer = w.PROBE_OK
    r.connect_now()
    t0 = r.first_event(w.EVENT_CONNECTED).tick
    run_until_count(r, w.EVENT_INTERNET_DOWN, 1)
    assert fake_ticks_diff(r.first_event(w.EVENT_INTERNET_DOWN).tick, t0) == 1041
    assert r.link.probe_reads >= 1 and count_events(r, w.EVENT_FAILED) == 0

    # An internet pass and a health failure read at one poll: the pass first, so the health
    # count (1 before) starts over and the failure leaves it at 1: no rejoin
    r = inet_rig(inet_period_ms=1500, inet_timeout_ms=900, inet_failures=5,
                 health_period_ms=1000, health_timeout_ms=900)
    r.connect_now()
    guard = 0
    while not (r.mgr._probing and r.mgr._inet_probing and r.mgr._probe_fails == 1) and \
            guard < 10000:
        r.advance(10)
        guard += 1
    assert r.mgr._probing and r.mgr._inet_probing and r.mgr._probe_fails == 1
    r.link.probe_answer = w.PROBE_FAILED
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 0
    r.advance(30)
    assert r.state() == w.CONNECTED and count_events(r, w.EVENT_FAILED) == 0
    assert r.mgr._probe_fails == 1 and count_events(r, w.EVENT_INTERNET_UP) == 1

    # With roaming: while the internet probe runs every wait is above 0 and at most 20 ms; a
    # roam scan asked for at 3150 while both probes run waits for the later end (the health
    # probe's at 4850); the scan running holds the internet probe due at 4951 until 7850
    r = roam_inet_rig(inet_period_ms=1000, inet_timeout_ms=900, inet_failures=5,
                      inet_host="example.com", health_period_ms=1900, health_timeout_ms=1800,
                      health_failures=5)
    assert r.link.inet_at == 1151
    for _ in range(30):
        wait = r.mgr.poll()
        assert wait > 0 and (not r.mgr._inet_probing or wait <= 20)
        r.clock.add(wait)
    r.link.scan_answer = w.SCAN_RUNNING
    advance_to(r, 3200)
    assert r.mgr._roam_asked and r.mgr._probing and r.mgr._inet_probing
    assert r.link.scan_starts == 0
    advance_to(r, 4840)
    assert r.link.scan_starts == 0
    advance_to(r, 4860)
    assert r.link.scan_starts == 1 and r.link.scan_at == 4850
    advance_to(r, 5000)
    wait_never_zero(r, 2800)  # the internet probe due at 4951, held: no wait of 0
    advance_to(r, 7840)
    assert r.link.inet_starts == 2
    advance_to(r, 7860)
    assert r.link.inet_starts == 3 and r.link.inet_at == 7850

    # The internet probe alone in flight (3051 to 3951) when a roam scan is asked for (3150):
    # the scan at its end; the next request (5150) waits out the minimum (to 14751), then the
    # internet probe in flight from 14451 to 15351: every wait above 0, the scan at 15351
    r = roam_inet_rig(inet_period_ms=1000, inet_timeout_ms=900, inet_failures=50,
                      inet_host="example.com", roam_scan_min_ms=10800)
    r.link.scan_answer = w.SCAN_FAILED
    advance_to(r, 3940)
    assert r.mgr._roam_asked and r.link.scan_starts == 0
    advance_to(r, 3960)
    assert r.link.scan_starts == 1 and r.link.scan_at == 3951
    advance_to(r, 14700)
    assert r.mgr._roam_asked and r.mgr._inet_probing and r.link.scan_starts == 1
    wait_never_zero(r, 640)
    assert r.link.scan_starts == 1
    advance_to(r, 15360)
    assert r.link.scan_starts == 2 and r.link.scan_at == 15351

    # Right after a roam: the first probe at the first poll that reads UP after the new
    # CONNECTED; the state reads up again with a second INTERNET_UP
    r = roam_inet_rig(inet_period_ms=1000, inet_timeout_ms=300, inet_host="example.com")
    r.link.inet_answer = w.PROBE_OK
    r.advance(500)
    assert r.status()["inet_state"] == w.INTERNET_OK
    r.link.add_ap("NetA", -60, 2, False, 11)
    advance_to(r, 3400)
    assert r.counter("roams") == 1 and count_events(r, w.EVENT_CONNECTED) == 2
    assert r.link.inet_at == latest_event(r, w.EVENT_CONNECTED).tick + 1
    assert count_events(r, w.EVENT_INTERNET_UP) == 2
    assert r.events.index(latest_event(r, w.EVENT_INTERNET_UP)) > \
        r.events.index(latest_event(r, w.EVENT_CONNECTED))


def inet_rejects(link=None, **config):
    try:
        w.OWLink(link if link is not None else FakeInetLink([], Clock(0)), "NetA", "pass-a",
                 now_ms=Clock(0).now, ticks_diff=fake_ticks_diff, **config)
    except ValueError:
        return True
    return False


def test_S61_inet_config():
    # Off by default, on any link; inet_kind checked even then; the DNS server's form too
    assert not inet_rejects(FakeLink([]))
    assert inet_rejects(FakeLink([]), inet_kind=2)
    assert inet_rejects(inet_dns_server=(1, 2, 3))
    assert inet_rejects(inet_dns_server=(1, 2, 3, 256))
    assert inet_rejects(inet_period_ms=-1)
    assert inet_rejects(inet_period_ms=(1 << 28) + 1)

    # DNS on: the name rules at their edges; a dotted IPv4 isn't a name to resolve, but "1234"
    # and "010.0.0.1" are names
    dns = inet_config()
    assert not inet_rejects(**dns)
    label = "a" + "2345678901" * 6 + "23"  # 63
    assert len(label) == 63
    for host in (None, "", "1.2.3.4", "a..b", "-a.b", "a-.b", "a_b.com", "example.com.",
                 label + "x", ".".join((label, label, label, label[:62])), 7):
        assert inet_rejects(**dict(dns, inet_host=host)), host
    for host in ("1234", "010.0.0.1", "a-b.c-d", label, ".".join((label, label, label,
                                                                    label[:61]))):
        assert not inet_rejects(**dict(dns, inet_host=host)), host
    # The timeout below the period, at least one failure; DNS ignores the HTTP fields
    assert inet_rejects(**dict(dns, inet_timeout_ms=0))
    assert inet_rejects(**dict(dns, inet_timeout_ms=1000))
    assert not inet_rejects(**dict(dns, inet_timeout_ms=999))
    assert inet_rejects(**dict(dns, inet_failures=0))
    assert inet_rejects(**dict(dns, inet_failures=256))
    assert not inet_rejects(**dict(dns, inet_path=None, inet_port=0, inet_status=0))

    # HTTP on: a dotted IPv4 too; the path, the port and the status at their edges
    http = inet_config(w.INET_HTTP)
    assert not inet_rejects(**http)
    assert not inet_rejects(**dict(http, inet_host="1.2.3.4"))
    assert not inet_rejects(**dict(http, inet_host="010.0.0.1"))
    for path in (None, "generate_204", "/a b", "/a#b", "/a\x7f", "/" + "p" * 128, "/é"):
        assert inet_rejects(**dict(http, inet_path=path)), path
    for path in ("/", "/" + "p" * 127):
        assert not inet_rejects(**dict(http, inet_path=path)), path
    assert inet_rejects(**dict(http, inet_port=0))
    assert inet_rejects(**dict(http, inet_port=65536))
    assert inet_rejects(**dict(http, inet_status=99))
    assert not inet_rejects(**dict(http, inet_status=100))
    assert not inet_rejects(**dict(http, inet_status=599))
    assert inet_rejects(**dict(http, inet_status=600))

    # A link without the kind's methods; half a pair
    class DnsOnly(FakeLink):
        def dns_start(self, server, host, timeout_ms):
            return True

        def dns_read(self):
            return (w.PROBE_RUNNING, 0)

    class HalfHttp(FakeLink):
        def http_read(self):
            return (w.PROBE_RUNNING, 0)

    assert inet_rejects(FakeLink([]), **dns)
    assert not inet_rejects(DnsOnly([]), **dns)
    assert inet_rejects(DnsOnly([]), **http)
    assert inet_rejects(HalfHttp([]))


def test_P16_inet_helpers():
    # The twin's helpers give the C bytes (M14, M15)
    query = bytes([0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 7]) + b"example" + bytes([3]) + \
        b"com" + bytes([0, 0, 1, 0, 1])
    assert w.dns_query_build(0x1234, "example.com") == query
    assert w.dns_query_build(1, "a..b") is None
    longest = ".".join(["a" * 63] * 3 + ["a" * 61])
    assert len(w.dns_query_build(1, longest)) == 271
    reply = bytes([0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0, 7]) + b"example" + \
        bytes([3]) + b"com" + bytes([0, 0, 1, 0, 1, 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0x0E, 0x10,
                                     0, 4, 93, 184, 216, 34])
    assert w.dns_answer_parse(reply, 0x1234, "example.com") == (w.DNS_ANSWER, 0,
                                                               (93, 184, 216, 34))
    assert w.dns_answer_parse(reply, 0x1234, "EXAMPLE.Com")[0] == w.DNS_ANSWER
    cname = bytes([0, 7, 0x81, 0x80, 0, 1, 0, 2, 0, 0, 0, 0, 3]) + b"WWW" + bytes([7]) + \
        b"example" + bytes([3]) + b"com" + bytes([0, 0, 1, 0, 1, 0xC0, 0x0C, 0, 5, 0, 1, 0, 0,
                                                  0, 0x3C, 0, 2, 0xC0, 0x10, 0xC0, 0x10, 0, 1,
                                                  0, 1, 0, 0, 0, 0x3C, 0, 4, 10, 0, 0, 7])
    assert w.dns_answer_parse(cname, 7, "www.example.com") == (w.DNS_ANSWER, 0, (10, 0, 0, 7))
    nodata = bytearray(reply[:29])
    nodata[7] = 0
    assert w.dns_answer_parse(bytes(nodata), 0x1234, "example.com") == (w.DNS_ANSWER, 0, None)
    nodata[3] = 0x83
    assert w.dns_answer_parse(bytes(nodata), 0x1234, "example.com") == (w.DNS_ANSWER, 3, None)
    aaaa = bytearray(reply)
    aaaa[32] = 28
    assert w.dns_answer_parse(bytes(aaaa), 0x1234, "example.com") == (w.DNS_ANSWER, 0, None)
    for n in range(29, len(reply)):
        assert w.dns_answer_parse(reply[:n], 0x1234, "example.com")[0] == w.DNS_MALFORMED, n
    reserved = bytearray(reply)
    reserved[29] = 0x80
    assert w.dns_answer_parse(bytes(reserved), 0x1234, "example.com")[0] == w.DNS_MALFORMED
    landing = reply[:29] + bytes([0x40]) + b"a" * 64 + bytes([0]) + reply[31:]
    assert w.dns_answer_parse(landing, 0x1234, "example.com")[0] == w.DNS_MALFORMED
    nine = bytearray(reply)
    nine[3] = 0x89
    assert w.dns_answer_parse(bytes(nine), 0x1234, "example.com") == (w.DNS_ANSWER, 9, None)
    assert w.dns_answer_parse(reply, 0x1235, "example.com")[0] == w.DNS_FOREIGN
    for name in ("example.org", "example.co", "www.example.com", "example.com.au"):
        assert w.dns_answer_parse(reply, 0x1234, name)[0] == w.DNS_FOREIGN, name
    for index, value in ((2, 1), (5, 0), (26, 28)):
        other = bytearray(reply)
        other[index] = value
        assert w.dns_answer_parse(bytes(other), 0x1234, "example.com")[0] == w.DNS_FOREIGN
    assert w.dns_answer_parse(reply[:11], 0x1234, "example.com")[0] == w.DNS_FOREIGN
    assert w.dns_answer_parse(reply[:20], 0x1234, "example.com")[0] == w.DNS_FOREIGN

    assert w.http_request_build("example.com", 80, "/generate_204") == (
        b"GET /generate_204 HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n"
        b"User-Agent: OpenWiFiLink\r\n\r\n")
    assert w.http_request_build("10.0.0.1", 8080, "/") == (
        b"GET / HTTP/1.1\r\nHost: 10.0.0.1:8080\r\nConnection: close\r\n"
        b"User-Agent: OpenWiFiLink\r\n\r\n")
    host = ".".join(["h" * 63] * 3 + ["h" * 61])
    assert len(w.http_request_build(host, 65535, "/" + "p" * 127)) == 457
    assert w.http_status_parse(b"HTTP/1.1 204 No Content\r\n") == 204
    assert w.http_status_parse(b"HTTP/1.0 302\r\n"[:13]) == 302
    for partial in (b"HTTP/1.1 204", b"HTTP/", b""):
        assert w.http_status_parse(partial) is None, partial
    for bad in (b"<", b"HTTP/2", b"HTTP/1.1 2O4 ", b"HTTP/1.1  204", b"HTTP/1.1 204X",
                b"HTTP/1.1 099 ", b"HTTP/1.1 600 "):
        assert w.http_status_parse(bad) == w.INET_BAD_RESPONSE, bad
    assert w.http_status_parse(b"HTTP/1.1 599 ") == 599
    assert w.http_status_parse(b"HTTP/1.1 100\r") == 100

    assert w.inet_ipv4_parse("1.2.3.4") == (1, 2, 3, 4)
    assert w.inet_ipv4_parse("255.255.255.255") == (255, 255, 255, 255)
    assert w.inet_ipv4_parse("0.0.0.0") == (0, 0, 0, 0)
    for text in ("256.1.1.1", "1.2.3", "1.2.3.4.5", "01.2.3.4", "1.2.3.04", "1.2.3.4 ",
                 "+1.2.3.4", "1..3.4", "1.2.3.1000", "1234", "", None):
        assert w.inet_ipv4_parse(text) is None, text


def test_C10_status_internet():
    # The Internet line: unknown before a result, then OK or down with the latest result's
    # kind and code; unknown again outside CONNECTED; none with the probe off
    r = inet_rig()
    assert "Internet    : unknown, 0 probes, 0 failed, 0 skipped" in w.status_lines(r.mgr)
    r.link.inet_answer = w.PROBE_OK
    r.connect_now()
    assert "Internet    : OK (DNS 0), 1 probes, 0 failed, 0 skipped" in w.status_lines(r.mgr)
    r = inet_rig(inet_failures=1)
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 3
    r.connect_now()
    assert "Internet    : down (DNS 3), 1 probes, 1 failed, 0 skipped" in w.status_lines(r.mgr)
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = -2
    run_until_inet(r, 2)
    r.advance(30)
    assert ("Internet    : down (DNS no address), 2 probes, 2 failed, 0 skipped" in
            w.status_lines(r.mgr))
    r.link.inet_start_ok = False
    run_until_inet(r, 3)
    r.advance(10)
    assert any(line.endswith(", 2 probes, 2 failed, 1 skipped") for line in w.status_lines(r.mgr))
    for code, word in ((302, "down (HTTP 302)"), (-1, "down (HTTP no answer)"),
                       (-2, "down (HTTP no address)"), (-3, "down (HTTP bad response)")):
        r = inet_rig(w.INET_HTTP, inet_failures=1)
        r.link.inet_answer = w.PROBE_OK if code > 0 else w.PROBE_FAILED
        r.link.inet_code = code
        r.connect_now()
        assert ("Internet    : %s, 1 probes, 1 failed, 0 skipped" % word in
                w.status_lines(r.mgr)), w.status_lines(r.mgr)
    r = inet_rig(w.INET_HTTP, inet_failures=1)
    r.link.inet_answer = w.PROBE_OK
    r.link.inet_code = 204
    r.connect_now()
    assert "Internet    : OK (HTTP 204), 1 probes, 0 failed, 0 skipped" in w.status_lines(r.mgr)
    r.set_link(w.LINK_DOWN)
    r.advance(30)
    assert "Internet    : unknown, 1 probes, 0 failed, 0 skipped" in w.status_lines(r.mgr)
    r = Rig()
    r.connect_now()
    assert not any(line.startswith("Internet") for line in w.status_lines(r.mgr))


def test_C08_history_lines_internet():
    # The notices in the history lines: the event, the network and the probe's code
    r = inet_rig()
    r.mgr.set_history(8)
    r.link.inet_answer = w.PROBE_OK
    r.connect_now()
    r.link.inet_answer = w.PROBE_FAILED
    r.link.inet_code = -2
    run_until_count(r, w.EVENT_INTERNET_DOWN, 1)
    lines = w.history_lines(r.mgr)
    assert any(line.endswith(" s ago: INTERNET_UP TestNet, code 0") for line in lines), lines
    assert any(line.endswith(" s ago: INTERNET_DOWN TestNet, code -2") for line in lines)


class FakeInetSock:
    """A UDP or TCP socket of FakeInetModule: what was sent, what recv() returns, and the
    events FakeInetPoll reports for it."""

    def __init__(self, mod, kind):
        self.mod = mod
        self.kind = kind
        self.blocking = True
        self.sent = []       # UDP: (data, addr); TCP: data
        self.queue = []      # what recv() returns, in order (b"": the peer's close)
        self.closes = 0
        self.connect_to = None
        self.writable = True  # TCP: POLLOUT once connected
        self.connected = False
        self.hup = False      # TCP: POLLHUP (refused, reset)
        mod.sockets.append(self)

    def setblocking(self, flag):
        self.blocking = flag

    def sendto(self, data, addr):
        if self.mod.sendto_error is not None:
            raise self.mod.sendto_error
        self.sent.append((bytes(data), addr))

    def connect(self, addr):
        self.connect_to = addr
        if self.mod.connect_error is not None:
            raise self.mod.connect_error
        if self.mod.connect_now:
            self.connected = True
            return
        raise OSError(115)  # EINPROGRESS

    def send(self, data):
        if self.mod.send_errors:
            raise self.mod.send_errors.pop(0)
        n = len(data)
        if self.mod.send_limits:
            n = min(n, self.mod.send_limits.pop(0))
        self.sent.append(bytes(data[:n]))
        return n

    def recv(self, n):
        if self.mod.recv_error is not None:
            raise self.mod.recv_error
        if not self.queue:
            raise OSError(11)  # EAGAIN
        data = self.queue.pop(0)
        if self.kind == FakeInetModule.SOCK_STREAM:
            assert n <= 16
            if len(data) > n:
                self.queue.insert(0, data[n:])
                data = data[:n]
        return data

    def close(self):
        self.closes += 1
        if self.mod.close_error:
            raise OSError(5)


class FakeInetModule:
    """socket with UDP and TCP: the sockets made, and errors on command."""
    AF_INET = 2
    SOCK_STREAM = 1
    SOCK_DGRAM = 2

    def __init__(self):
        self.sockets = []
        self.socket_errors = []  # raised by the next socket() calls, in order (None: none)
        self.sendto_error = None
        self.connect_error = None
        self.connect_now = False
        self.send_errors = []
        self.send_limits = []
        self.recv_error = None
        self.close_error = False

    def socket(self, family, kind):
        assert family == 2 and kind in (1, 2)
        if self.socket_errors:
            error = self.socket_errors.pop(0)
            if error is not None:
                raise error
        return FakeInetSock(self, kind)

    def udp(self):
        return [s for s in self.sockets if s.kind == self.SOCK_DGRAM][-1]

    def tcp(self):
        return [s for s in self.sockets if s.kind == self.SOCK_STREAM][-1]


class FakeInetPoll:
    def __init__(self):
        self.masks = {}

    def register(self, sock, mask):
        self.masks[id(sock)] = (sock, mask)

    def modify(self, sock, mask):
        assert id(sock) in self.masks
        self.masks[id(sock)] = (sock, mask)

    def unregister(self, sock):
        del self.masks[id(sock)]

    def ipoll(self, timeout):
        assert timeout == 0
        sel = FakeInetSelect
        for sock, mask in list(self.masks.values()):
            ev = 0
            if sock.kind == FakeInetModule.SOCK_DGRAM:
                ev = sel.POLLIN if sock.queue else 0
            else:
                if sock.hup:
                    ev |= sel.POLLHUP
                if sock.connected and sock.writable and mask & sel.POLLOUT:
                    ev |= sel.POLLOUT
                if sock.queue and mask & sel.POLLIN:
                    ev |= sel.POLLIN
            if ev:
                yield (sock, ev)


class FakeInetSelect:
    POLLIN = 1
    POLLOUT = 4
    POLLERR = 8
    POLLHUP = 16

    def __init__(self):
        self.polls = []

    def poll(self):
        p = FakeInetPoll()
        self.polls.append(p)
        return p


def inet_link(kind="rp2"):
    """A board link with its internet probe on fake socket and select modules and a clock."""
    clock = Clock(1000)
    mod = FakeInetModule()
    sel = FakeInetSelect()
    wlan = FakeRp2Wlan() if kind == "rp2" else FakeEsp32Wlan()
    cls = w.Cyw43Link if kind == "rp2" else w.Esp32Link
    link = cls(wlan, socket_mod=mod, select_mod=sel, now_ms=clock.now,
               ticks_diff=fake_ticks_diff)
    return link, wlan, mod, sel.polls[-1], clock


def dns_reply(query, rcode=0, addr=None, id_delta=0, cut=0):
    """The reply to query: its id (+ id_delta), rcode, an A record of addr, cut bytes short."""
    r = bytearray(query)
    ident = (((query[0] << 8) | query[1]) + id_delta) & 0xFFFF
    r[0], r[1], r[2], r[3] = ident >> 8, ident & 0xFF, 0x81, 0x80 | rcode
    if addr is not None:
        r[7] = 1
        r += bytes([0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 0x3C, 0, 4]) + bytes(addr)
    return bytes(r[:len(r) - cut])


def test_P17_link_dns_probe():
    for kind in ("rp2", "esp32"):
        # A pass, the server the station's (ifconfig()[3]): one non-blocking UDP socket, the
        # query sent to it on 53; RUNNING until the answer, then (OK, 0), the socket closed
        # once and unregistered
        link, wlan, mod, poll, clock = inet_link(kind)
        assert link.dns_start((0, 0, 0, 0), "example.com", 300)
        udp = mod.udp()
        assert not udp.blocking and len(mod.sockets) == 1
        query, addr = udp.sent[0]
        assert addr == ("192.168.1.1", 53) and query == w.dns_query_build(
            (query[0] << 8) | query[1], "example.com")
        assert link.dns_read() == (w.PROBE_RUNNING, 0)
        udp.queue.append(dns_reply(query, 0, (93, 184, 216, 34)))
        assert link.dns_read() == (w.PROBE_OK, 0)
        assert udp.closes == 1 and not poll.masks
        assert link.dns_read() == (w.PROBE_OK, 0) and udp.closes == 1

    # A set server; NXDOMAIN, NODATA, malformed; a foreign id first
    for rcode, addr, cut, want in ((3, None, 0, (w.PROBE_OK, 3)),
                                   (0, None, 0, (w.PROBE_FAILED, -2)),
                                   (0, (1, 2, 3, 4), 2, (w.PROBE_FAILED, -3))):
        link, wlan, mod, poll, clock = inet_link()
        assert link.dns_start((9, 9, 9, 9), "example.com", 300)
        query, addr_to = mod.udp().sent[0]
        assert addr_to == ("9.9.9.9", 53)
        mod.udp().queue.append(dns_reply(query, rcode, addr, cut=cut))
        assert link.dns_read() == want, (rcode, addr, cut)
    link, wlan, mod, poll, clock = inet_link()
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    query = mod.udp().sent[0][0]
    mod.udp().queue += [dns_reply(query, 0, (1, 1, 1, 1), id_delta=1),
                        dns_reply(query, 0, (2, 2, 2, 2))]
    assert link.dns_read() == (w.PROBE_OK, 0)

    # The deadline: RUNNING at 299, (FAILED, -1) at 300 and closed, also by the link's read()
    link, wlan, mod, poll, clock = inet_link()
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    clock.add(299)
    assert link.dns_read() == (w.PROBE_RUNNING, 0)
    clock.add(1)
    assert link.dns_read() == (w.PROBE_FAILED, -1) and mod.udp().closes == 1
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    clock.add(300)
    link.read()
    assert mod.udp().closes == 1 and link.dns_read() == (w.PROBE_FAILED, -1)

    # leave() and LINK_OFF abandon: closed, RUNNING; the next start closes the last
    link, wlan, mod, poll, clock = inet_link()
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    link.leave()
    assert mod.udp().closes == 1 and link.dns_read() == (w.PROBE_RUNNING, 0)
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    wlan.active(False)
    link.read()
    assert mod.udp().closes == 1 and link.dns_read() == (w.PROBE_RUNNING, 0)
    wlan.active(True)
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    first = mod.udp()
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    assert first.closes == 1 and mod.udp().closes == 0

    # Skipped: no DNS server, socket() raising MemoryError or OSError; nothing open
    link, wlan, mod, poll, clock = inet_link()
    wlan.ifconfig = lambda: ("192.168.1.23", "255.255.255.0", "192.168.1.1", "0.0.0.0")
    assert not link.dns_start((0, 0, 0, 0), "example.com", 300)
    assert not mod.sockets
    for error in (MemoryError(), OSError(23)):
        link, wlan, mod, poll, clock = inet_link()
        mod.socket_errors = [error]
        assert not link.dns_start((0, 0, 0, 0), "example.com", 300)
        assert not mod.sockets

    # sendto() raising, recv() raising (not EAGAIN): (FAILED, -1), the socket closed once,
    # even a close() that raises
    link, wlan, mod, poll, clock = inet_link()
    mod.sendto_error = OSError(113)
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    assert link.dns_read() == (w.PROBE_FAILED, -1) and mod.udp().closes == 1
    link, wlan, mod, poll, clock = inet_link()
    mod.close_error = True
    assert link.dns_start((0, 0, 0, 0), "example.com", 300)
    mod.udp().queue.append(b"x")
    mod.recv_error = OSError(104)
    assert link.dns_read() == (w.PROBE_FAILED, -1) and mod.udp().closes == 1

    # Without UDP / TCP sockets or select.poll(): None, and the manager refuses the probe
    for socket_mod, select_mod in ((FakeSocketModule(), FakeInetSelect()),
                                   (FakeInetModule(), object())):
        link = w.Cyw43Link(FakeRp2Wlan(), socket_mod=socket_mod, select_mod=select_mod,
                           now_ms=Clock(0).now, ticks_diff=fake_ticks_diff)
        assert link.dns_start is None and link.http_read is None
        assert inet_rejects(link, **inet_config())
        assert inet_rejects(link, **inet_config(w.INET_HTTP))
    link, wlan, mod, poll, clock = inet_link()
    assert not inet_rejects(link, **inet_config())


def test_P18_link_http_probe():
    request = w.http_request_build("10.0.0.5", 80, "/generate_204")

    # A strict IPv4: no UDP socket; connect() in progress (EINPROGRESS), POLLOUT, the request
    # sent whole, the status line read: (OK, 204), the socket closed once
    link, wlan, mod, poll, clock = inet_link()
    assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/generate_204", 80, 3000)
    tcp = mod.tcp()
    assert len(mod.sockets) == 1 and not tcp.blocking and tcp.connect_to == ("10.0.0.5", 80)
    assert link.http_read() == (w.PROBE_RUNNING, 0) and not tcp.sent
    tcp.connected = True
    assert link.http_read() == (w.PROBE_RUNNING, 0)
    assert b"".join(tcp.sent) == request
    tcp.queue.append(b"HTTP/1.1 204 No Content\r\n")
    assert link.http_read() == (w.PROBE_OK, 204) and tcp.closes == 1 and not poll.masks

    # A name: resolved by a query of ours, then the connect to the answer's address
    link, wlan, mod, poll, clock = inet_link("esp32")
    assert link.http_start((0, 0, 0, 0), "probe.test", "/", 8080, 3000)
    assert len(mod.sockets) == 2  # both opened at the start
    udp, tcp = mod.udp(), mod.tcp()
    assert tcp.connect_to is None
    udp.queue.append(dns_reply(udp.sent[0][0], 0, (10, 0, 0, 9)))
    assert link.http_read() == (w.PROBE_RUNNING, 0)
    assert udp.closes == 1 and tcp.connect_to == ("10.0.0.9", 8080)
    tcp.connected = True
    tcp.queue.append(b"HTTP/1.0 302 Found\r\n")
    assert link.http_read() == (w.PROBE_OK, 302)  # sent and read in one: every ready stage
    assert b"Host: probe.test:8080\r\n" in b"".join(tcp.sent) and tcp.closes == 1

    # The name not resolved (NXDOMAIN, or no answer by the deadline): -2, both closed
    link, wlan, mod, poll, clock = inet_link()
    assert link.http_start((0, 0, 0, 0), "probe.test", "/", 80, 3000)
    mod.udp().queue.append(dns_reply(mod.udp().sent[0][0], 3))
    assert link.http_read() == (w.PROBE_FAILED, -2)
    assert mod.udp().closes == 1 and mod.tcp().closes == 1
    link, wlan, mod, poll, clock = inet_link()
    assert link.http_start((0, 0, 0, 0), "probe.test", "/", 80, 3000)
    clock.add(3000)
    assert link.http_read() == (w.PROBE_FAILED, -2)

    # Refused (POLLHUP while connecting), a connect that fails at once, no answer by the
    # deadline: -1
    link, wlan, mod, poll, clock = inet_link()
    assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/", 80, 3000)
    mod.tcp().hup = True
    assert link.http_read() == (w.PROBE_FAILED, -1) and mod.tcp().closes == 1
    link, wlan, mod, poll, clock = inet_link()
    mod.connect_error = OSError(113)
    assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/", 80, 3000)
    assert link.http_read() == (w.PROBE_FAILED, -1) and mod.tcp().closes == 1
    link, wlan, mod, poll, clock = inet_link()
    assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/", 80, 3000)
    clock.add(2999)
    assert link.http_read() == (w.PROBE_RUNNING, 0)
    clock.add(1)
    assert link.http_read() == (w.PROBE_FAILED, -1)

    # A partial send, then an OSError EAGAIN (not yet): the request goes out whole
    link, wlan, mod, poll, clock = inet_link()
    mod.connect_now = True
    mod.send_limits = [10]
    mod.send_errors = []
    assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/generate_204", 80, 3000)
    tcp = mod.tcp()
    tcp.connected = True
    assert link.http_read() == (w.PROBE_RUNNING, 0) and len(tcp.sent) == 1
    mod.send_errors = [OSError(11)]
    assert link.http_read() == (w.PROBE_RUNNING, 0) and len(tcp.sent) == 1
    assert link.http_read() == (w.PROBE_RUNNING, 0)
    assert b"".join(tcp.sent) == request

    # Another send error: -1; MemoryError on send: -1
    for error in (OSError(32), MemoryError()):
        link, wlan, mod, poll, clock = inet_link()
        mod.connect_now = True
        mod.send_errors = [error]
        assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/", 80, 3000)
        mod.tcp().connected = True
        assert link.http_read() == (w.PROBE_FAILED, -1) and mod.tcp().closes == 1

    # The status line in pieces; the peer's close before it: -1 with no byte, -3 after some;
    # recv() EAGAIN is not yet
    for pieces, want in (([b"HTTP/1.", b"1 200 OK\r\n"], (w.PROBE_OK, 200)),
                         ([b""], (w.PROBE_FAILED, -1)),
                         ([b"HTT", b""], (w.PROBE_FAILED, -3)),
                         ([b"<html>"], None)):
        link, wlan, mod, poll, clock = inet_link()
        mod.connect_now = True
        assert link.http_start((0, 0, 0, 0), "10.0.0.5", "/", 80, 3000)
        tcp = mod.tcp()
        tcp.connected = True
        assert link.http_read() == (w.PROBE_RUNNING, 0)  # sent
        assert link.http_read() == (w.PROBE_RUNNING, 0)  # nothing yet (EAGAIN)
        result = None
        for piece in pieces:
            tcp.queue.append(piece)
            result = link.http_read()
        assert result == (want if want is not None else (w.PROBE_FAILED, -3)), pieces
        assert tcp.closes == 1

    # Skipped: the second socket() failing closes the first; MemoryError at the first
    link, wlan, mod, poll, clock = inet_link()
    mod.socket_errors = [None, OSError(23)]
    assert not link.http_start((0, 0, 0, 0), "probe.test", "/", 80, 3000)
    assert len(mod.sockets) == 1 and mod.sockets[0].closes == 1
    link, wlan, mod, poll, clock = inet_link()
    mod.socket_errors = [MemoryError()]
    assert not link.http_start((0, 0, 0, 0), "10.0.0.5", "/", 80, 3000)
    assert not mod.sockets

    # leave() and LINK_OFF close both sockets; RUNNING after
    link, wlan, mod, poll, clock = inet_link()
    assert link.http_start((0, 0, 0, 0), "probe.test", "/", 80, 3000)
    link.leave()
    assert mod.udp().closes == 1 and mod.tcp().closes == 1
    assert link.http_read() == (w.PROBE_RUNNING, 0)
    assert link.http_start((0, 0, 0, 0), "probe.test", "/", 80, 3000)
    wlan.active(False)
    link.read()
    assert mod.udp().closes == 1 and mod.tcp().closes == 1


# ---------------------------------------------------------------------------------------
#  The store (micropython/owlink_store.py): P19 to P22 (reload in P23), the C K01 to K10's cases
# ---------------------------------------------------------------------------------------

import owlink_store as ws  # noqa: E402
import struct  # noqa: E402

_ST_SLOT = 2048
_ST_NET0 = 16 + 475


class RamBackend:
    """Two 2 KB slots in RAM that can fail, tear or change each step on command."""

    slot_size = _ST_SLOT

    def __init__(self):
        self.mem = [bytearray(b"\xff" * _ST_SLOT), bytearray(b"\xff" * _ST_SLOT)]
        self.inits = 0
        self.reads = 0
        self.erases = 0
        self.writes = 0
        self.bad = False
        self.clear()

    def clear(self):
        self.init_ok = True
        self.fail_read = 0        # this read call (from 1) returns False
        self.short_read = False   # reads return one byte fewer
        self.fail_erase_from = 0  # erase calls from this one return False
        self.fail_erase_only = 0  # this erase call returns False
        self.raise_erase_only = 0  # this erase call raises
        self.tear = 0             # a write stores this many bytes and returns False
        self.write_false = False  # a write stores everything and returns False
        self.write_raises = False
        self.corrupt = False      # a write stores byte 200 inverted
        self.flip_read_slot = -1  # reads of this slot return byte 300 inverted
        self.flip_body_slot = -1  # this slot's flip_body_nth body read returns a byte inverted
        self.flip_body_nth = 0
        self.body_reads = [0, 0]
        self.header_only = False  # erase() sets only the header to 0xFF

    def init(self):
        self.inits += 1
        return self.init_ok

    def read(self, slot, offset, n):
        self.reads += 1
        if slot not in (0, 1) or offset + n > _ST_SLOT:
            self.bad = True
            return False
        if self.reads == self.fail_read:
            return False
        data = bytearray(self.mem[slot][offset:offset + n])
        if self.flip_read_slot == slot and offset <= 300 < offset + n:
            data[300 - offset] ^= 0xFF
        if offset == 16 and self.flip_body_slot == slot:
            self.body_reads[slot] += 1
            if self.body_reads[slot] == self.flip_body_nth:
                data[5] ^= 0xFF
        if self.short_read:
            data = data[:-1]
        return bytes(data)

    def write(self, slot, data):
        self.writes += 1
        if self.write_raises:
            raise OSError(28)
        if self.tear:
            self.mem[slot][:self.tear] = data[:self.tear]
            return False
        self.mem[slot][:len(data)] = data
        if self.corrupt:
            self.mem[slot][200] ^= 0xFF
        return not self.write_false

    def erase(self, slot):
        self.erases += 1
        if self.erases == self.raise_erase_only:
            raise OSError(99)
        if self.erases == self.fail_erase_only or (self.fail_erase_from and
                                                   self.erases >= self.fail_erase_from):
            return False
        n = 16 if self.header_only else _ST_SLOT
        self.mem[slot][:n] = b"\xff" * n
        return True


def _st_fix_crc(b, slot):
    m = b.mem[slot]
    length = m[6] | (m[7] << 8)
    m[12:16] = struct.pack("<I", ws.crc32(bytes(m[16:16 + length]), ws.crc32(bytes(m[:12]))))


def _st_set_seq(b, slot, seq):
    b.mem[slot][8:12] = struct.pack("<I", seq)
    _st_fix_crc(b, slot)


def _st_poke(b, offset, value, slot=1):
    b.mem[slot][16 + offset] = value
    _st_fix_crc(b, slot)


def _st_seq(b, slot):
    return struct.unpack_from("<I", b.mem[slot], 8)[0]


def _st_setup(two=False):
    """A fresh backend, a store on it with "A" saved (slot 0, sequence 1), and "B" with two."""
    b = RamBackend()
    s = ws.Store(b)
    assert s.data is None
    s.save([("A", "passA")])
    if two:
        s.save([("B", "passB")])
    return b, s


def _st_loads(b, ssid):
    """A new store on b; it when it loaded a record whose first SSID is ssid, else None."""
    s = ws.Store(b)
    if s.data is not None and s.data.networks[0][0] == ssid:
        return s
    return None


def _st_raises(exc, fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except exc:
        return True
    return False


def _st_full_config(host=None, path=None):
    """Every configuration keyword away from its default, the strings at their longest."""
    if host is None:
        host = ".".join(("a" * 63, "a" * 63, "a" * 63, "a" * 61))
    if path is None:
        path = "/" + "".join(chr(ord("A") + i % 26) for i in range(1, 128))
    return dict(
        poll_period_ms=40, start_timeout_ms=6000, join_timeout_ms=21000,
        recovery_timeout_ms=22000, backoff_base_ms=1500, backoff_max_ms=31000, jitter_pct=40,
        restart_after_failures=6, leave_timeout_ms=350, select=w.SELECT_STRONGEST,
        prefer_last=True, scan_timeout_ms=11000, health_period_ms=30000,
        health_timeout_ms=4000, health_failures=3, health_target=(10, 0, 0, 1),
        scan_bssid=True, cooldown_ms=60000, cooldown_failures=4, roam_rssi_dbm=-70,
        roam_check_ms=6000, roam_scan_ms=120000, roam_scan_min_ms=70000, roam_margin_db=9,
        roam_scope=w.ROAM_LIST, inet_period_ms=60000, inet_kind=w.INET_HTTP, inet_host=host,
        inet_path=path, inet_port=8080, inet_status=200, inet_dns_server=(8, 8, 4, 4),
        inet_timeout_ms=4500, inet_failures=3, inet_rejoin=True)


def _st_eight():
    nets = [("net%d" % i, "pass%d" % i) for i in range(8)]
    nets[0] = ("net0", None)
    nets[1] = ("net1", "")
    nets[2] = ("S" * 32, "P" * 64, b"\x02\x00\x00\x00\x00\x22")
    nets[3] = ("net3", "pass3", b"\x0a\x33\x00\x00\x00\x00")
    nets[7] = ("net7", "pass7", b"\x02\x00\x00\x00\x77\x00")
    return nets


def test_P19_store_round_trip():
    b = RamBackend()
    s = ws.Store(b)
    cfg = _st_full_config()
    nets = _st_eight()[:ws.NETWORKS_MAX]
    s.save(nets, cfg)
    s2 = ws.Store(b)
    d = s2.data
    assert d.sequence == 1 and d.config == cfg
    assert d.networks == [(e[0], e[1], e[2] if len(e) == 3 else None) for e in nets]
    w.OWLink(w._CheckLink(), networks=d.networks, now_ms=lambda: 0,
             ticks_diff=fake_ticks_diff, rand32=lambda: 0, **d.config)
    # One network, no configuration; {} writes the same bytes as None
    s2.save([("net0", None)])
    d = ws.Store(b).data
    assert d.config == {} and d.networks == [("net0", None, None)] and d.sequence == 2
    first = bytes(b.mem[1][:ws.RECORD_SIZE])
    s2.save([("net0", None)], {})
    b.mem[0][8:12] = b.mem[1][8:12]  # the sequences apart, the bytes equal
    _st_fix_crc(b, 0)
    assert bytes(b.mem[0][:ws.RECORD_SIZE]) == first
    # "" and None kept apart with the probe off; the data never changes after open
    s3 = ws.Store(b)
    loaded = s3.data
    s3.save([("x", None)], {"inet_host": "", "inet_path": None})
    assert s3.data is loaded
    d = ws.Store(b).data
    assert d.config["inet_host"] == "" and d.config["inet_path"] is None
    assert not b.bad


def test_P19_store_slots():
    b, s = _st_setup()
    assert _st_seq(b, 0) == 1
    s.save([("A", "passA")])
    assert _st_seq(b, 1) == 2
    s.save([("C", None)])
    assert _st_seq(b, 0) == 3 and _st_loads(b, "C").data.sequence == 3
    inits = b.inits
    s2 = _st_loads(b, "C")
    assert b.inits == inits + 1
    s2.save([("A", "passA")])  # slot 0 the newer: the save outranks both
    assert _st_seq(b, 1) == 4 and _st_loads(b, "A")
    b, s = _st_setup(True)
    _st_set_seq(b, 0, 0xFFFFFFFF)
    _st_set_seq(b, 1, 1)
    assert _st_loads(b, "B")
    _st_set_seq(b, 0, 1)
    _st_set_seq(b, 1, 0xFFFFFFFF)
    assert _st_loads(b, "A")
    _st_set_seq(b, 0, 5)
    _st_set_seq(b, 1, 5)
    assert _st_loads(b, "A")
    b, s = _st_setup()
    _st_set_seq(b, 0, 0x80000000)
    s2 = _st_loads(b, "A")
    assert s2.data.sequence == 0x80000000
    s2.save([("C", None)])
    assert _st_seq(b, 1) == 0x80000001 and _st_loads(b, "C")
    assert ws.Store(RamBackend()).data is None
    b, s = _st_setup()
    b.mem[0][6:8] = b"\xff\xff"
    assert ws.Store(b).data is None
    b.mem[0][6:8] = struct.pack("<H", _ST_SLOT - 15)
    assert ws.Store(b).data is None
    b.mem[0][6:8] = struct.pack("<H", _ST_SLOT - 16)
    b.mem[0][16 + 1800:_ST_SLOT] = bytes(_ST_SLOT - 16 - 1800)
    _st_fix_crc(b, 0)
    assert _st_loads(b, "A") and not b.bad


def test_P19_store_failures():
    n = [("N", "passN")]

    def failed(b, s):
        try:
            s.save(n)
        except OSError:
            b.clear()
            return True
        return False

    b, s = _st_setup()
    b.fail_erase_from = b.erases + 1
    assert failed(b, s) and _st_loads(b, "A")
    b, s = _st_setup()
    b.tear = 100
    assert failed(b, s) and b.mem[1][0] == 0xFF and _st_loads(b, "A")
    for second_fails, new in ((False, "A"), (True, "N")):
        b, s = _st_setup()
        b.write_false = True
        b.fail_erase_only = b.erases + 2 if second_fails else 0
        assert failed(b, s) and _st_loads(b, new)
        b, s = _st_setup()
        b.flip_read_slot = 1
        b.fail_erase_only = b.erases + 2 if second_fails else 0
        assert failed(b, s) and _st_loads(b, new)
        b, s = _st_setup()
        b.corrupt = True
        b.fail_erase_only = b.erases + 2 if second_fails else 0
        assert failed(b, s) and _st_loads(b, "A")
    # The same target next time
    b, s = _st_setup()
    b.write_false = True
    assert failed(b, s)
    s.save([("C", "passC")])
    assert _st_seq(b, 1) == 2 and _st_loads(b, "C")
    # A torn erase, a flipped header byte, a flipped body byte
    b, s = _st_setup(True)
    b.mem[1][16 + 500:16 + 700] = b"\xff" * 200
    assert _st_loads(b, "A")
    b, s = _st_setup(True)
    b.mem[1][9] ^= 1
    assert _st_loads(b, "A")
    b, s = _st_setup(True)
    b.mem[1][19] ^= 0x40
    assert _st_loads(b, "A")
    # erase() cut after its first slot; then the current slot's erase failing and a save
    b, s = _st_setup(True)
    b.fail_erase_from = b.erases + 2
    assert _st_raises(OSError, s.erase)
    b.clear()
    assert _st_loads(b, "B")
    b, s = _st_setup(True)
    b.fail_erase_from = b.erases + 2
    assert _st_raises(OSError, s.erase)
    b.clear()
    s.save([("C", "passC")])
    assert _st_seq(b, 0) == 3 and _st_loads(b, "C")
    # At open, the newer body reads differently the second time
    b, s = _st_setup(True)
    b.flip_body_slot = 1
    b.flip_body_nth = 2
    s2 = _st_loads(b, "A")
    assert s2 and s2.current == 0
    b.clear()
    s2.save([("C", "passC")])
    assert _st_seq(b, 1) == 3 and _st_loads(b, "C")
    # A write that raises, whose second erase raises too: the write's error is seen
    b, s = _st_setup()
    b.write_raises = True
    b.raise_erase_only = b.erases + 2
    try:
        s.save(n)
        assert False, "no error"
    except OSError as e:
        assert e.args[0] == 28
    assert not b.bad


def test_P19_store_checks():
    def invalid(patch):
        """Slot 1 patched: it is skipped and slot 0 loads."""
        b, s = _st_setup(True)
        patch(b)
        _st_fix_crc(b, 1)
        return _st_loads(b, "A") is not None

    b, s = _st_setup(True)
    b.mem[1][6:8] = struct.pack("<H", 1800 + 20)
    b.mem[1][16 + 1800:16 + 1820] = b"\x5a" * 20
    _st_fix_crc(b, 1)
    assert _st_loads(b, "B")
    # Shorter than 1800 (a 0.15.0 record of 1316 too): invalid
    assert invalid(lambda b: b.mem[1].__setitem__(slice(6, 8), struct.pack("<H", 1316)))
    assert invalid(lambda b: b.mem[1].__setitem__(slice(6, 8), struct.pack("<H", 1799)))
    assert invalid(lambda b: b.mem[1].__setitem__(4, 2))
    assert invalid(lambda b: b.mem[1].__setitem__(0, ord("X")))
    assert invalid(lambda b: b.mem[1].__setitem__(slice(_ST_NET0, _ST_NET0 + 33), b"x" * 33))
    assert invalid(lambda b: b.mem[1].__setitem__(slice(_ST_NET0 + 33, _ST_NET0 + 98),
                                                  b"x" * 65))
    assert invalid(lambda b: b.mem[1].__setitem__(16 + 91, 0))
    assert invalid(lambda b: b.mem[1].__setitem__(16 + 91, 9))
    assert invalid(lambda b: b.mem[1].__setitem__(_ST_NET0, 0))
    for offset, value in ((73, 2), (0, 0)):  # a boolean of 2; poll_period_ms 0
        b, s = _st_setup()
        s.save(_st_eight()[:ws.NETWORKS_MAX], _st_full_config())
        _st_poke(b, offset, value)
        assert _st_loads(b, "A")
    b, s = _st_setup()
    cfg = _st_full_config()
    cfg["inet_period_ms"] = 0  # the host unchecked by the configuration: only its NUL counts
    s.save(_st_eight()[:ws.NETWORKS_MAX], cfg)
    b.mem[1][16 + 92:16 + 346] = b"h" * 254
    _st_fix_crc(b, 1)
    assert _st_loads(b, "A")
    # Flag bit 0 clear: nothing of the configuration area is read
    b, s = _st_setup(True)
    _st_poke(b, 73, 2)
    _st_poke(b, 0, 0)
    b.mem[1][16 + 92:16 + 346] = b"h" * 254
    _st_poke(b, 90, 0x06)
    assert _st_loads(b, "B").data.config == {}
    # Unknown flag bits ignored
    b, s = _st_setup(True)
    _st_poke(b, 90, 0x80)
    _st_poke(b, 475 + 104, 0x81)
    assert _st_loads(b, "B").data.networks == [("B", "passB", None)]
    # A newer record whose body fails is skipped, then outranked and replaced
    b, s = _st_setup(True)
    _st_poke(b, 91, 0)
    s2 = _st_loads(b, "A")
    s2.save([("C", None)])
    assert _st_seq(b, 1) == 3 and _st_loads(b, "C")


def test_P19_store_results():
    class Missing(RamBackend):
        def __init__(self, name):
            RamBackend.__init__(self)
            setattr(self, name, None)

    for name in ("init", "read", "write", "erase"):
        assert _st_raises(ValueError, ws.Store, Missing(name))
    small = RamBackend()
    small.slot_size = ws.RECORD_SIZE - 1
    assert _st_raises(ValueError, ws.Store, small)
    b, s = _st_setup(True)
    b.init_ok = False
    assert _st_raises(OSError, ws.Store, b)
    b.clear()
    b.fail_read = b.reads + 1
    assert _st_raises(OSError, ws.Store, b)
    b.clear()
    b.short_read = True
    assert _st_raises(OSError, ws.Store, b)
    b.clear()
    s = ws.Store(RamBackend())
    one = [("X", None)]
    for networks in ([], [("n%d" % i, None) for i in range(ws.NETWORKS_MAX + 1)], [("", None)],
                     [("X", "p" * 65)], [("X", None, b"\x01\x00\x00\x00\x00\x00")]):
        assert _st_raises(ValueError, s.save, networks)
    for config in ({"poll_period_ms": 0}, {"poll_period_ms": 1.5}, {"poll_period_ms": "50"},
                   {"health_timeout_ms": -1}, {"restart_after_failures": 256},
                   {"inet_host": 5}, {"inet_host": "a" * 254}, {"inet_path": "/" + "p" * 128},
                   {"prefer_last": 2}, {"health_target": (1, 2, 3)},
                   {"scan_timeout_ms": 1 << 32}, {"inet_port": 65536}):
        assert _st_raises(ValueError, s.save, one, config), config
    assert _st_raises(TypeError, s.save, one, {"now_ms": 0})
    assert _st_raises(TypeError, s.save, one, {"networks": 0})
    assert s.highest == 0
    s.save(one)
    s.erase()
    assert s.current == -1 and ws.Store(s._backend).data is None


def test_P19_store_edit():
    """The C K11 as the twin has it: the UTF-8 check, the edit's steps and results, make_room
    and keep, an exact fill, the sequence never repeated after an erase."""
    for good in (b"", b"abc", b"\xc3\xa9", b"\xe2\x82\xac", b"\xf0\x9f\x98\x80",
                 b"\xf4\x8f\xbf\xbf", b"\xed\x9f\xbf", b"\xc2\x80"):
        assert w._utf8_ok(good), good
    for bad in (b"\xc0\x80", b"\xe0\x80\x80", b"\xed\xa0\x80", b"\xf4\x90\x80\x80", b"\xf5",
                b"\x80", b"\xc3", b"\xe2\x82", b"\xf0\x9f\x98", b"\xc3\x28"):
        assert not w._utf8_ok(bad), bad
    s = ws.Store(RamBackend())
    nets = [("n%d" % k, None) for k in range(ws.NETWORKS_MAX)]
    # Nothing stored: NO_ENTRY unless FIRST; a stale sequence first
    assert s.edit(op=ws.EDIT_MOVE, j=1)[0] == "ERR_NO_ENTRY"
    assert s.edit(sequence=5, op=ws.EDIT_FIRST, net=("A", None))[0] == "ERR_STALE"
    assert s.edit(op=9)[0] == "ERR_CONFIG" and s.edit(op=ws.EDIT_FIRST)[0] == "ERR_NULL"
    s.save(nets)
    seq = s.highest
    # Full, a new one first: the last dropped from the record itself
    result, data, values = s.edit(op=ws.EDIT_FIRST, net=("fresh", "pw"))
    assert result == "OK" and [n[0] for n in data.networks] == (
        ["fresh"] + [n[0] for n in nets[:-1]])
    body = bytes(s._backend.mem[s.current][16:16 + struct.calcsize(ws._BODY)])
    assert struct.unpack(ws._BODY, body)[ws._V_COUNT] == ws.NETWORKS_MAX  # dropped in the record
    result, data, _ = s.edit(op=ws.EDIT_FORGET, i=0)
    assert [n[0] for n in data.networks] == [n[0] for n in nets[:-1]]
    # Move, forget, the index checks, the only network
    result, data, _ = s.edit(op=ws.EDIT_MOVE, i=0, j=1)
    assert result == "OK" and data.networks[1][0] == "n0"
    assert s.edit(op=ws.EDIT_MOVE, i=0, j=9)[0] == "ERR_CONFIG"
    assert s.edit(sequence=seq, op=ws.EDIT_FORGET, i=0)[0] == "ERR_STALE"
    s.save([("A", None)])
    assert s.edit(op=ws.EDIT_FORGET, i=0)[0] == "ERR_NETWORKS"
    # Values: a bad key or value refused before a stale sequence; read back sorted
    assert s.edit(sequence=1, set_values=[("a", "v" * 64)])[0] == "ERR_CONFIG"
    assert s.edit(set_values=[("Name", "x")])[0] == "ERR_CONFIG"
    result, _, values = s.edit(set_values=[("b", "2"), ("a", "1")])
    assert result == "OK" and values == [("a", "1"), ("b", "2")]
    assert s.read_values() == ("OK", [("a", "1"), ("b", "2")])
    s.save([("B", None)])  # a save keeps them
    assert s.read_values()[1] == [("a", "1"), ("b", "2")]
    assert ws.store_value(values, "a") == "1" and ws.store_value(values, "zz") is None
    # Six pairs of 80 bytes fill the area exactly, from empty, without make_room
    s.erase()
    s.save([("A", None)])
    six = [("k%014d" % k, "v" * 63) for k in range(6)]
    result, _, values = s.edit(set_values=six)
    assert result == "OK" and sum(len(k) + len(v) + 2 for k, v in values) == ws.VALUES_MAX
    # Full: a new key refused without make_room; with it the last unnamed key goes, never one
    # kept
    assert s.edit(set_values=[("new", "x")])[0] == "ERR_CONFIG"
    result, _, values = s.edit(set_values=[("new", "x")], keep=[six[5][0]], make_room=True)
    assert result == "OK"
    keys = [k for k, _ in values]
    assert "new" in keys and six[5][0] in keys and six[4][0] not in keys and six[0][0] in keys
    # After an erase and a reload, the sequence goes on: never repeated
    before = s.highest
    s.erase()
    assert s.reload() is None and s.highest == before
    s.save([("C", None)])
    assert s.highest == before + 1


def test_P22_store_defaults():
    calls = []
    nets = [("D0", "pd0", b"\x02\x10\x20\x30\x40\x50"), ("D1", None)]
    cfg = {"cooldown_ms": 60000, "inet_host": "example.com", "health_target": [10, 0, 0, 1],
           "prefer_last": 1}

    def load_default():
        calls.append(1)
        return nets, cfg

    # Nothing stored: the defaults, as a save and a load give them, never saved
    b = RamBackend()
    s = ws.Store(b, load_default)
    d = s.data
    assert calls == [1] and not s.loaded and d.sequence == 0 and b.writes == 0
    assert d.networks == [("D0", "pd0", b"\x02\x10\x20\x30\x40\x50"), ("D1", None, None)]
    assert len(d.config) == 35 and d.config["health_target"] == (10, 0, 0, 1)
    assert d.config["prefer_last"] is True and d.config["cooldown_ms"] == 60000
    nets.append(("X", None))  # the caller's objects changed afterwards
    cfg["cooldown_ms"] = 1
    assert len(d.networks) == 2 and d.config["cooldown_ms"] == 60000
    nets.pop()
    cfg["cooldown_ms"] = 60000
    s.save(nets, cfg)
    s2 = ws.Store(b, load_default)
    assert s2.loaded and calls == [1] and s2.data.sequence == 1
    assert s2.data.networks == d.networks and s2.data.config == d.config
    # Only a record whose CRC fails: called; no load_default: None
    b.mem[0][19] ^= 0x40
    s3 = ws.Store(b, load_default)
    assert calls == [1, 1] and not s3.loaded and s3.data.networks == d.networks
    assert ws.Store(b).data is None
    # load_default raising, or giving what save() refuses: the error from Store()
    def raises():
        raise OSError(5)
    assert _st_raises(OSError, ws.Store, RamBackend(), raises)
    for bad in (([("", None)], None), ([("n%d" % i, None) for i in range(ws.NETWORKS_MAX + 1)],
                                       None),
                ([("ok", None)], {"poll_period_ms": 0}), ([("ok", None)], {"now_ms": 0})):
        b = RamBackend()
        assert _st_raises((ValueError, TypeError), ws.Store, b, lambda: bad)
        s = ws.Store(b)  # then, without it, the store saves
        s.save([("ok", None)])
        assert ws.Store(b).loaded


def test_P20_store_bytes():
    assert struct.calcsize(ws._HEADER) == 16
    assert struct.calcsize("<" + ws._NET) == 105
    assert struct.calcsize(ws._BODY) == 1800
    assert ws.crc32(b"123456789") == 0xCBF43926
    saved = ws._binascii_crc32
    ws._binascii_crc32 = None
    try:
        assert ws.crc32(b"123456789") == 0xCBF43926
        assert ws.crc32(b"56789", ws.crc32(b"1234")) == 0xCBF43926
    finally:
        ws._binascii_crc32 = saved
    b = RamBackend()
    s = ws.Store(b)
    s.save([("home", "secret-pass", b"\x02\x11\x22\x33\x44\x55"), ("cafe", None)],
           _st_full_config("example.com", "/generate_204"))
    m = b.mem[0]
    assert struct.unpack_from("<I", m, 12)[0] == 0x47C6EF4A  # K06's constant
    assert bytes(m[:4]) == b"OWLS" and m[6] == 0x08 and m[7] == 0x07
    assert bytes(m[16 + 1316:16 + 1800]) == bytes(484)  # no values
    assert m[16 + 90] == 0x07 and m[16 + 91] == 2 and m[_ST_NET0 + 104] == 1


def test_P21_file_backend_and_checks():
    import os
    try:
        import tempfile
        folder = tempfile.mkdtemp()
    except ImportError:  # MicroPython's unix and windows ports
        folder = "owlink_store_test"
        try:
            os.mkdir(folder)
        except OSError:
            pass
    prefix = folder + "/owlink"
    try:
        f = ws.FileBackend(prefix)
        assert f.read(0, 0, 4) == b"\xff" * 4  # missing
        assert f.erase(1) is True              # missing
        s = ws.Store(f)
        assert s.data is None
        s.save([("A", "passA")])               # a first save
        with open(prefix + ".0", "wb") as out:
            out.write(b"OW")                   # short
        assert f.read(0, 0, 4) == b"OW\xff\xff"
        assert ws.Store(f).data is None
        s = ws.Store(f)
        s.save([("B", None)])
        assert ws.Store(f).data.networks == [("B", None, None)]
        s.erase()
        assert ws.Store(f).data is None
    finally:
        for slot in (0, 1):
            try:
                os.remove("%s.%d" % (prefix, slot))
            except OSError:
                pass
        try:
            os.rmdir(folder)
        except OSError:
            pass
    # check_config(), check_networks() and the defaults
    w.check_config()
    w.check_config(**_st_full_config())
    assert _st_raises(TypeError, w.check_config, ssid="x")
    assert _st_raises(ValueError, w.check_config, poll_period_ms=0)
    assert w.check_networks([("a", None)]) == (("a", None, None),)
    assert _st_raises(ValueError, w.check_networks, [("", None)])
    link = w.OWLink(w._CheckLink(), networks=(("x", None),), now_ms=lambda: 0,
                    ticks_diff=fake_ticks_diff, rand32=lambda: 0)
    for key, value in w._CONFIG_DEFAULTS.items():
        got = getattr(link, key)
        assert (tuple(got) if key in ("health_target", "inet_dns_server") else got) == value, key


# ---------------------------------------------------------------------------------------
#  P23: the provisioning twin (owlink_prov.py): V01 to V10's cases where MicroPython has them,
#  its bytes against the C's (V06c pins the same values), its platform paths
# ---------------------------------------------------------------------------------------

import owlink_prov as pv  # noqa: E402
import re  # noqa: E402

# (name, length, CRC-32) of the C's bytes for test_V06c_bytes's inputs
_PV_PINNED = (
    ("setup_empty", 2665, 0x9C383314), ("setup_two", 2889, 0x3373C926),
    ("status_none", 2105, 0x0F7AB18D), ("status_trying", 2692, 0x3449230C),
    ("status_saved", 2215, 0x610854D5), ("status_unsaved", 2203, 0xD7070A73),
    ("status_failed", 2165, 0x9CCEFBC6), ("final", 2217, 0xDE87CBEA),
    ("refused", 2134, 0x1D31A81A), ("to_status", 83, 0x9745A062), ("to_root", 77, 0x5427371E),
    ("portal", 91, 0x85FE9460), ("portal_8080", 96, 0x0D92AB6B), ("bad", 104, 0xE73A5322),
    ("not_found", 64, 0x66EBEB89),
    ("frame_state", 13, 0x437BF003), ("result_info", 56, 0xEAF93538),
    ("result_url", 29, 0x38CF5D8E), ("result_empty", 14, 0x7E532EA8),
    ("dns_a", 45, 0xCEE76514), ("dns_aaaa", 29, 0x07244C01),
    # 0.16.0's pages, as the C V06c pins them
    ("setup_full", 4631, 0x279989DF), ("setup_names", 3041, 0xE1B87A91),
    ("confirm_forget", 2451, 0xB64C089F), ("confirm_clear", 2368, 0x2CAF076F),
    ("settings", 2168, 0x4A238EB5), ("refused_field", 2136, 0xC9D3C1E0),
    ("setup_custom", 2696, 0x13888DF0),
)
_PV_AP = (192, 168, 4, 1)
_PV_QUERY = (bytes((0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 7)) + b"example" +
             bytes((3,)) + b"com" + bytes((0, 0, 1, 0, 1)))


class PvLink:
    """The manager's link: a join to a good network comes up, one in bad (or with bad_pass)
    fails with AUTH_FAILED (raw 7), one in slow stays joining."""

    def __init__(self):
        self.joined = None
        self.password = None
        self.joins = []
        self.bad = set()
        self.slow = set()
        self.bad_pass = None
        self.bad_reason = w.AUTH_FAILED
        self.fail_next = 0       # the next joins that fail with bad_reason
        self.failing = False
        self.dropped = False
        self.restarts = 0
        self.channel = None      # info()'s channel, while joined
        self.info_calls = 0

    def join(self, ssid, password):
        self.joined, self.password = ssid, password
        self.joins.append(ssid)
        self.dropped = False
        self.failing = self.fail_next > 0
        self.fail_next = max(0, self.fail_next - 1)
        return True

    def leave(self):
        self.joined = None

    def read(self):
        if self.joined is None or self.dropped:
            return w.LINK_DOWN, w.NONE, 0
        if self.joined in self.bad or self.failing or (self.bad_pass is not None and
                                                       self.password == self.bad_pass):
            return w.LINK_FAILED, self.bad_reason, 7
        if self.joined in self.slow:
            return w.LINK_JOINING, w.NONE, 0
        return w.LINK_UP, w.NONE, 0

    def radio_restart(self):
        self.restarts += 1
        self.joined = None

    def info(self):
        self.info_calls += 1
        return {"ip": "192.168.1.50" if self.joined else None, "rssi": None,
                "channel": self.channel if self.joined else None, "bssid": None}


def _pv_ap_classes():
    """Access point fakes named as the drivers: CYW43 stores config() and brings it up at the
    next active(True) (one already up keeps its settings); WLAN (ESP32) refuses config() before
    active(True). Both refuse key=None and channel=0."""

    class _Ap:
        def __init__(self):
            self.calls = []
            self.stored = {}
            self.applied = None
            self.up = False
            self.addr = "192.168.4.1"
            self.reads_false = False  # MicroPython 1.24: active() reads the link, later

        def ifconfig(self):
            return (self.addr, "255.255.255.0", self.addr, self.addr)

        def active(self, *flag):
            if not flag:
                return self.up and not self.reads_false
            self.calls.append(("active", flag[0]))
            self._active(flag[0])

        def config(self, **kw):
            if "key" in kw and not isinstance(kw["key"], str):
                raise TypeError("key")
            if kw.get("channel", 1) == 0:
                raise ValueError("channel 0")
            self.calls.append(("config", dict(kw)))
            self._config(kw)

    class CYW43(_Ap):
        def _active(self, on):
            if on and not self.up:
                self.up = True
                self.applied = dict(self.stored)
            elif not on:
                self.up = False
                self.applied = None

        def _config(self, kw):
            self.stored.update(kw)

    class WLAN(_Ap):
        def _active(self, on):
            self.up = on
            if not on:
                self.applied = None

        def _config(self, kw):
            if not self.up:
                raise OSError(-12290)  # ESP_ERR_WIFI_MODE
            self.stored.update(kw)
            self.applied = dict(self.stored)

    return CYW43, WLAN


PvCYW43, PvWLAN = _pv_ap_classes()


class PvSta:
    def __init__(self, ap, link=None):
        self.ap = ap
        self.link = link        # the manager's link: a reset drops its join
        self.calls = []
        self.scan_results = []  # scan()'s tuples
        self.scan_raise = None  # an exception scan() raises
        self.scan_clock = None  # the clock scan() moves on by scan_ms
        self.scan_ms = 0
        self.scans = 0

    def scan(self):
        self.scans += 1
        if self.scan_clock is not None:
            self.scan_clock.add(self.scan_ms)
        if self.scan_raise is not None:
            raise self.scan_raise
        return list(self.scan_results)

    def config(self, name):
        assert name == "mac"
        return b"\x02\x00\x00\x00\xab\xcd"

    def deinit(self):
        self.calls.append("deinit")
        self.ap.stored = {}  # cyw43_deinit(): the access point's settings back to defaults
        if self.link is not None:
            self.link.joined = None  # and the station disconnected

    def active(self, on):
        self.calls.append(("active", on))


class PvSock:
    """A listening or UDP socket of PvSockets."""

    def __init__(self, mod, kind):
        self.mod = mod
        self.kind = kind
        self.bound = None
        self.backlog = None
        self.opts = []
        self.blocking = True
        self.closed = False
        self.pending = []  # connections waiting for accept()
        self.queue = []    # datagrams: (data, addr)
        self.sent = []
        mod.sockets.append(self)

    def setsockopt(self, level, name, value):
        self.opts.append((level, name, value))

    def bind(self, addr):
        if self.mod.bind_error:
            raise OSError(98)
        self.bound = addr

    def listen(self, n):
        self.backlog = n

    def setblocking(self, flag):
        self.blocking = flag

    def accept(self):
        if not self.pending:
            raise OSError(11)
        return self.pending.pop(0), ("192.168.4.16", 50000)

    def recvfrom(self, n):
        if not self.queue:
            raise OSError(11)
        data, addr = self.queue.pop(0)
        return data[:n], addr

    def sendto(self, data, addr):
        self.sent.append((bytes(data), addr))

    def close(self):
        self.closed = True

    def ready(self):
        return bool(self.pending or self.queue)


class PvConn:
    def __init__(self, request):
        self.rx = bytearray(request)
        self.tx = bytearray()
        self.closed = False
        self.reset = False
        self.limit = 0
        self.blocking = True

    def setblocking(self, flag):
        self.blocking = flag

    def recv(self, n):
        if self.reset:
            raise OSError(104)
        if not self.rx:
            raise OSError(11)
        data = bytes(self.rx[:n])
        self.rx = self.rx[n:]
        return data

    def send(self, data):
        if self.reset:
            raise OSError(104)
        n = len(data) if not self.limit else min(self.limit, len(data))
        self.tx += data[:n]
        return n

    def close(self):
        self.closed = True

    def ready(self):
        return bool(self.rx) or self.reset


class PvSockets:
    AF_INET = 2
    SOCK_STREAM = 1
    SOCK_DGRAM = 2
    SOL_SOCKET = 0xFFF
    SO_REUSEADDR = 4

    def __init__(self):
        self.sockets = []
        self.bind_error = False

    def socket(self, family, kind):
        assert family == 2
        return PvSock(self, kind)

    def listener(self):
        return [s for s in self.sockets if s.kind == 1][-1]

    def udp(self):
        return [s for s in self.sockets if s.kind == 2][-1]

    def connect(self, request):
        c = PvConn(request)
        self.listener().pending.append(c)
        return c


class PvPoll:
    def __init__(self):
        self.objs = {}

    def register(self, obj, mask):
        self.objs[id(obj)] = obj

    def unregister(self, obj):
        del self.objs[id(obj)]

    def ipoll(self, timeout):
        assert timeout == 0
        for obj in list(self.objs.values()):
            if obj.ready():
                yield (obj, 1)


class PvSelect:
    POLLIN = 1

    def __init__(self):
        self.polls = []

    def poll(self):
        p = PvPoll()
        self.polls.append(p)
        return p


class PvSerial:
    def __init__(self):
        self.inbox = bytearray()
        self.out = bytearray()
        self.refuse = False
        self.limit = 0
        self.writes = 0

    def any(self):
        return len(self.inbox)

    def read(self, n):
        data = bytes(self.inbox[:n])
        self.inbox = self.inbox[n:]
        return data

    def write(self, data):
        if self.refuse:
            return None  # a UART's write that timed out
        n = len(data) if not self.limit else min(self.limit, len(data))
        self.out += data[:n]
        self.writes += 1
        return n


def pv_cmd(cmd, data=b""):
    return pv.improv_frame(pv.IMPROV_TYPE_RPC, bytes((cmd, len(data))) + data)


def pv_wifi(ssid, password):
    s, p = ssid.encode(), password.encode()
    return pv_cmd(pv.IMPROV_CMD_WIFI, bytes((len(s),)) + s + bytes((len(p),)) + p)


def pv_packets(out):
    """(type, data) of each packet in out, each written "\\n" + packet + "\\n"."""
    pkts = []
    i = 0
    while True:
        i = out.find(b"\nIMPROV", i)
        if i < 0:
            return pkts
        f = out[i + 1:]
        n = f[8]
        assert sum(f[:9 + n]) & 0xFF == f[9 + n] and f[10 + n] == 0x0A
        pkts.append((f[7], bytes(f[9:9 + n])))
        i += 12 + n


def _pv_post(body):
    return (b"POST /save HTTP/1.1\r\nHost: 192.168.4.1\r\nContent-Type: application/"
            b"x-www-form-urlencoded\r\nContent-Length: %d\r\n\r\n" % len(body)) + body


class PvRig:
    """A manager on PvLink (count networks: Home; 0: none yet) and the handler over the fakes,
    on a fake clock; step() polls the manager, then the handler."""

    def __init__(self, count=1, store=False, kind="rp2", mgr=None, **kw):
        self.clock = Clock(1000)
        self.link = PvLink()
        self.mod = PvSockets()
        self.sel = PvSelect()
        self.serial = PvSerial()
        self.ap = PvCYW43() if kind == "rp2" else PvWLAN()
        self.sta = PvSta(self.ap, self.link)
        self.sta.scan_clock = self.clock
        self.backend = RamBackend() if store else None
        self.store = ws.Store(self.backend) if store else None
        self.events = []
        nets = [("Home", "homepass")] if count else None
        self.wifi = None
        if count:
            self.wifi = w.OWLink(self.link, networks=nets, now_ms=self.clock.now,
                                 ticks_diff=fake_ticks_diff, rand32=lambda: 0x80000000,
                                 **(mgr or {}))
            self.wifi.start()
        args = {"wifi": self.wifi, "networks": nets, "store": self.store, "ap": self.ap,
                "sta": self.sta, "platform": "esp32" if kind == "esp32" else None,
                "serial": self.serial, "now_ms": self.clock.now, "ticks_diff": fake_ticks_diff,
                "socket_mod": self.mod, "select_mod": self.sel, "chip": "TESTCHIP",
                "config": {"rand32": lambda: 0x80000000}}
        args.update(kw)
        self.prov = pv.Prov(self.link, **args)
        self.prov.set_event_cb(self.events.append)
        self.wait = None

    def step(self, ms=50):
        self.clock.add(ms)
        if self.prov.wifi is not None:
            self.prov.wifi.poll()
        self.wait = self.prov.poll()

    def run(self, ms):
        for _ in range(ms // 50):
            self.step()

    def ids(self):
        return [e.id for e in self.events]

    def state(self):
        return self.prov.status()["state"]

    def packets(self):
        return pv_packets(bytes(self.serial.out))

    def to_active(self):
        self.prov.start()
        self.run(300)
        assert self.state() == pv.ACTIVE

    def event(self, ev_id):
        found = [e for e in self.events if e.id == ev_id]
        return found[0] if found else None


def test_P23_bytes():
    nets = [("Alpha", -50, True), ("<b>&\"'", -60, False)]
    c = "Café & Co"
    q2 = bytearray(_PV_QUERY)
    q2[26] = 28
    got = {
        "setup_empty": pv.web_response(pv.PAGE_SETUP, _PV_AP),
        "setup_two": pv.web_response(pv.PAGE_SETUP, _PV_AP, nets=nets),
        "status_none": pv.web_response(pv.PAGE_STATUS, _PV_AP),
        "status_trying": pv.web_response(pv.PAGE_STATUS, _PV_AP, outcome=pv.OUT_TRYING, ssid=c),
        "status_saved": pv.web_response(pv.PAGE_STATUS, _PV_AP, outcome=pv.OUT_SAVED, ssid=c,
                                        sta_ip=(192, 168, 1, 50)),
        "status_unsaved": pv.web_response(pv.PAGE_STATUS, _PV_AP, outcome=pv.OUT_UNSAVED,
                                          ssid=c),
        "status_failed": pv.web_response(pv.PAGE_STATUS, _PV_AP, outcome=pv.OUT_FAILED, ssid=c,
                                         why="AUTH_FAILED"),
        "final": pv.web_response(pv.PAGE_FINAL, _PV_AP, ssid=c),
        "refused": pv.web_response(pv.PAGE_REFUSED, _PV_AP, why="no network name"),
        "to_status": pv.web_response(pv.PAGE_TO_STATUS, _PV_AP),
        "to_root": pv.web_response(pv.PAGE_TO_ROOT, _PV_AP),
        "portal": pv.web_response(pv.PAGE_PORTAL, _PV_AP),
        "portal_8080": pv.web_response(pv.PAGE_PORTAL, _PV_AP, 8080),
        "bad": pv.web_response(pv.PAGE_BAD, _PV_AP),
        "not_found": pv.web_response(pv.PAGE_NOT_FOUND, _PV_AP),
        "frame_state": pv.improv_frame(pv.IMPROV_TYPE_STATE, b"\x04"),
        "result_info": pv.improv_result(pv.IMPROV_CMD_INFO, ("OpenWiFiLink", "0.16.0",
                                                             "TESTCHIP", "OpenWiFiLink")),
        "result_url": pv.improv_result(pv.IMPROV_CMD_WIFI, ("http://x.local",)),
        "result_empty": pv.improv_result(pv.IMPROV_CMD_SCAN, ()),
        "dns_a": pv.web_dns(_PV_QUERY, _PV_AP),
        "dns_aaaa": pv.web_dns(bytes(q2), _PV_AP),
    }
    fields = [dict(key="mqtt", label="MQTT server", type=pv.FIELD_TEXT, max_len=63,
                   required=True, placeholder="mqtt.local"),
              dict(key="key", label="API key", type=pv.FIELD_PASSWORD, max_len=40,
                   required=True),
              dict(key="port", type=pv.FIELD_NUMBER, max_len=5, placeholder="1883"),
              dict(key="tls", label="Use TLS", type=pv.FIELD_CHECKBOX, max_len=1)]
    fields = pv._check_page(fields, None, None, None, None, None)
    values = ["mqtt.example.com", "s3cret", None, "1"]
    site = pv.WebSite(fields=fields, values=values, tok=305419896)
    saved = ["Home", "<b>Cafe</b>", "Office"]
    got["setup_full"] = pv.web_response(pv.PAGE_SETUP, _PV_AP, nets=nets, site=site,
                                        saved=saved, seq=7,
                                        flags=pv.F_BUTTONS | pv.F_FIELDS | pv.F_SAVE)
    got["setup_names"] = pv.web_response(pv.PAGE_SETUP, _PV_AP, nets=nets, site=site,
                                         saved=saved[:2], saved_more=250, seq=7)
    got["confirm_forget"] = pv.web_response(pv.PAGE_CONFIRM, _PV_AP, site=site,
                                            action=pv.ACT_FORGET, row=0, seq=7)
    got["confirm_clear"] = pv.web_response(pv.PAGE_CONFIRM, _PV_AP, site=site,
                                           action=pv.ACT_CLEAR, seq=7)
    got["settings"] = pv.web_response(pv.PAGE_STATUS, _PV_AP, site=site,
                                      outcome=pv.OUT_SETTINGS)
    got["refused_field"] = pv.web_response(pv.PAGE_REFUSED, _PV_AP, site=site,
                                           lead=pv.TEXT_NOT_SAVED, why_id=pv.TEXT_REQUIRED,
                                           field=2)
    custom = pv.WebSite(strings={"lang": "de", "none_found": "Keine Netze"},
                        title='Lamp "setup"', accent="#e11d48", accent_dark="rgb(251, 113, 133)",
                        logo_svg='<svg viewBox="0 0 1 1"><rect width="1" height="1"/></svg>',
                        fields=fields, values=values, tok=305419896)
    got["setup_custom"] = pv.web_response(pv.PAGE_SETUP, _PV_AP, site=custom)
    for name, n, crc in _PV_PINNED:
        assert len(got[name]) == n and ws.crc32(got[name]) == crc, name
    # Every response's Content-Length is its body's
    for name in ("setup_two", "status_saved", "bad", "portal_8080"):
        head, body = got[name].split(b"\r\n\r\n", 1)
        assert b"Content-Length: %d\r\n" % len(body) in head + b"\r\n", name


def _pv_req(method, path, body=b""):
    head = b"%s %s HTTP/1.1\r\nHost: 192.168.4.1\r\n" % (method, path)
    if method == b"POST":
        head += b"Content-Length: %d\r\n" % len(body)
    return head + b"\r\n" + body


_PV_FIELDS = [dict(key="mqtt", label="MQTT server", type=pv.FIELD_TEXT, max_len=20,
                   required=True),
              dict(key="key", label="API key", type=pv.FIELD_PASSWORD, max_len=20,
                   required=True),
              dict(key="port", label="Port", type=pv.FIELD_NUMBER, max_len=5),
              dict(key="tls", label="TLS", type=pv.FIELD_CHECKBOX, max_len=1)]


def test_P23_page():
    """The C V12 to V14 and V17, as the twin has them: fields, the saved networks, the looks and
    texts, one request buffer."""
    # Init's checks
    for bad in ([dict(key="Bad")], [dict(key="a"), dict(key="a")], [dict(key="a", max_len=64)],
                [dict(key="a", type=4)], [dict(key="a", type=pv.FIELD_CHECKBOX, required=True)],
                [dict(key="a", label="x" * 49)], [dict(key="k%d" % i) for i in range(7)]):
        assert _st_raises(ValueError, PvRig, fields=bad), bad
    for kw in ({"page_title": "x" * 49}, {"accent": "red;}"}, {"accent_dark": "x" * 25},
               {"accent": ""}, {"logo_svg": "<svg></sv>"}, {"logo_svg": "<svg><SCRIPT/></svg>"},
               {"strings": {"nope": "x"}}, {"strings": {"connect": "x" * 257}}):
        assert _st_raises(ValueError, PvRig, **kw), kw
    # Values stored before boot: read at init, prefilled, the password's required off
    store = _pv_store([("Home", "homepass")])
    assert store.edit(set_values=[("mqtt", "broker.local"), ("key", "oldkey")])[0] == "OK"
    r = _pv_rig_with(store, fields=_PV_FIELDS, ap_linger_ms=0)
    assert r.prov.value("mqtt") == "broker.local" and r.prov.value("port") is None
    r.run(200)
    r.to_active()
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    page = bytes(c.tx)
    assert (b'<label>MQTT server<input name="f0" type="text" maxlength="20" '
            b'value="broker.local" required autocomplete="off"></label>') in page
    assert (b'<label>API key<input name="f1" type="password" maxlength="20" '
            b'autocomplete="off"></label>') in page
    assert b"formnovalidate>Save settings" in page and b'value="forget"' in page
    assert b"oldkey" not in page
    # The refusals, no try
    checks = []

    def check(values):
        checks.append(list(values))
        return r.check_answer
    r.prov._check = check
    r.check_answer = None
    for body, want, answer in (
            (b"other=Cafe&password=cafepass1&f0=&f1=", b"MQTT server: required.", None),
            (b"other=Cafe&password=cafepass1&f0=a&f2=1x", b"Port: digits only.", None),
            (b"other=Cafe&password=cafepass1&f0=" + b"a" * 21, b"MQTT server: too long.", None),
            (b"other=Cafe&password=cafepass1&f0=%C0%80", b"MQTT server: not valid text.",
             None),
            (b"other=Cafe&password=cafepass1&f0=a", b"API key: no such host.",
             ("no such host", 1)),
            (b"other=Cafe&password=cafepass1&f0=a", b"Not tried: no such host.",
             ("no such host", None))):
        r.check_answer = answer
        c = r.mod.connect(_pv_post(body))
        r.run(200)
        assert want in bytes(c.tx), (body, bytes(c.tx)[-200:])
        assert pv.EVENT_TRYING not in r.ids()
    assert checks[-1][1] == "oldkey" and checks[-1][3] == "0"
    r.check_answer = None
    # A try with the fields: SAVED then VALUES; the empty password kept
    c = r.mod.connect(_pv_post(b"other=Cafe&password=cafepass1&f0=new.broker&f1=&f2=1883&f3=1"))
    r.run(2000)
    ids = r.ids()
    assert pv.EVENT_SAVED in ids and ids[ids.index(pv.EVENT_SAVED) + 1] == pv.EVENT_VALUES
    values = r.store.read_values()[1]
    assert values == [("key", "oldkey"), ("mqtt", "new.broker"), ("port", "1883"), ("tls", "1")]
    assert r.prov.value("mqtt") == "new.broker"
    # An Improv try after it: no VALUES
    r.run(31000)
    del r.events[:]
    r.to_active()
    r.serial.inbox += pv_wifi("Bar", "barpass12")
    r.run(2000)
    assert pv.EVENT_SAVED in r.ids() and pv.EVENT_VALUES not in r.ids()
    # Save settings: the status page, VALUES, LINGER 5 s, then the networks given back
    r.run(31000)
    del r.events[:]
    r.to_active()
    c = r.mod.connect(_pv_post(b"save=1&f0=x.local&f1=newkey&f2=&other="))
    r.run(100)
    assert b"Settings saved." in bytes(c.tx) and r.state() == pv.LINGER
    assert r.event(pv.EVENT_VALUES).result == pv.OK
    assert dict(r.store.read_values()[1]) == {"mqtt": "x.local", "key": "newkey", "port": "",
                                             "tls": "0"}
    r.run(4000)
    assert r.state() == pv.LINGER
    r.run(2000)
    assert r.state() == pv.OFF
    # The values unknown: the fields and Save settings hidden, a save refused, no event
    del r.events[:]
    r.to_active()
    r.prov._values_known = False
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    assert b'name="f0"' not in bytes(c.tx) and b"Save settings" not in bytes(c.tx)
    c = r.mod.connect(_pv_post(b"save=1&f0=y.local"))
    r.run(100)
    assert b"Not saved: the list changed." in bytes(c.tx) and pv.EVENT_VALUES not in r.ids()
    assert r.prov.value("mqtt") is None
    # A blank store: the values known and empty, the fields shown; the setup's list isn't from
    # the store, so no Save settings, and one sent anyway is refused with no event
    r = _pv_rig_with(ws.Store(RamBackend()), fields=_PV_FIELDS)
    r.run(200)
    r.to_active()
    assert r.prov._values_known
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    assert b'name="f0"' in bytes(c.tx) and b"Save settings" not in bytes(c.tx)
    del r.events[:]
    c = r.mod.connect(_pv_post(b"save=1&f0=y.local&f1=k"))
    r.run(100)
    assert b"Not saved: the list changed." in bytes(c.tx) and pv.EVENT_VALUES not in r.ids()
    assert r.store.reload() is None

    # The saved networks
    store = _pv_store([("Home", "homepass"), ("Office", "officepass"), ("Cafe", "cafepass1")])
    r = _pv_rig_with(store)
    r.run(200)
    r.to_active()
    tok, seq = r.prov._site.tok, r.prov._live_seq

    def net(action, i=None, s=None, t=None, confirm=False):
        body = b"action=%s&tok=%d" % (action, tok if t is None else t)
        if i is not None:
            body += b"&i=%d&seq=%d" % (i, s)
        if confirm:
            body += b"&confirm=1"
        return r.mod.connect(_pv_req(b"POST", b"/networks", body))
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    row = ('<li><form method="post" action="/networks"><span>Home</span><input type="hidden" '
           'name="i" value="0"><input type="hidden" name="seq" value="%d"><input type="hidden" '
           'name="tok" value="%d"><button name="action" value="down">Down</button><button '
           'name="action" value="forget">Forget</button></form></li>' % (seq, tok)).encode()
    assert row in bytes(c.tx)
    c = net(b"down", 0, seq)
    r.run(100)
    assert b"303 See Other" in bytes(c.tx)
    assert [n[0] for n in r.store.reload().networks] == ["Office", "Home", "Cafe"]
    assert r.event(pv.EVENT_NETWORKS).result == pv.OK
    r.run(200)
    assert not r.prov._mgr_unconfirmed
    # Stale, a bad token, malformed
    del r.events[:]
    c = net(b"up", 1, seq)
    r.run(100)
    assert b"Not saved: the list changed." in bytes(c.tx)
    assert r.event(pv.EVENT_NETWORKS).result == pv.ERR_STALE
    seq = r.prov._live_seq
    del r.events[:]
    c = net(b"up", 1, seq, t=tok + 1)
    r.run(100)
    assert b"the list changed" in bytes(c.tx) and pv.EVENT_NETWORKS not in r.ids()
    for body in (b"action=up&i=1&seq=0&tok=%d" % tok, b"action=up&i=256&seq=%d&tok=%d" % (seq, tok),
                 b"action=up&i=00000000001&seq=%d&tok=%d" % (seq, tok),
                 b"action=up&i=1&seq=%d&tok=%d&confirm=2" % (seq, tok),
                 b"action=sideways&i=1&seq=%d&tok=%d" % (seq, tok),
                 b"action=up&i=+1&seq=%d&tok=%d" % (seq, tok)):
        c = r.mod.connect(_pv_req(b"POST", b"/networks", body))
        r.run(100)
        assert b"the form was malformed" in bytes(c.tx), body
    c = r.mod.connect(_pv_req(b"POST", b"/networks", b"action=up&i=1&seq=%d&tok=+%d" % (seq, tok)))
    r.run(100)
    assert b"the list changed" in bytes(c.tx) and pv.EVENT_NETWORKS not in r.ids()
    # Busy: an action, another and a Connect in one poll
    a = net(b"up", 1, seq)
    b = net(b"down", 0, seq)
    c = r.mod.connect(_pv_post(b"other=Cafe&password=cafepass1"))
    r.prov._req_next = 0
    r.step()
    r.run(100)
    assert b"303 See Other" in bytes(a.tx)
    assert b"Not saved: busy, try again." in bytes(b.tx)
    assert b"Not tried: busy, try again." in bytes(c.tx) and r.state() == pv.ACTIVE
    r.run(200)
    # Forget one, the last with a confirmation, the erase; nothing to give back
    for i in (2, 1):
        c = net(b"forget", i, r.prov._live_seq)
        r.run(300)
    assert len(r.prov._prev) == 1
    seq = r.prov._live_seq
    c = net(b"forget", 0, seq)
    r.run(100)
    assert b"This erases every saved network" in bytes(c.tx) and len(r.prov._prev) == 1
    del r.events[:]
    c = net(b"forget", 0, seq, confirm=True)
    r.run(100)
    assert b"303 See Other" in bytes(c.tx) and r.store.reload() is None and r.prov._prev == []
    assert r.event(pv.EVENT_NETWORKS).result == pv.OK
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    assert b"Saved networks" not in bytes(c.tx)
    # A failed erase: the store failed, the list kept
    store = _pv_store([("Home", "homepass"), ("Office", "officepass")])
    r = _pv_rig_with(store)
    r.run(200)
    r.to_active()
    tok = r.prov._site.tok
    r.backend.fail_erase_from = r.backend.erases + 1
    c = net(b"clear", confirm=True)
    r.run(100)
    assert b"Not saved: the store failed." in bytes(c.tx) and len(r.prov._prev) == 2
    # The application saves behind the page: a stale sequence reloads it, the fresh list
    # shown; then erases it: the list kept, not from the store, no buttons, Forget all refused
    store = _pv_store([("Home", "homepass"), ("Office", "officepass"), ("Cafe", "cafepass1")])
    r = _pv_rig_with(store)
    r.run(200)
    r.to_active()
    tok, seq = r.prov._site.tok, r.prov._live_seq
    store.save([("Cafe", "cafepass1")])
    c = net(b"down", 0, seq)
    r.run(100)
    assert b"the list changed" in bytes(c.tx)
    assert [n[0] for n in r.prov._prev] == ["Cafe"] and r.prov._live_stored
    r.run(300)
    store.erase()
    c = net(b"forget", 0, r.prov._live_seq, confirm=True)
    r.run(100)
    assert b"the list changed" in bytes(c.tx)
    assert len(r.prov._prev) == 1 and not r.prov._live_stored
    r.run(300)
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    assert b"<span>Cafe</span>" in bytes(c.tx) and b'value="forget"' not in bytes(c.tx)
    del r.events[:]
    c = net(b"clear", confirm=True)
    r.run(100)
    assert b"the list changed" in bytes(c.tx) and pv.EVENT_NETWORKS not in r.ids()
    # The setup's list of 5: 4 names, "and 1 more", no buttons; POST refused, no event
    r = PvRig(count=0)
    r.prov = pv.Prov(r.link, wifi=w.OWLink(r.link, networks=[(n, None) for n in "ABCDE"],
                                            now_ms=r.clock.now, ticks_diff=fake_ticks_diff,
                                            rand32=lambda: 5),
                     networks=[(n, None) for n in "ABCDE"], ap=r.ap, sta=r.sta,
                     serial=r.serial, now_ms=r.clock.now, ticks_diff=fake_ticks_diff,
                     socket_mod=r.mod, select_mod=r.sel, chip="TESTCHIP")
    r.prov.set_event_cb(r.events.append)
    r.run(200)
    r.to_active()
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    assert b'<li class="m">and 1 more</li>' in bytes(c.tx) and b'value="forget"' not in bytes(c.tx)
    tok = r.prov._site.tok
    c = net(b"clear", confirm=True)
    r.run(100)
    assert b"the list changed" in bytes(c.tx) and pv.EVENT_NETWORKS not in r.ids()

    # The looks and texts
    r = PvRig(page_title="Lamp & co", accent="#e11d48", accent_dark="rgb(251, 113, 133)",
              logo_svg='<svg viewBox="0 0 1 1"></svg>',
              strings={"lang": "de", "connect": "Verbinden <jetzt>"})
    r.run(200)
    r.to_active()
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    page = bytes(c.tx)
    for want in (b'<html lang="de">', b"<title>Lamp &amp; co</title>", b"--a:#e11d48;",
                 b"--a:rgb(251, 113, 133);",
                 b'<div class="logo"><svg viewBox="0 0 1 1"></svg></div><h1>Lamp &amp; co</h1>',
                 b"<button>Verbinden &lt;jetzt&gt;</button>", b"Scan again"):
        assert want in page, want

    # One request buffer: two in one poll; an idle connection never holds it (closed at 10 s,
    # unanswered); a staller holds it 5 s, then the one behind it is served; a reset frees it
    r = PvRig()
    r.run(200)
    r.to_active()
    a = r.mod.connect(_pv_req(b"GET", b"/status"))
    b = r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.step()
    assert b"200 OK" in bytes(a.tx) and b"303 See Other" in bytes(b.tx)
    a = r.mod.connect(b"")
    r.step()
    b = r.mod.connect(_pv_req(b"GET", b"/status"))
    r.step()
    assert b"200 OK" in bytes(b.tx)
    r.run(9700)
    assert not a.tx and not a.closed
    r.run(300)
    assert a.closed and not a.tx
    a = r.mod.connect(b"")
    r.run(8000)
    b = r.mod.connect(b"GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\n")
    r.step()
    a.rx += _pv_req(b"GET", b"/status")
    r.run(4000)
    assert not a.tx
    r.run(1200)
    assert b"400 Bad Request" in bytes(b.tx) and b"200 OK" in bytes(a.tx)
    a = r.mod.connect(b"GET /sta")
    r.step()
    a.reset = True
    c = r.mod.connect(_pv_req(b"GET", b"/status"))
    r.step()
    r.step()
    assert b"200 OK" in bytes(c.tx)


def _pv_scan(ssid, rssi, open_=False, channel=1, bssid=None):
    """A scan() tuple: (ssid, bssid, channel, rssi, security, count)."""
    if bssid is None:
        bssid = bytes(6) if False else bytes((2, 0, 0)) + bytes(ssid[:3].ljust(3, b"-"))
    return (ssid, bssid, channel, rssi, 0 if open_ else 3, 1)


def _pv_scan_result(ssid, rssi, open_):
    body = b""
    for x in (ssid.encode(), pv.improv_rssi(rssi).encode(), b"NO" if open_ else b"YES"):
        body += bytes((len(x),)) + x
    return (pv.IMPROV_TYPE_RESULT, bytes((pv.IMPROV_CMD_SCAN, len(body))) + body)


def test_P23_apsta():
    """ap_with_sta: the access point kept while the station joins (CYW43's default), as the C
    ports that can; the ESP32's default the old path."""
    assert PvRig().prov._ap_with_sta and not PvRig(kind="esp32").prov._ap_with_sta
    # A page try: 303 to /status, the status page while trying, the access point never stopped
    r = PvRig(store=True)
    r.run(200)
    r.to_active()
    calls = len(r.ap.calls)
    r.link.slow.add("Cafe")
    c = r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
    r.step()
    assert b"303 See Other" in bytes(c.tx) and b"Location: /status" in bytes(c.tx)
    r.run(500)
    assert r.state() == pv.TRYING and r.ap.up
    c = r.mod.connect(_pv_req(b"GET", b"/status"))
    r.run(200)
    assert b"Joining" in bytes(c.tx)
    # The join: LINGER, 30 s when the access point moved (its channel unknown)
    r.link.slow.discard("Cafe")
    r.run(1000)
    assert r.event(pv.EVENT_SAVED) is not None and r.state() == pv.LINGER
    assert ("active", False) not in r.ap.calls[calls:] and r.sta.calls == []
    assert r.prov._linger_now == 30000
    c = r.mod.connect(_pv_req(b"GET", b"/status"))
    r.run(200)
    assert b"Connected to <b>Cafe</b>" in bytes(c.tx)
    r.run(28000)
    assert r.state() == pv.LINGER
    r.run(1500)
    assert r.state() == pv.OFF and r.ap.calls[-1] == ("active", False)
    assert r.sta.calls == ["deinit", ("active", True)]  # cyw43: the station reset once
    # Not moved (the access point on 6, the station on 6): ap_linger_ms; ap_linger_ms 0: LINGER
    # ends at the next poll
    for linger, want in ((15000, 15000), (0, 0)):
        r = PvRig(ap_channel=6, ap_linger_ms=linger)
        r.link.channel = 6
        r.run(200)
        r.to_active()
        r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
        r.run(300)
        assert r.prov._linger_now == want, (linger, r.prov._linger_now)
        r.step()
        assert (r.state() == pv.OFF) == (linger == 0)
    # A failed try: ACTIVE, the access point never stopped
    r = PvRig()
    r.link.bad.add("Cafe")
    r.run(200)
    r.to_active()
    calls = len(r.ap.calls)
    r.mod.connect(_pv_post(b"ssid=Cafe&password=wrongpass"))
    r.run(1000)
    assert r.event(pv.EVENT_FAILED) is not None and r.state() == pv.ACTIVE and r.ap.up
    assert ("active", False) not in r.ap.calls[calls:] and r.sta.calls == []
    # An Improv try keeps it up too; a start during its LINGER: the session ends (the station
    # reset), a new one begins
    r = PvRig()
    r.run(200)
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    assert r.state() == pv.LINGER and r.ap.up and r.sta.calls == []
    del r.events[:]
    r.prov.start()
    r.step()
    assert r.ids()[:2] == [pv.EVENT_STOPPED, pv.EVENT_STARTED]
    assert r.sta.calls == ["deinit", ("active", True)]
    r.run(300)
    assert r.state() == pv.ACTIVE and r.ap.up
    # A session ending during a try: a stop during a page try, timeout_ms during an Improv try:
    # the access point stopped once, the station reset once, ABANDONED then STOPPED, the
    # previous list given back
    for how in ("stop", "timeout"):
        r = PvRig(timeout_ms=30000) if how == "timeout" else PvRig()
        r.link.slow.add("Cafe")
        r.run(200)
        r.to_active()
        calls = len(r.ap.calls)
        del r.events[:]
        if how == "stop":
            r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
            r.run(300)
            assert r.state() == pv.TRYING
            r.prov.stop()
        else:
            r.run(25000)  # late in the session: its 30 s come before Improv's 28 s try limit
            r.serial.inbox += pv_wifi("Cafe", "cafepass1")
            r.run(300)
            assert r.state() == pv.TRYING
        r.run(5000)
        assert r.state() == pv.OFF, how
        assert r.ap.calls[calls:].count(("active", False)) == 1
        assert r.sta.calls == ["deinit", ("active", True)]
        ids = r.ids()
        f = r.event(pv.EVENT_FAILED)
        assert f.fail == pv.FAIL_ABANDONED and ids.index(pv.EVENT_FAILED) < ids.index(
            pv.EVENT_STOPPED)
        r.run(1000)
        assert r.wifi.status()["network_count"] == 1 and r.link.joined == "Home"
    # Improv off: nothing queued for it (the C's prov_out), so poll()'s wait isn't stuck at 0
    r = PvRig(improv=False)
    r.run(200)
    r.to_active()
    r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
    r.run(300)
    assert r.prov._out == [] and r.wait > 0
    # The ESP32 with ap_with_sta True: kept, no station reset at the end
    r = PvRig(kind="esp32", ap_with_sta=True)
    r.run(200)
    r.to_active()
    calls = len(r.ap.calls)
    r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
    r.run(300)
    assert r.state() == pv.LINGER and ("active", False) not in r.ap.calls[calls:]
    r.run(31000)
    assert r.state() == pv.OFF and r.ap.calls[-1] == ("active", False) and r.sta.calls == []


def test_P23_scan():
    """scan=True: MicroPython's blocking scan, with the C's rules (its port's buffer, the
    handler's copy, when it runs, Improv's 0x04); scan=False: none."""
    # scan False: never called
    r = PvRig()
    r.run(200)
    r.to_active()
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    r.run(500)
    assert r.sta.scans == 0 and r.prov.status()["scan_count"] == 0
    # The list: V05's inputs (each its own BSSID) through the port's buffer and the copy: 14
    readings = [_pv_scan(b"Alpha", -70), _pv_scan(b"", -40, bssid=b"hidden"),
                _pv_scan(b"Alpha", -50, True, bssid=b"Alph-2"), _pv_scan(b"<b>&\"'", -60)]
    readings += [_pv_scan(b"W%02d" % i, -80 - i, bssid=b"W-%04d" % i) for i in range(20)]
    readings += [_pv_scan(b"Mid", -70), _pv_scan(b"Late", -45)]
    got = pv._scan_list(readings, False)
    assert [n[0] for n in got] == (["Late", "Alpha", "<b>&\"'", "Mid"] +
                                   ["W%02d" % i for i in range(10)])
    assert got[1] == ("Alpha", -50, True, 1) and all(got[i - 1][1] >= got[i][1]
                                                     for i in range(1, len(got)))
    # More than 16 access points: 17 strong ones of one SSID keep the buffer; the weaker three
    # never listed. The same BSSID twice: the stronger reading kept
    mesh = [_pv_scan(b"Mesh", -40 - i % 3, bssid=b"M-%04d" % i) for i in range(17)]
    weak = [_pv_scan(b"Weak%d" % i, -80) for i in range(3)]
    assert [n[0] for n in pv._scan_list(mesh + weak, False)] == ["Mesh"]
    twice = [_pv_scan(b"One", -70, channel=3, bssid=b"same01"),
             _pv_scan(b"One", -60, channel=9, bssid=b"same01")]
    assert pv._scan_list(twice, False) == [("One", -60, False, 9)]
    # Ties in slot order; an SSID of NULs, bytes after a NUL; a non-UTF-8 SSID left out; hidden
    # ones on the ESP32 dropped before the buffer
    ties = [_pv_scan(b"B", -60), _pv_scan(b"A", -60), _pv_scan(b"C", -50)]
    assert [n[0] for n in pv._scan_list(ties, False)] == ["C", "B", "A"]
    odd = [_pv_scan(b"\x00\x00\x00", -30, bssid=b"nul-01"),
           _pv_scan(b"Cut\x00junk", -50, bssid=b"cut-01"),
           _pv_scan(b"\xff\xfe", -40, bssid=b"bad-01")]
    assert pv._scan_list(odd, False) == [("Cut", -50, False, 1)]
    hidden = [_pv_scan(b"", -30, bssid=b"hid-%02d" % i) for i in range(16)] + [
        _pv_scan(b"Seen", -70)]
    assert pv._scan_list(hidden, False) == [] and [n[0] for n in
                                                  pv._scan_list(hidden, True)] == ["Seen"]
    # The copy's own full branch (never reached from a scan): a stronger 17th replaces the
    # weakest
    nets = [["N%02d" % i, -60 - i, False, 1] for i in range(16)]
    pv._scan_add(nets, ["New", -50, False, 1])
    pv._scan_add(nets, ["Weaker", -99, False, 1])
    assert len(nets) == 16 and "New" in [n[0] for n in nets] and "N15" not in [n[0] for n in nets]
    assert "Weaker" not in [n[0] for n in nets]

    # In a session: the first scan before the access point, on the known network's channel
    r = PvRig(scan=True)
    r.sta.scan_results = [_pv_scan(b"Strong", -40, channel=3), _pv_scan(b"Home", -70, channel=11)]
    r.run(200)
    r.to_active()
    assert r.sta.scans == 1 and r.prov.status()["scan_count"] == 2
    assert r.ap.applied["channel"] == 11 and r.prov._ap_chan == 11
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    r.run(300)
    assert b'<option value="Strong">Strong' in bytes(c.tx) and b'<option value="Home">' in \
        bytes(c.tx)
    # A later /scan changes the list (Home now on 6); the join compares the channel it started
    # on: the station on 11, not moved
    r.sta.scan_results = [_pv_scan(b"Home", -60, channel=6)]
    c = r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.step()
    assert b"303 See Other" in bytes(c.tx) and r.sta.scans == 1  # at a later poll
    r.step()
    assert r.sta.scans == 2 and r.prov._nets == [("Home", -60, False, 6)]
    r.link.channel = 11
    r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
    r.run(300)
    assert r.state() == pv.LINGER and r.prov._linger_now == 15000
    # 0x04 in LINGER: the list as it is; the next session starts with an empty list
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    r.run(200)
    pk = r.packets()
    assert _pv_scan_result("Home", -60, False) in pk and (pv.IMPROV_TYPE_RESULT, b"\x04\x00") in pk
    r.run(16000)
    r.sta.scan_results = []
    r.prov.start()
    r.step()
    assert r.prov.status()["scan_count"] == 0
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)  # in STOPPING: the empty list's result
    r.step()
    r.step()
    assert (pv.IMPROV_TYPE_RESULT, b"\x04\x00") in r.packets()
    # The channel: the strongest when none is known; ap_channel set; an empty list: the default
    for results, kw, want in (([_pv_scan(b"Strong", -40, channel=3)], {}, 3),
                              ([_pv_scan(b"Strong", -40, channel=3)], {"ap_channel": 6}, 6),
                              ([], {}, None)):
        r = PvRig(scan=True, **kw)
        r.sta.scan_results = results
        r.run(200)
        r.to_active()
        assert r.ap.applied.get("channel") == want, (results, kw)

    # Improv 0x04 in ACTIVE: one scan, the list's frames then the empty result, one a poll
    r = PvRig(scan=True)
    r.sta.scan_results = [_pv_scan(b"Alpha", -50, True), _pv_scan(b"Beta", -60)]
    r.run(200)
    r.to_active()
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    r.step()
    r.step()
    assert r.sta.scans == 2
    r.run(300)
    pk = [p for p in r.packets() if p[0] == pv.IMPROV_TYPE_RESULT]
    assert pk == [_pv_scan_result("Alpha", -50, True), _pv_scan_result("Beta", -60, False),
                  (pv.IMPROV_TYPE_RESULT, b"\x04\x00")]
    # /scan and 0x04 together: one scan
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    r.run(300)
    assert r.sta.scans == 3
    # None while a setup page is sent (200 bytes a poll); then one
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    c.limit = 200
    r.step()
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.run(300)
    assert r.sta.scans == 3 and not c.closed
    r.run(1500)
    assert c.closed and r.sta.scans == 4
    # A scan raising (OSError, RuntimeError, MemoryError): the list kept, a waiting 0x04 answered;
    # a scan taking 10 s: its results left out
    for err in (OSError(5), RuntimeError("ESP_FAIL"), MemoryError()):
        r.sta.scan_raise = err
        r.sta.scan_results = [_pv_scan(b"Gamma", -40)]
        r.serial.out = bytearray()
        r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
        r.run(300)
        assert [n[0] for n in r.prov._nets] == ["Alpha", "Beta"], err
        assert _pv_scan_result("Alpha", -50, True) in r.packets()
    r.sta.scan_raise = None
    r.sta.scan_ms = 10000  # its results (Gamma) left out
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.run(200)
    assert [n[0] for n in r.prov._nets] == ["Alpha", "Beta"]
    r.sta.scan_results = [_pv_scan(b"Alpha", -50, True), _pv_scan(b"Beta", -60)]
    # A 6 s scan: a status page being sent in pieces is delivered whole, and a GET / routed
    # after the scan is served (the clock read again, the connections' moved on)
    r.sta.scan_ms = 6000
    st = r.mod.connect(_pv_req(b"GET", b"/status"))
    st.limit = 200
    r.step()
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.step()
    g = r.mod.connect(_pv_req(b"GET", b"/"))
    g.limit = 200
    r.step()  # the scan, then the GET routed
    r.run(2000)
    assert st.closed and b"</html>" in bytes(st.tx) and g.closed and b"</html>" in bytes(g.tx)
    r.sta.scan_ms = 0
    # A waiting 0x04 answered after 10 s from the list as it is while setup pages are sent
    # throughout (chained across the slots); the scan once no page is sent
    scans = r.sta.scans
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    c.limit = 1
    r.step()
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    for k in range(10):
        r.run(1000)
        if k % 4 == 3:
            c = r.mod.connect(_pv_req(b"GET", b"/"))
            c.limit = 1
    r.run(300)
    assert _pv_scan_result("Alpha", -50, True) in r.packets() and r.sta.scans == scans
    r.run(6000)
    assert r.sta.scans == scans + 1
    # A pending scan dropped by a try, with a waiting 0x04 answered
    c = r.mod.connect(_pv_req(b"GET", b"/"))
    c.limit = 1
    r.step()
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    r.step()
    assert r.prov._scan_want and r.prov._scan_waiting
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    assert not r.prov._scan_want and _pv_scan_result("Alpha", -50, True) in r.packets()
    # 0x04 during a try: the empty result; after a failed try the /scan waits for the stop
    r = PvRig(scan=True)
    r.sta.scan_results = [_pv_scan(b"Alpha", -50)]
    r.link.slow.add("Cafe")
    r.run(200)
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_SCAN)
    r.run(200)
    assert [p for p in r.packets() if p[0] == pv.IMPROV_TYPE_RESULT] == [
        (pv.IMPROV_TYPE_RESULT, b"\x04\x00")]
    scans = r.sta.scans
    r.link.slow.discard("Cafe")
    r.link.bad.add("Cafe")
    for _ in range(80):
        r.step()
        if r.state() == pv.ACTIVE:
            break  # the failure landed: the manager asked to stop, not yet stopped
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    for _ in range(5):
        r.clock.add(50)
        r.prov.poll()  # the manager not polled: it never reads stopped
    assert r.state() == pv.ACTIVE and r.prov._scan_want and r.sta.scans == scans
    r.run(1000)
    assert r.sta.scans == scans + 1
    # The ESP32: an empty result counts as failed (the list kept)
    r = PvRig(kind="esp32", scan=True)
    r.sta.scan_results = [_pv_scan(b"Alpha", -50)]
    r.run(200)
    r.to_active()
    r.sta.scan_results = []
    r.mod.connect(_pv_req(b"GET", b"/scan"))
    r.run(200)
    assert [n[0] for n in r.prov._nets] == ["Alpha"]


def test_P23_chan():
    """The kept channel (the station's at its last connection), before the scan's rule, as the
    C's V04c: where the access point stays up while the station joins."""
    home6 = [_pv_scan(b"Home", -60, channel=6)]
    # Connected on 4: the access point at once on 4 (no wait for the scan) though the scan says 6
    r = PvRig(scan=True)
    r.sta.scan_results = home6
    r.link.channel = 4
    r.run(200)
    assert r.wifi.state() == w.CONNECTED
    r.prov.start()
    for _ in range(20):
        r.step()
        if r.state() == pv.ACTIVE:
            break
    assert r.ap.up  # in the poll that reached ACTIVE: no wait for the scan
    assert r.ap.applied["channel"] == 4 and r.prov._conn_chan == 4
    # In BACKOFF after a connection on 4: on 4
    r = PvRig(scan=True)
    r.sta.scan_results = home6
    r.link.channel = 4
    r.run(200)
    r.link.bad.add("Home")
    r.link.dropped = True
    for _ in range(600):
        r.step()
        if r.wifi.state() == w.BACKOFF:
            break
    assert r.wifi.state() == w.BACKOFF
    r.to_active()
    r.run(300)
    assert r.ap.applied["channel"] == 4
    # Never connected, no manager, a channel outside 1 to 14: the scan's rule
    r = PvRig(scan=True)
    r.sta.scan_results = home6
    r.link.channel = 4
    r.link.bad.add("Home")
    r.run(200)
    r.to_active()
    r.run(300)
    assert r.ap.applied["channel"] == 6
    r = PvRig(count=0, scan=True)
    r.sta.scan_results = [_pv_scan(b"Alpha", -60, channel=9)]
    r.run(200)
    r.to_active()
    r.run(300)
    assert r.ap.applied["channel"] == 9
    r = PvRig(scan=True)
    r.sta.scan_results = home6
    r.link.channel = 15
    r.run(200)
    r.to_active()
    r.run(300)
    assert r.ap.applied["channel"] == 6 and r.prov._conn_chan == 0
    # A roam moved it: connected on 6, then on 4 while still CONNECTED: the start reads 4
    r = PvRig(scan=True)
    r.sta.scan_results = home6
    r.link.channel = 6
    r.run(200)
    r.link.channel = 4
    r.to_active()
    assert r.ap.applied["channel"] == 4
    # A later connection whose info gives no channel: nothing kept, the scan's rule
    r = PvRig(scan=True)
    r.sta.scan_results = home6
    r.link.channel = 4
    r.run(200)
    r.link.channel = None
    r.link.dropped = True
    r.run(200)
    r.link.dropped = False
    for _ in range(600):
        r.step()
        if r.wifi.state() == w.CONNECTED:
            break
    assert r.wifi.state() == w.CONNECTED and r.prov._conn_chan == 0
    r.to_active()
    r.run(300)
    assert r.ap.applied["channel"] == 6
    # A start during the LINGER after a join on 4: the station's reset (its info then has no
    # channel) doesn't clear it: the new session's access point on 4
    r = PvRig(scan=True)
    r.sta.scan_results = [_pv_scan(b"Alpha", -50, channel=6)]
    r.run(200)
    r.to_active()
    r.run(300)
    assert r.ap.applied["channel"] == 6
    r.link.channel = 4
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    assert r.state() == pv.LINGER
    r.prov.start()
    r.step()
    assert r.sta.calls == ["deinit", ("active", True)] and r.link.joined is None
    r.run(300)
    assert r.state() == pv.ACTIVE and r.ap.applied["channel"] == 4
    # A start during Save settings' LINGER (the manager stopped): on the kept 4, not the scan's 6
    store = _pv_store([("Home", "homepass")])
    assert store.edit(set_values=[("mqtt", "a.local")])[0] == "OK"
    r = _pv_rig_with(store, fields=_PV_FIELDS, scan=True)
    r.sta.scan_results = home6
    r.link.channel = 4
    r.run(200)
    r.to_active()
    assert r.ap.applied["channel"] == 4
    c = r.mod.connect(_pv_post(b"save=1&f0=b.local&f1=k1&f2=&other="))
    r.run(100)
    assert b"Settings saved." in bytes(c.tx) and r.state() == pv.LINGER
    r.prov.start()
    r.run(300)
    assert r.state() == pv.ACTIVE and r.ap.applied["channel"] == 4
    # The ESP32 (its access point stopped for each try): info() never read for it
    r = PvRig(kind="esp32", scan=True)
    r.link.channel = 4
    r.run(200)
    r.to_active()
    assert r.link.info_calls == 0 and r.prov._conn_chan == 0


def _pv_store(networks):
    b = RamBackend()
    s = ws.Store(b)
    s.save(networks)
    return s


def _pv_rig_with(store, **kw):
    """PvRig over an existing store (its backend kept as r.backend)."""
    r = PvRig(store=False, **kw)
    r.backend = store._backend
    r.store = store
    r.prov = pv.Prov(r.link, wifi=r.wifi, networks=[("Home", "homepass")], store=store,
                     ap=r.ap, sta=r.sta, serial=r.serial, now_ms=r.clock.now,
                     ticks_diff=fake_ticks_diff, socket_mod=r.mod, select_mod=r.sel,
                     chip="TESTCHIP", config={"rand32": lambda: 0x80000000}, **kw)
    r.prov.set_event_cb(r.events.append)
    return r


def test_P23_trace():
    # trace= (the C's OWLINK_DEBUG_PROV_TRACE): the same lines as the C, one per event
    lines = []
    r = PvRig(trace=lines.append, ap_with_sta=False)  # the final page's line
    r.run(200)
    r.to_active()
    c = r.mod.connect(b"GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n")
    r.step()
    c = r.mod.connect(b"GET /favicon.ico HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n")
    r.step()
    c = r.mod.connect(b"GET /generate_204 HTTP/1.1\r\nHost: example.com\r\n\r\n")
    r.step()
    c = r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
    r.step()
    web = [re.sub(r"^PROV web \d+:", "PROV web n:", line) for line in lines]
    assert "PROV state: STOPPING -> ACTIVE" in lines
    assert "PROV web n: GET / host=192.168.4.1 -> setup" in web
    assert "PROV web n: GET /favicon.ico host=192.168.4.1 -> 404" in web
    assert "PROV web n: GET /generate_204 host=example.com -> 302 portal" in web
    assert "PROV web n: POST /save host=192.168.4.1 -> final" in web
    assert "PROV state: ACTIVE -> TRYING" in lines
    # Improv's commands; no trace function: nothing traced, the same outcome
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_INFO)
    r.run(200)
    assert "PROV improv: command 0x03" in lines
    quiet = PvRig()
    quiet.run(200)
    quiet.to_active()
    assert quiet.state() == pv.ACTIVE


def test_P23_helpers():
    # The defaults, as the C's: a 15 s linger, a 30 s try, a 50 ms poll
    r = PvRig()
    assert (r.prov._linger_ms, r.prov._try_timeout_ms, r.prov._period) == (15000, 30000, 50)
    # The parser: log text around a packet, a bad checksum, 0x0A, 0x0D and 0x03 inside
    p = pv.ImprovParser()
    for b in b"I (123) wifi: IMPRO\n":
        assert p.feed(b) == pv.IN_MORE
    pkt = pv_cmd(pv.IMPROV_CMD_INFO)[1:-1]
    outcomes = [p.feed(b) for b in pkt]
    assert outcomes[-1] == pv.IN_PACKET and p.rpc() == (pv.IMPROV_CMD_INFO, b"")
    bad = bytearray(pkt)
    bad[-1] ^= 0x55
    assert [p.feed(b) for b in bad][-1] == pv.IN_BAD
    data = bytes((10,)) + b"a\nb\r\x03cdefg" + bytes((0,))
    pkt = pv_cmd(pv.IMPROV_CMD_WIFI, data)[1:-1]
    assert [p.feed(b) for b in pkt][-1] == pv.IN_PACKET
    cmd, got = p.rpc()
    assert cmd == pv.IMPROV_CMD_WIFI and pv.improv_wifi(got) == (b"a\nb\r\x03cdefg", b"")
    assert pv.improv_wifi(bytes((12,)) + data[1:]) is None
    assert pv.improv_wifi(bytes((10,)) + b"ab\x00defghij" + bytes((0,))) is None
    assert [pv.improv_rssi(v) for v in (-9, -50, -100, 5)] == ["-09", "-50", "-100", "005"]
    # The form
    assert pv.web_form(b"ssid=My+Net%21&password=p%26w&other=1") == (pv.FORM_OK, b"My Net!",
                                                                       b"p&w")
    assert pv.web_form(b"ssid=bad%2&password=x")[0] == pv.FORM_BAD
    assert pv.web_form(b"ssid=a%00b")[0] == pv.FORM_BAD
    assert pv.web_form(b"ssid=" + b"a" * 33)[0] == pv.FORM_LONG
    assert pv.web_form(b"password=x")[0] == pv.FORM_NO_SSID
    # "other": the typed network, used only when no listed one is chosen (as the C)
    for body, outcome, ssid in (
            (b"ssid=&other=Hidden+Net&password=pw", pv.FORM_OK, b"Hidden Net"),
            (b"other=Typed&password=pw", pv.FORM_OK, b"Typed"),
            (b"ssid=Alpha&other=Typed", pv.FORM_OK, b"Alpha"),
            (b"ssid=Alpha&other=%zz", pv.FORM_OK, b"Alpha"),
            (b"ssid=Alpha&other=" + b"a" * 33, pv.FORM_OK, b"Alpha"),
            (b"ssid=&other=%zz", pv.FORM_BAD, None),
            (b"ssid=&other=" + b"a" * 33, pv.FORM_LONG, None),
            (b"ssid=&other=&password=pw", pv.FORM_NO_SSID, None)):
        got = pv.web_form(body)
        assert got[0] == outcome and (ssid is None or got[1] == ssid), body
    assert pv.html_escape("<b>&\"'") == "&lt;b&gt;&amp;&quot;&#39;"
    # The request parser: streamed, a long header that isn't kept, Host with a port
    r = pv.WebRequest()
    req = (b"GET /status?x=1 HTTP/1.1\r\nCookie: " + b"0" * 200 +
           b"\r\nhOsT:  10.0.0.1:8080 \r\n\r\n")
    assert r.feed(req[:10])[0] == pv.REQ_MORE
    assert r.feed(req[10:])[0] == pv.REQ_DONE
    assert r.path == b"/status?x=1" and r.has_host and r.host == b"10.0.0.1:8080"
    assert r.method == pv.WEB_GET
    r = pv.WebRequest()
    assert r.feed(b"GET /" + b"b" * 300 + b" HTTP/1.1\r\n\r\n")[0] == pv.REQ_BAD
    # A body of 600 bytes is kept (512 + 192 a field); one over the buffer is read to its end,
    # not kept, and marked
    r = pv.WebRequest()
    assert r.feed(_pv_post(b"a" * 600))[0] == pv.REQ_DONE and len(r.body) == 600
    r = pv.WebRequest()
    assert r.feed(_pv_post(b"a" * (pv.BODY_MAX + 1)))[0] == pv.REQ_DONE
    assert r.body_long and not r.body
    # DNS: a response, a short packet
    q = bytearray(_PV_QUERY)
    q[2] = 0x81
    assert pv.web_dns(bytes(q), _PV_AP) is None and pv.web_dns(_PV_QUERY[:11], _PV_AP) is None


def test_P23_sessions():
    # A session on the cyw43 path: STARTED, the manager stopped, the access point (config then
    # active, open: no key, channel 0: none), the sockets on its address
    r = PvRig()
    r.run(200)
    assert r.wifi.state() == w.CONNECTED
    assert r.wait == 250
    r.prov.start()
    r.step()
    assert r.ids() == [pv.EVENT_STARTED] and r.events[0].reason == pv.REASON_APP
    assert r.state() == pv.STOPPING and r.ap.calls == []
    r.run(300)
    assert r.state() == pv.ACTIVE and r.wifi.state() == w.IDLE
    assert r.ap.calls == [("config", {"ssid": "OpenWiFiLink-ABCD", "security": 0}),
                          ("active", True)]
    assert r.ap.applied["ssid"] == "OpenWiFiLink-ABCD"
    lst, udp = r.mod.listener(), r.mod.udp()
    assert lst.bound == ("192.168.4.1", 80) and lst.backlog == 3 and not lst.blocking
    assert (r.mod.SOL_SOCKET, r.mod.SO_REUSEADDR, 1) in lst.opts
    assert udp.bound == ("192.168.4.1", 53)
    # Stop: the sockets closed, the access point stopped, the station reset, the networks back
    r.prov.stop()
    r.run(400)
    assert r.state() == pv.OFF and r.ids()[-1] == pv.EVENT_STOPPED
    assert r.events[-1].result == pv.OK
    assert lst.closed and udp.closed and r.ap.calls[-1] == ("active", False)
    assert r.sta.calls == ["deinit", ("active", True)]
    assert r.wifi.state() == w.CONNECTED and r.link.joined == "Home"
    # timeout_ms
    r = PvRig(timeout_ms=30000)
    r.run(200)
    r.to_active()
    r.run(29000)
    assert r.state() == pv.ACTIVE
    r.run(1500)
    assert r.state() == pv.OFF and r.ids()[-1] == pv.EVENT_STOPPED
    # can't connect: a session after cant_connect_ms, with the password (WPA2 on cyw43)
    r = PvRig(cant_connect_ms=10000, timeout_ms=30000, ap_password="setup-1234")
    r.link.bad.add("Home")
    r.run(9500)
    assert r.state() == pv.OFF
    r.run(1500)
    assert r.events[0].reason == pv.REASON_CANT_CONNECT
    r.run(300)
    assert r.ap.applied == {"ssid": "OpenWiFiLink-ABCD", "key": "setup-1234",
                            "security": 0x00400004}
    # A start kept during an Improv try outside a session, then carried out (a start in
    # LINGER: test_P23_apsta)
    r = PvRig()
    r.link.slow.add("Cafe")
    r.run(200)
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    assert r.state() == pv.TRYING and r.prov.status()["reason"] == pv.REASON_NONE
    r.prov.start()
    r.run(200)
    assert r.state() == pv.TRYING
    r.link.slow.clear()
    r.run(300)
    assert pv.EVENT_SAVED not in r.ids() and r.event(pv.EVENT_CONNECTED) is not None
    assert r.ids()[-1] == pv.EVENT_STARTED


def test_P23_tries():
    # Improv in a session: the access point stops for the try (the station reset), the
    # candidate joins and is saved first with the stored network and configuration
    r = PvRig(store=True, url="http://x.local", ap_with_sta=False)
    r.store.save([("Home", "homepass")], {"cooldown_ms": 45000})
    r.run(200)
    r.to_active()
    r.serial.out = bytearray()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(600)
    assert r.ap.calls[-1] == ("active", False) and r.sta.calls == ["deinit", ("active", True)]
    saved = r.event(pv.EVENT_SAVED)
    assert saved is not None and saved.ssid == "Cafe" and saved.saved
    assert r.ids()[-1] == pv.EVENT_STOPPED and r.state() == pv.OFF  # no access point: ended
    assert r.event(pv.EVENT_FAILED) is None  # its own end, not an abandoned try
    d = r.store.reload()
    assert [n[0] for n in d.networks] == ["Cafe", "Home"] and d.config["cooldown_ms"] == 45000
    assert r.wifi.state() == w.CONNECTED and r.link.joined == "Cafe"
    pk = r.packets()
    assert (pv.IMPROV_TYPE_STATE, b"\x03") in pk and (pv.IMPROV_TYPE_STATE, b"\x04") in pk
    assert (pv.IMPROV_TYPE_RESULT, b"\x01\x0f\x0ehttp://x.local") in pk
    # The deferred switch: once the manager leaves CONNECTED, the saved list
    r.link.dropped = True
    r.run(3000)
    assert r.wifi.status()["network_count"] == 2
    # A failure in a session: FAILED (JOIN, AUTH_FAILED, 7), ACTIVE again, the access point
    # started again with its settings (the station's reset had cleared cyw43's)
    r = PvRig(ap_password="setup-1234", ap_with_sta=False)
    r.link.bad.add("Cafe")
    r.run(200)
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "wrongpass")
    r.run(600)
    f = r.event(pv.EVENT_FAILED)
    assert f.fail == pv.FAIL_JOIN and f.join_reason == w.AUTH_FAILED and f.raw == 7
    assert r.state() == pv.ACTIVE and r.wifi.state() == w.IDLE
    assert r.ap.up and r.ap.applied["key"] == "setup-1234" and r.ap.applied["ssid"]
    assert (pv.IMPROV_TYPE_ERROR, b"\x03") in r.packets()
    r.prov.stop()
    r.run(500)
    assert r.wifi.state() == w.CONNECTED and r.link.joined == "Home"
    r.to_active()
    assert r.ap.applied["key"] == "setup-1234"  # the next session's too
    # The page: GET /, the form, the final page, the access point down 1500 ms after it
    r = PvRig(store=True, ap_with_sta=False)
    r.run(200)
    r.to_active()
    c = r.mod.connect(b"GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n")
    r.step()
    r.step()  # about 3 KB, 2 KB a poll
    # The setup's network, listed by name (nothing stored yet, so no buttons)
    assert bytes(c.tx) == pv.web_response(pv.PAGE_SETUP, saved=["Home"]) and c.closed
    c = r.mod.connect(b"GET /generate_204 HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n")
    r.step()
    assert bytes(c.tx) == pv.web_response(pv.PAGE_PORTAL, _PV_AP)
    stops = r.ap.calls.count(("active", False))
    c = r.mod.connect(_pv_post(b"ssid=Cafe&password=cafepass1"))
    r.step()
    r.step()
    assert b"This setup network goes away" in bytes(c.tx) and c.closed
    assert r.state() == pv.TRYING and r.link.joined is None
    r.run(1350)
    assert r.ap.calls.count(("active", False)) == stops
    r.run(300)
    assert r.ap.calls.count(("active", False)) == stops + 1
    r.run(500)
    assert r.event(pv.EVENT_SAVED) is not None and r.link.joined == "Cafe"
    # The form refused: why, on the page
    r = PvRig()
    r.run(200)
    r.to_active()
    c = r.mod.connect(_pv_post(b"ssid=bad%2&password=x"))
    r.step()
    r.step()
    assert b"malformed" in bytes(c.tx)
    # A typed network (no listed one chosen) tried like a listed one
    r = PvRig()
    r.run(200)
    r.to_active()
    c = r.mod.connect(_pv_post(b"ssid=&other=Cafe&password=cafepass1"))
    r.step()
    assert r.state() == pv.TRYING and r.prov.status()["ssid"] == "Cafe"
    # DNS through the UDP socket
    r.mod.udp().queue.append((_PV_QUERY, ("192.168.4.16", 5353)))
    r.step()
    assert r.mod.udp().sent == [(pv.web_dns(_PV_QUERY, _PV_AP), ("192.168.4.16", 5353))]
    # A timeout, and outside a session the networks given back
    r = PvRig()
    r.link.bad.add("Bar")
    r.run(200)
    r.serial.inbox += pv_wifi("Bar", "barpass12")
    r.run(600)
    assert r.event(pv.EVENT_FAILED).fail == pv.FAIL_JOIN and r.state() == pv.OFF
    r.run(1000)
    assert r.link.joined == "Home"
    r = PvRig(timeout_ms=60000, mgr={"join_timeout_ms": 60000})
    r.link.slow.add("Cafe")
    r.run(200)
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(27800)
    assert r.state() == pv.TRYING
    r.run(400)
    assert r.event(pv.EVENT_FAILED).fail == pv.FAIL_TIMEOUT  # Improv's: 28 s


def test_P23_no_manager():
    # wifi None: the OWLink built at the first try, with the clock, ready() once
    readies = []
    r = PvRig(count=0, store=True, ready=readies.append)
    assert r.prov.wifi is None
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(600)
    assert readies == [r.prov.wifi] and r.prov.wifi is not None
    assert r.prov.wifi._now == r.clock.now
    assert r.event(pv.EVENT_SAVED) is not None and r.prov.wifi.state() == w.CONNECTED
    assert [n[0] for n in r.store.reload().networks] == ["Cafe"]
    # A configuration the manager refuses: REFUSED with ERR_CONFIG
    r = PvRig(count=0, config={"poll_period_ms": 0})
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    f = r.event(pv.EVENT_FAILED)
    assert f.fail == pv.FAIL_REFUSED and f.result == pv.ERR_CONFIG and r.prov.wifi is None


def test_P23_platforms():
    # The ESP32 path: active(True), then config(), WPA2 as 3, the channel; no station reset
    r = PvRig(kind="esp32", ap_password="setup-1234", ap_channel=6)
    r.run(200)
    r.to_active()
    assert r.ap.calls == [("active", True), ("config", {"ssid": "OpenWiFiLink-ABCD",
                                                        "key": "setup-1234", "security": 3,
                                                        "channel": 6})]
    r.prov.stop()
    r.run(300)
    assert r.ap.calls[-1] == ("active", False) and r.sta.calls == []
    r = PvRig(kind="esp32")
    r.run(200)
    r.to_active()
    assert r.ap.applied == {"ssid": "OpenWiFiLink-ABCD", "security": 0}
    # cyw43 without the station reset: the same order and values
    r = PvRig(reset_sta_after_ap=False, ap_password="setup-1234")
    r.run(200)
    r.to_active()
    assert r.ap.calls[0] == ("config", {"ssid": "OpenWiFiLink-ABCD", "key": "setup-1234",
                                        "security": 0x00400004})
    r.prov.stop()
    r.run(300)
    assert r.sta.calls == []
    # active() reading False after active(True) (MicroPython 1.24): started all the same, and
    # the station reset after the stop
    r = PvRig()
    r.ap.reads_false = True
    r.run(200)
    r.to_active()
    r.prov.stop()
    r.run(300)
    assert r.sta.calls == ["deinit", ("active", True)]
    # The sockets refused: the access point undone in the same poll (the station reset too),
    # retried for 5 s, then the session ends with ERR_PLATFORM
    r = PvRig()
    r.mod.bind_error = True
    r.ap.reads_false = True
    r.run(200)
    r.prov.start()
    r.run(300)
    assert r.ap.calls[:3] == [("config", {"ssid": "OpenWiFiLink-ABCD", "security": 0}),
                              ("active", True), ("active", False)]
    assert r.sta.calls[:2] == ["deinit", ("active", True)]
    r.run(5000)
    assert r.state() == pv.OFF and r.events[-1].result == pv.ERR_PLATFORM
    # An Improv try in a session: the access point stopped for it, the station reset
    r = PvRig(ap_with_sta=False)
    r.link.slow.add("Cafe")
    r.run(200)
    r.to_active()
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(200)
    assert r.state() == pv.TRYING and not r.ap.up and r.sta.calls == ["deinit", ("active", True)]
    # A driver of another kind: ValueError
    for ap, plat in ((PvSta(None), None), (PvWLAN(), "rp2")):
        try:
            PvRig(ap=ap, platform=plat)
            assert False, "accepted"
        except ValueError:
            pass


def test_P23_improv():
    # Device info, an unknown command, a bad checksum; one packet a poll
    r = PvRig()
    r.run(200)
    r.serial.out = bytearray()
    bad = bytearray(pv_cmd(pv.IMPROV_CMD_STATE))
    bad[-2] ^= 1
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_INFO) + b"noise\r\n" + pv_cmd(0x42) + bytes(bad)
    for _ in range(10):
        writes = r.serial.writes
        r.step()
        assert r.serial.writes - writes <= 1
    assert r.packets() == [(2, b"\x00"), (4, b"\x03\x2a\x0cOpenWiFiLink\x060.16.0\x08TESTCHIP"
                                                  b"\x0cOpenWiFiLink"),
                           (2, b"\x00"), (2, b"\x02"), (2, b"\x01")]
    # 0x02 when provisioned: the state and the result; 0x04: the empty result (no list)
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_STATE) + pv_cmd(pv.IMPROV_CMD_SCAN)
    r.run(400)
    assert r.packets() == [(2, b"\x00"), (1, b"\x04"), (4, b"\x02\x00"), (2, b"\x00"),
                           (4, b"\x04\x00")]
    # Partial writes: the rest at the next polls, in order
    r.serial.out = bytearray()
    r.serial.limit = 5
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_INFO)
    r.run(1000)
    assert r.packets()[1][1].startswith(b"\x03\x2a")
    r.serial.limit = 0
    # Refused for 2 s: the reply dropped, the next command answered
    r.serial.out = bytearray()
    r.serial.refuse = True
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_INFO)
    r.step()
    assert r.wait == 50  # poll_period_ms while a refused packet waits
    r.run(2500)
    r.serial.refuse = False
    r.run(300)
    assert r.packets() == []
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_STATE)
    r.run(300)
    assert r.packets()[:2] == [(2, b"\x00"), (1, b"\x04")]
    # Busy during a try (0xFF); a NUL refused (0x01); fed through improv_input()
    r = PvRig(serial=PvSerial())
    r.link.slow.add("Cafe")
    r.run(200)
    r.prov.improv_input(pv_wifi("Cafe", "cafepass1"))
    r.run(200)
    r.prov.improv_input(pv_wifi("Bar", "barpass12"))
    r.prov.improv_input(pv_cmd(pv.IMPROV_CMD_WIFI, b"\x02a\x00\x00"))
    r.run(600)
    pk = pv_packets(bytes(r.prov._serial.out))
    assert (2, b"\xff") in pk and (2, b"\x01") in pk
    # improv off: nothing read or written
    r = PvRig(improv=False)
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_INFO)
    r.run(300)
    assert r.serial.out == bytearray() and len(r.serial.inbox) > 0 and r.wait == 1000


class _PvStdin:
    def __init__(self):
        self.data = bytearray()
        self.buffer = self

    def read(self, n):
        out = bytes(self.data[:n])
        self.data = self.data[n:]
        return out

    def ready(self):
        return bool(self.data)


class _PvStdout:
    def __init__(self):
        self.out = bytearray()
        self.buffer = self

    def write(self, data):
        self.out += data
        return len(data)


def test_P23_stdin_and_ctrl_c():
    # stdin and stdout by default: Ctrl-C off while Improv is on, back at close()
    calls = []
    stdin, stdout = _PvStdin(), _PvStdout()
    saved = sys.stdin, sys.stdout
    try:
        sys.stdin, sys.stdout = stdin, stdout
    except (AttributeError, TypeError):
        return  # MicroPython's sys can't be replaced: the stubs stay CPython's
    try:
        r = PvRig(serial=None, kbd_intr=calls.append)
        assert calls == [-1]
        stdin.data += pv_cmd(pv.IMPROV_CMD_INFO)
        r.run(200)
        r.prov.close()
    finally:
        sys.stdin, sys.stdout = saved
    assert calls == [-1, 3]
    assert pv_packets(bytes(stdout.out))[1][0] == pv.IMPROV_TYPE_RESULT


def test_P23_config():
    def refused(**kw):
        try:
            PvRig(**kw)
        except ValueError:
            return True
        return False

    assert refused(cant_connect_ms=10000)                   # without timeout_ms
    assert refused(cant_connect_ms=10000, timeout_ms=30000)  # without ap_password
    assert not refused(cant_connect_ms=10000, timeout_ms=30000, ap_password="setup-1234")
    assert not refused(cant_connect_ms=10000, timeout_ms=30000, web=False)
    assert refused(ap_password="short") and refused(ap_password="x" * 64)
    assert not refused(ap_password="x" * 63)
    assert refused(ap_ssid="") and refused(ap_ssid="x" * 33) and not refused(ap_ssid="x" * 32)
    assert refused(ap_channel=14) and not refused(ap_channel=13)
    assert refused(url="1234567") and not refused(url="123456") and not refused(url="12345678")
    assert refused(url="x" * 129) and refused(device_name="x" * 49)
    assert refused(chip="AB", firmware_name="C", firmware_version="", device_name="D")
    assert not refused(chip="AB", firmware_name="C", firmware_version="", device_name="")
    assert refused(poll_period_ms=9) and not refused(poll_period_ms=10)
    assert refused(poll_period_ms=1001) and refused(try_timeout_ms=4999)
    assert refused(try_timeout_ms=300001) and refused(ap_linger_ms=60001)
    assert refused(timeout_ms=29999) and refused(timeout_ms=86400001)
    assert refused(web=False, improv=False)
    assert refused(count=0, wifi=object())  # a manager without its networks
    # The chip: os.uname().machine cut to 48 bytes, else "unknown"

    class _Uname:
        machine = "m" * 60

    class _Os:
        @staticmethod
        def uname():
            return _Uname()

    saved = pv.os
    try:
        pv.os = object()
        assert pv._default_chip() == "unknown"
        pv.os = _Os
        assert pv._default_chip() == "m" * 48
    finally:
        pv.os = saved


def test_P23_store_reload():
    b = RamBackend()
    s = ws.Store(b)
    assert s.reload() is None and s.current == -1
    s.save([("a", None)], {"cooldown_ms": 1000})
    d = s.reload()
    assert d.networks == [("a", None, None)] and d.config["cooldown_ms"] == 1000
    assert s.data is None  # store.data doesn't change
    s.save([("b", None)])
    current, highest = s.current, s.highest
    b.fail_read = b.reads + 1
    try:
        s.reload()
        assert False, "no OSError"
    except OSError:
        pass
    assert (s.current, s.highest) == (current, highest)
    s.save([("c", None)])
    assert s.current == 1 - current and s.reload().networks == [("c", None, None)]


def test_P23_more():
    # The parser starts over on an "I" mid-match; 0x01 with a byte past the password
    p = pv.ImprovParser()
    pkt = pv_cmd(pv.IMPROV_CMD_INFO)[1:-1]
    assert [p.feed(b) for b in b"IMP" + pkt][-1] == pv.IN_PACKET
    assert pv.improv_wifi(b"\x01a\x01bX") is None
    # An RPC whose own length disagrees: error 0x01
    r = PvRig()
    r.run(200)
    bad = bytearray(pv.improv_frame(pv.IMPROV_TYPE_RPC, b"\x03\x02abc"))
    r.serial.inbox += bad
    r.run(200)
    assert r.packets() == [(2, b"\x01")]
    # Two commands at once: 0 until both replies are out, then 250
    r.serial.out = bytearray()
    r.serial.inbox += pv_cmd(pv.IMPROV_CMD_INFO) + pv_cmd(pv.IMPROV_CMD_INFO)
    waits = []
    for _ in range(4):
        r.step()
        waits.append(r.wait)
    assert waits == [0, 0, 0, 250] and len(r.packets()) == 4
    # An access point that refuses to start: undone (stopped, the station reset)
    r = PvRig()
    r.run(200)

    def refusing(*flag):
        r.ap.calls.append(("active", flag[0]))
        if flag[0]:
            raise OSError(5)

    r.ap.active = refusing
    r.prov.start()
    r.run(300)
    assert ("active", False) in r.ap.calls and r.sta.calls[:2] == ["deinit", ("active", True)]
    # No Host: served by its path; a query on a route; 5 s without the request's end: 400
    r = PvRig()
    r.run(200)
    r.to_active()
    c = r.mod.connect(b"GET / HTTP/1.0\r\n\r\n")
    r.step()
    r.step()
    assert bytes(c.tx) == pv.web_response(pv.PAGE_SETUP, saved=["Home"])
    c = r.mod.connect(b"GET /status?r=1 HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n")
    r.step()
    r.step()
    assert b"No network tried yet" in bytes(c.tx)
    # The icons browsers ask for: an empty 404 on our host; elsewhere, or POST, the redirect
    for path in (b"/favicon.ico", b"/favicon.ico?v=2", b"/apple-touch-icon.png",
                 b"/apple-touch-icon-precomposed.png"):
        c = r.mod.connect(b"GET " + path + b" HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n")
        r.step()
        assert bytes(c.tx) == (b"HTTP/1.0 404 Not Found\r\nConnection: close\r\n"
                               b"Content-Length: 0\r\n\r\n"), path
    for req in (b"GET /favicon.ico HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n",
                b"POST /favicon.ico HTTP/1.1\r\nHost: 192.168.4.1\r\nContent-Length: 0\r\n\r\n",
                b"GET /favicon.icon HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n"):
        c = r.mod.connect(req)
        r.step()
        assert b"302 Found" in bytes(c.tx), req
    c = r.mod.connect(b"GET / HTTP/1.1\r\nHost: 192.")
    r.run(4800)
    assert not c.tx
    r.run(400)
    assert bytes(c.tx) == pv.web_response(pv.PAGE_BAD)
    # A stop during a session's try: FAILED (ABANDONED), then STOPPED; error 0x03, then Ready
    r.link.slow.add("Cafe")
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(300)
    assert r.state() == pv.TRYING
    r.serial.out = bytearray()
    n = len(r.events)
    r.prov.stop()
    r.run(300)
    assert [e.id for e in r.events[n:]] == [pv.EVENT_FAILED, pv.EVENT_STOPPED]
    assert r.events[n].fail == pv.FAIL_ABANDONED
    assert r.packets()[:2] == [(2, b"\x03"), (1, b"\x02")]
    # The merge: the candidate's SSID once, first; the limit (4) at most
    r = PvRig(store=True)
    r.store.save([("N0", None), ("N1", None), ("Home", "homepass"), ("N2", None)])
    r.run(200)
    r.to_active()
    r.serial.inbox += pv_wifi("Home", "newpass12")
    r.run(600)
    names = [n[0] for n in r.store.reload().networks]
    assert names == ["Home", "N0", "N1", "N2"]
    assert r.store.reload().networks[0][1] == "newpass12"
    r.prov.start()
    r.run(300)
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(600)
    names = [n[0] for n in r.store.reload().networks]
    assert names == ["Cafe", "Home", "N0", "N1"]
    # cant_connect_ms with the manager connected all along: no session
    r = PvRig(cant_connect_ms=10000, timeout_ms=30000, ap_password="setup-1234")
    r.run(15000)
    assert r.events == []
    # "Stopped" means a reading of IDLE: the handler polled without the manager stays STOPPING
    r = PvRig()
    r.run(200)
    r.prov.start()
    r.prov.poll()
    r.clock.add(50)
    r.prov.poll()
    assert r.state() == pv.STOPPING and r.ap.calls == []
    # Host with the port: served
    r = PvRig()
    r.run(200)
    r.to_active()
    c = r.mod.connect(b"GET / HTTP/1.1\r\nHost: 192.168.4.1:80\r\n\r\n")
    r.step()
    r.step()
    assert bytes(c.tx) == pv.web_response(pv.PAGE_SETUP, saved=["Home"])
    # A try for the network in use with a new password, read before the manager carried the
    # change out (network_change_pending): not taken as joined on the old connection
    r = PvRig(web=False)
    r.run(200)
    r.prov.improv_input(pv_wifi("Home", "newpass12"))
    r.prov.poll()
    r.clock.add(50)
    r.prov.poll()
    assert r.state() == pv.TRYING and r.events[-1].id == pv.EVENT_TRYING
    r.run(300)
    assert r.event(pv.EVENT_CONNECTED) is not None and r.link.password == "newpass12"


def test_P23_retries():
    # The first join fails once with ASSOC_FAILED: the manager joins again after its own backoff
    # (810 ms here), saved, no FAILED, no error 0x03
    r = PvRig(store=True, web=False)
    r.link.bad_reason = w.ASSOC_FAILED
    r.run(200)
    r.prov.start()
    r.run(300)
    r.link.fail_next = 1
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(500)
    assert r.link.joins.count("Cafe") == 1  # the retry waits for the backoff
    r.run(1500)
    assert r.link.joins.count("Cafe") == 2
    assert r.event(pv.EVENT_SAVED) is not None and r.event(pv.EVENT_FAILED) is None
    assert (pv.IMPROV_TYPE_ERROR, b"\x03") not in r.packets()
    # ASSOC_FAILED every time: FAILED after 4 joins, each after the backoff; no radio restart
    r = PvRig(web=False)
    r.link.bad_reason = w.ASSOC_FAILED
    r.link.bad.add("Cafe")
    r.run(200)
    r.prov.start()
    r.run(300)
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    at = []
    t0 = r.clock.now()
    while r.clock.now() - t0 < 20000:
        before = r.link.joins.count("Cafe")
        r.step()
        if r.link.joins.count("Cafe") > before:
            at.append(r.clock.now())
    assert len(at) == 4 and all(b - a >= 800 for a, b in zip(at, at[1:])), at
    assert r.link.restarts == 0
    assert [e.id for e in r.events].count(pv.EVENT_FAILED) == 1
    assert r.event(pv.EVENT_FAILED).join_reason == w.ASSOC_FAILED
    assert r.packets().count((pv.IMPROV_TYPE_ERROR, b"\x03")) == 1
    # The next try has its own retries: its first join fails once, then it joins
    r.link.bad.clear()
    r.link.fail_next = 1
    r.serial.inbox += pv_wifi("Cafe", "cafepass1")
    r.run(3000)
    assert r.event(pv.EVENT_CONNECTED) is not None
    assert [e.id for e in r.events].count(pv.EVENT_FAILED) == 1
    # Fewer failures than restart_after_failures: 3 allows 2 retries, 1 none; backoff at 0 ms
    for restart, joins in ((3, 3), (1, 1)):
        r = PvRig(web=False, mgr={"restart_after_failures": restart, "jitter_pct": 100})
        r.wifi._rand32 = lambda: 0
        r.link.bad_reason = w.ASSOC_FAILED
        r.link.bad.add("Cafe")
        r.run(200)
        r.prov.start()
        r.run(300)
        r.serial.inbox += pv_wifi("Cafe", "cafepass1")
        r.run(5000)
        assert r.link.joins.count("Cafe") == joins and r.link.restarts == 0, restart
        assert [e.id for e in r.events].count(pv.EVENT_FAILED) == 1
    # A wrong password: one join
    r = PvRig(web=False)
    r.link.bad.add("Cafe")
    r.run(200)
    r.prov.start()
    r.run(300)
    r.serial.inbox += pv_wifi("Cafe", "wrongpass")
    r.run(2000)
    assert r.link.joins.count("Cafe") == 1 and r.event(pv.EVENT_FAILED) is not None


def main():
    failures = 0
    tests = [(name, fn) for name, fn in sorted(globals().items()) if name.startswith("test_")]
    for name, fn in tests:
        try:
            fn()
            print("PASS", name)
        except Exception as e:  # report every test, then fail overall
            failures += 1
            print("FAIL", name, repr(e))
    print("%d tests, %d failures" % (len(tests), failures))
    if failures:
        raise SystemExit(1)


main()
