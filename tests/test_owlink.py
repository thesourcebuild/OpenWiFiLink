"""Tests for the MicroPython WiFi connection manager (../micropython/wifi_conn_mgr.py).

Every row of ../SCENARIOS.md that MicroPython has is a test here named by its ID, the same
as in test_wifi_conn_mgr.c: a scenario that changes goes into both. The manager runs on a
fake clock that wraps at 2^30 ms (the ticks period of rp2 and ESP32) and a fake link; the
link classes run against fake WLANs.

Run with any MicroPython (the unix or windows port), from this folder:

    micropython test_wifi_conn_mgr.py
"""

import sys

_HERE = __file__.rsplit("/", 1)[0] if "/" in __file__ else "."
sys.path.append(_HERE + "/../micropython")
import wifi_conn_mgr as w  # noqa: E402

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

    def join(self, ssid, password):
        self.joins += 1
        self.log.append("join")
        return self.join_ok

    def leave(self):
        self.leaves += 1
        self.log.append("leave")

    def read(self):
        self.reads += 1
        return self.reading

    def radio_restart(self):
        self.restarts += 1
        self.log.append("restart")

    def info(self):
        return {"ip": "192.168.1.23", "rssi": -54, "channel": None}


class Rig:
    """A manager on the fake clock and link, recording its transitions."""

    def __init__(self, start=1000, link=None, **config):
        self.log = []
        self.clock = Clock(start)
        self.link = link if link is not None else FakeLink(self.log)
        self.rand = 0
        self.events = []  # the Events, each with .tick: the fake clock when it came
        self.stop_in_cb = False
        self.mgr = w.WifiConnMgr(self.link, "TestNet", "secret-pass", now_ms=self.clock.now,
                                 ticks_diff=fake_ticks_diff, rand32=self._rand32, **config)
        self.mgr.set_event_cb(self._on_event)

    def _rand32(self):
        return self.rand

    def _on_event(self, event):
        event.tick = self.clock.t
        self.events.append(event)
        self.log.append("cb:" + w.EVENT_NAMES[event.id])
        if self.stop_in_cb and event.id == w.EVENT_CONNECTED:
            self.mgr.stop()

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


def rejects(**config):
    try:
        w.WifiConnMgr(FakeLink([]), "TestNet", **config)
    except ValueError:
        return True
    return False


def test_S20_init_and_config():
    m = w.WifiConnMgr(FakeLink([]), "TestNet")
    assert (m.poll_period_ms, m.start_timeout_ms, m.join_timeout_ms, m.recovery_timeout_ms,
            m.backoff_base_ms, m.backoff_max_ms, m.jitter_pct,
            m.restart_after_failures) == (50, 5000, 20000, 20000, 1000, 30000, 50, 5)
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
            w.WifiConnMgr(link, ssid)
            assert False, "accepted: %r, %r" % (link, ssid)
        except ValueError:
            pass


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
    r = Rig(join_timeout_ms=1000, restart_after_failures=1)
    r.connect_now()
    assert len(r.events) == 3
    check_event(r.events[0], w.EVENT_STARTED)
    check_event(r.events[1], w.EVENT_JOINING)
    check_event(r.events[2], w.EVENT_CONNECTED)

    r.set_link(w.LINK_NO_IP, w.NONE, 2)
    r.advance(60)
    check_event(r.events[3], w.EVENT_DISCONNECTED, w.IP_LOST)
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

    # A failure that doesn't escalate, then the interface off when the backoff ends
    r.advance(60)
    r.set_link(w.LINK_FAILED, w.AUTH_FAILED, 202)
    r.advance(60)
    r.set_link(w.LINK_OFF)
    r.advance(5000)
    check_event(r.first_event(w.EVENT_INTERFACE_OFF), w.EVENT_INTERFACE_OFF)

    r.mgr.stop()
    r.advance(60)
    check_event(r.last_event(), w.EVENT_STOPPED)

    for event_id in range(len(w.EVENT_NAMES)):
        assert r.first_event(event_id) is not None, w.EVENT_NAMES[event_id]
    assert w.EVENT_NAMES == ("STARTED", "JOINING", "CONNECTED", "LINK_INTERRUPTED", "FAILED",
                             "RADIO_RESTARTED", "INTERFACE_OFF", "STOPPED", "DISCONNECTED")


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


# ---- Port rules (the C rows M02, M03 and M06 have no MicroPython counterpart) ----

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
    """ESP32's WLAN: status() is a STAT_ value or the latest disconnect reason, and
    status('rssi') raises unless associated."""

    def __init__(self):
        self.code = 1000  # STAT_IDLE
        self.associated = False
        self.address = "0.0.0.0"
        self.is_active = True
        self.configured = {}
        # The driver refuses: connect(), disconnect(), active(x) and status('rssi') raise this
        # (OSError for the codes MicroPython names, RuntimeError for the rest)
        self.fails = None
        self.calls = []

    def _refuse(self):
        if self.fails is not None:
            raise self.fails("Wifi Unknown Error 0xffff")

    def active(self, *args):
        if args:
            self.calls.append("active(%s)" % args[0])
            self._refuse()
            self.is_active = args[0]
            return None
        return self.is_active

    def config(self, *args, **kwargs):
        self.configured.update(kwargs)
        return 6 if args else None  # 'channel'

    def connect(self, ssid, key):
        self.calls.append("connect")
        self._refuse()

    def disconnect(self):
        self.calls.append("disconnect")
        self._refuse()

    def status(self, *args):
        if args:
            self._refuse()
            if not self.associated:
                raise OSError(-1)
            return -60  # 'rssi'
        return self.code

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
    wlan = FakeEsp32Wlan()
    link = w.Esp32Link(wlan)
    wlan.code = 201  # the previous attempt's failure
    link.join("TestNet", "secret-pass")
    assert link.read() == (w.LINK_JOINING, w.AP_NOT_FOUND, 201)  # no news
    wlan.code = 202
    assert link.read() == (w.LINK_FAILED, w.AUTH_FAILED, 202)
    wlan.code = 1010
    wlan.associated = True
    wlan.address = "192.168.1.23"
    assert link.read()[0] == w.LINK_UP

    # Through the manager: the code still showing is the attempt's result at the timeout
    wlan = FakeEsp32Wlan()
    wlan.code = 201
    r = Rig(link=w.Esp32Link(wlan))
    r.mgr.start()
    r.advance(25000)
    assert r.first_event(w.EVENT_FAILED).reason == w.AP_NOT_FOUND
    assert r.ms_between(w.EVENT_JOINING, w.EVENT_FAILED) == 20000


def test_P03_esp32_associated_with_previous_code():
    wlan = FakeEsp32Wlan()
    wlan.code = 202
    r = Rig(link=w.Esp32Link(wlan))
    r.mgr.start()
    r.advance(100)
    assert r.state() == w.JOINING
    wlan.associated = True
    assert r.link.read()[0] == w.LINK_NO_IP
    r.advance(25000)
    assert r.first_event(w.EVENT_FAILED).reason == w.DHCP_TIMEOUT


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
