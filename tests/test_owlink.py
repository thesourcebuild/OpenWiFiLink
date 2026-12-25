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

    def __init__(self, start=1000, link=None, networks=None, scan=False, **config):
        self.log = []
        self.clock = Clock(start)
        if link is None:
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
            m.scan_timeout_ms) == \
        (50, 5000, 20000, 20000, 1000, 30000, 50, 5, 300, w.SELECT_ORDER, False, 10000)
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

    for event_id in range(len(w.EVENT_NAMES)):
        assert r.first_event(event_id) is not None, w.EVENT_NAMES[event_id]
    assert w.EVENT_NAMES == ("STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED", "FAILED",
                             "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED",
                             "NETWORK_CHANGED", "SCANNING")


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

    def connect(self, ssid, key):
        self.calls.append("connect")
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

    def connect(self, ssid, key):
        self.calls.append("connect")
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
        assert link.info() == {"ip": None, "rssi": None, "channel": None}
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
