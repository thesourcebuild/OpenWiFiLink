"""
OpenWiFiLink's store on MicroPython (Pico W, Pico 2 W, ESP32): the networks and the
configuration live in two files on the board (owlink.0 and owlink.1). With nothing saved, the
manager runs on the defaults (load_default(): your network from wifi_credentials.py), which
the store never saves by itself: type s to save them, e to erase (a factory reset). A
provisioning step would save what the user entered instead.

On the board, next to this file: owlink.py and owlink_store.py (from ../../micropython/), and
wifi_credentials.py (copied from wifi_credentials.example.py, with your network). Start it from
the REPL (`mpremote`, then `import store_basic; store_basic.main()`), or save it on the board
as main.py and attach with `mpremote repl`: `mpremote run` doesn't pass keystrokes.
"""

import select
import sys
import time

import network

import owlink
import owlink_store

STATUS_EVERY_MS = 30000


def load_default():
    """The application's defaults: your network, and a check of the internet every minute
    while connected (an HTTP GET of a connectivity-check URL)."""
    from wifi_credentials import WIFI_SSID, WIFI_PASSWORD
    config = {"inet_period_ms": 60000, "inet_kind": owlink.INET_HTTP,
              "inet_host": "connectivitycheck.gstatic.com", "inet_path": "/generate_204"}
    return [(WIFI_SSID, WIFI_PASSWORD)], config


def on_event(ev):
    """Log every event."""
    line = "WIFI %s" % owlink.EVENT_NAMES[ev.id]
    if ev.reason != owlink.NONE:
        line += " reason=%s" % owlink.REASON_NAMES[ev.reason]
    print(line + " ssid=%s" % ev.ssid)


def open_store():
    """(store or None, networks, config): the record loaded, or the defaults; the defaults
    without a store when the file system can't be used."""
    try:
        store = owlink_store.Store(owlink_store.FileBackend(), load_default)
    except OSError as e:
        print("STORE unavailable:", e)
        networks, config = load_default()
        return None, networks, config
    if store.loaded:
        print("STORE loaded record %d (e erases)" % store.data.sequence)
    else:
        print("STORE empty: running on the defaults (s saves them, e erases)")
    return store, store.data.networks, store.data.config


def command(store, key, networks, config):
    """A key from the console: s saves what the manager runs with, e erases."""
    if key not in ("s", "e"):
        return
    if store is None:
        print("STORE unavailable")
    elif key == "s":
        store.save(networks, config)  # blocks for the file system
        print("STORE saved record %d" % store.highest)
    else:
        store.erase()
        print("STORE erased (the next run uses the defaults)")


def main():
    store, networks, config = open_store()
    wlan = network.WLAN(network.STA_IF)
    wlan.active(True)  # the boot bring-up, before link_for()
    wifi = owlink.OWLink(owlink.link_for(wlan), networks=networks, **config)
    wifi.set_event_cb(on_event)
    wifi.start()
    keys = select.poll()
    keys.register(sys.stdin, select.POLLIN)
    status_ms = time.ticks_ms()
    while True:  # nothing blocks: poll() limits its own rate, and poll(0) returns at once
        wifi.poll()
        if keys.poll(0):
            command(store, sys.stdin.read(1), networks, config)
        if time.ticks_diff(time.ticks_ms(), status_ms) >= STATUS_EVERY_MS:
            status_ms = time.ticks_ms()
            for line in owlink.status_lines(wifi):
                print(line)


if __name__ == "__main__":
    main()
