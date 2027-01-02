"""
OpenWiFiLink's provisioning on MicroPython (Pico W, Pico 2 W, ESP32): the networks come from
the store on the board (owlink.0 and owlink.1). With nothing saved a setup session starts at
once: join the access point OpenWiFiLink-XXXX (password AP_PASSWORD) and the setup page pops
up, or send the network over Improv Wi-Fi on the REPL's serial port. A minute without a
connection starts a session too. The network is tried first and saved only when it joins,
with the page's two fields (device name, MQTT server); the page also lists, reorders and forgets
the saved networks. On the Pico W the access point stays up while the board joins, on the
channel of its last connection, else the scan's; without the scan (scan=False) and with no
connection yet, it starts on the driver's channel and moves to the router's at the join, which
a phone may not follow: set ap_channel to the router's channel then.

On the board, next to this file: owlink, owlink_store and owlink_prov from ../../micropython/,
each compiled first (`mpy-cross owlink.py` gives owlink.mpy; a Pico W's heap can't compile the
sources); on the Pico W / Pico 2 W, MicroPython 1.25 or later. On an ESP32 the modules need a
board with PSRAM (or frozen into the firmware): loading them takes ESP-IDF's free RAM from about
93 KB to 35 KB, and Wi-Fi's access point then fails on some boots ("WiFi Out of Memory").
Improv reads the REPL's port, so Ctrl-C is off while it runs: save this file as main.py and
reset the board to run it, and reset it again (or `mpremote rm :main.py` right after a reset)
to stop it.
"""

import time

import network

import owlink
import owlink_prov
import owlink_store

AP_PASSWORD = "owlink-setup"  # 8 to 63 characters; None would make the access point open
STATUS_EVERY_MS = 30000
# The firmware's configuration: a DNS probe of the internet every 30 s while connected
APP_CONFIG = {"inet_period_ms": 30000, "inet_host": "example.com"}
# The setup page's two fields, saved with the networks under their keys
FIELDS = [dict(key="name", label="Device name", type=owlink_prov.FIELD_TEXT, max_len=32,
               required=True, placeholder="e.g. lamp-1"),
          dict(key="mqtt", label="MQTT server", type=owlink_prov.FIELD_TEXT, max_len=63,
               placeholder="e.g. broker.local")]


def check_fields(values):
    """The application's check, in the poll (it never blocks): the device name becomes a host
    name. None accepts; (message, field index) refuses."""
    for i, c in enumerate(values[0]):
        if not ("a" <= c <= "z" or "A" <= c <= "Z" or "0" <= c <= "9" or (c == "-" and i > 0)):
            return "letters, digits and - only", 0
    return None


def print_values(prov):
    """The fields' values as the handler holds them (the store's, current)."""
    print("values: name=%s mqtt=%s" % (prov.value("name"), prov.value("mqtt")))


def on_wifi(ev):
    """The manager's events."""
    line = "WIFI %s" % owlink.EVENT_NAMES[ev.id]
    if ev.reason != owlink.NONE:
        line += " reason=%s" % owlink.REASON_NAMES[ev.reason]
    print(line + " ssid=%s" % ev.ssid)


def on_prov(prov, ev):
    """The handler's events."""
    line = "PROV %s" % owlink_prov.EVENT_NAMES[ev.id]
    if ev.ssid is not None:
        line += " ssid=%s" % ev.ssid
    if ev.id == owlink_prov.EVENT_FAILED and ev.fail == owlink_prov.FAIL_JOIN:
        line += " reason=%s" % owlink.REASON_NAMES[ev.join_reason]
    if ev.id in (owlink_prov.EVENT_CONNECTED, owlink_prov.EVENT_STOPPED,
                 owlink_prov.EVENT_VALUES, owlink_prov.EVENT_NETWORKS):
        line += " result=%s" % ev.result
    print(line)
    if ev.id == owlink_prov.EVENT_VALUES:
        print_values(prov)


def main():
    try:
        store = owlink_store.Store(owlink_store.FileBackend())
    except OSError as e:
        print("STORE unavailable:", e)
        store = None
    data = store.data if store is not None else None
    sta = network.WLAN(network.STA_IF)
    sta.active(True)  # the boot bring-up, before link_for()
    link = owlink.link_for(sta)
    wifi = None
    if data is not None:
        wifi = owlink.OWLink(link, networks=data.networks, **(data.config or APP_CONFIG))
        wifi.set_event_cb(on_wifi)
        wifi.start()
    prov = owlink_prov.Prov(link, wifi=wifi, networks=data.networks if data else None,
                            config=APP_CONFIG, ready=lambda w: w.set_event_cb(on_wifi),
                            store=store, ap_password=AP_PASSWORD, cant_connect_ms=60000,
                            timeout_ms=600000, sta=sta, page_title="OpenWiFiLink example",
                            # A minute after a join: the Pico W's chip can stall a phone's traffic
                            # for about 30 s as the station joins; the page catches up after
                            ap_linger_ms=60000,
                            fields=FIELDS, check=check_fields,
                            scan=True)  # the network list: a blocking scan (about 0.7 s on
    # a Pico W) at a session's start and after "Scan again"
    prov.set_event_cb(lambda ev: on_prov(prov, ev))
    print_values(prov)
    if wifi is None:
        prov.start()  # nothing saved: a session at once
    status_ms = time.ticks_ms()
    try:
        while True:  # nothing blocks: the handler right after the manager, on every pass
            if prov.wifi is not None:
                prov.wifi.poll()
            prov.poll()
            if prov.wifi is not None and time.ticks_diff(time.ticks_ms(), status_ms) >= \
                    STATUS_EVERY_MS:
                status_ms = time.ticks_ms()
                for line in owlink.status_lines(prov.wifi):
                    print(line)
    finally:
        prov.close()  # Ctrl-C back


if __name__ == "__main__":
    main()
